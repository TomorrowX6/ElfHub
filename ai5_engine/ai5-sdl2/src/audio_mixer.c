/* Copyright (C) 2023 Nunuhara Cabbage <nunuhara@haniwa.technology>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://gnu.org/licenses/>.
 */

#include <stddef.h>
#include <stdlib.h>
#include <stdatomic.h>
#ifndef _WIN32
#include <pthread.h>
#endif
#include <sndfile.h>
#include <SDL.h>

#include "nulib.h"
#include "ai5/arc.h"

#include "ai5_android.h"
#include "ai5_bridge.h"
#include "asset.h"
#include "mixer.h"

#define muldiv(x, y, denom) ((int64_t)(x) * (int64_t)(y) / (int64_t)(denom))

/*
 * The actual mixer implementation is contained in this header.
 * The rest of this file implements a high level interface for managing mixer
 * channels (loading audio, starting/stopping, etc.)
 */
#define STS_MIXER_IMPLEMENTATION
#include "sts_mixer.h"

#define CHUNK_SIZE 1024

struct fade {
	atomic_bool fading;
	bool stop;
	uint_least32_t frames;
	uint_least32_t elapsed;
	float start_volume;
	float end_volume;
};

struct mixer_stream {
	// archive data
	struct archive_data *dfile;
	int mixer_no;

	// audio file data
	SNDFILE *file;
	SF_INFO info;
	sf_count_t offset;

	// stream data
	atomic_int voice;
	sts_mixer_stream_t stream;
	float data[CHUNK_SIZE * 2];

	// main thread read-only
	atomic_uint_least32_t frame;

	atomic_uint volume;
	atomic_bool swapped;
	bool eof;
	uint_least32_t loop_start;
	uint_least32_t loop_end;
	atomic_uint loop_count;
	struct fade fade;
};

struct mixer {
	sts_mixer_t mixer;
	sts_mixer_stream_t stream;
	int voice;
	atomic_bool muted;
	float data[CHUNK_SIZE * 2];
	char *name;

	struct mixer *parent;
	struct mixer **children;
	int nr_children;

	struct fade fade;
	bool data_zeroed;
};

static struct mixer *master = NULL;
static struct mixer *mixers = NULL;
static int nr_mixers = 0;

static _Atomic SDL_AudioDeviceID audio_device = 0;
static atomic_bool mixer_paused = false;
static atomic_bool g_user_audio_paused = false;
static atomic_bool g_audio_retry_pending = false;
static atomic_int g_ai5_user_permille[4] = { 1000, 1000, 1000, 1000 };
static atomic_int g_ai5_user_muted[4] = { 0, 0, 0, 0 };

static inline float ai5_user_bus_gain(int bus)
{
	if (bus < 0 || bus >= 4)
		return 1.0f;
	if (atomic_load_explicit(&g_ai5_user_muted[bus], memory_order_relaxed))
		return 0.0f;
	int pm = atomic_load_explicit(&g_ai5_user_permille[bus], memory_order_relaxed);
	if (pm <= 0)
		return 0.0f;
	if (pm >= 1000)
		return 1.0f;
	return (float)pm * 0.001f;
}

void mixer_set_user_bus(int bus, float linear_gain, int muted)
{
	if (bus < 0 || bus >= 4)
		return;
	if (linear_gain < 0.0f)
		linear_gain = 0.0f;
	if (linear_gain > 1.0f)
		linear_gain = 1.0f;
	int pm = (int)(linear_gain * 1000.0f + 0.5f);
	atomic_store_explicit(&g_ai5_user_permille[bus], pm, memory_order_relaxed);
	atomic_store_explicit(&g_ai5_user_muted[bus], muted ? 1 : 0, memory_order_relaxed);
}

void mixer_get_user_bus(int bus, float *gain_out, int *muted_out)
{
	if (bus < 0 || bus >= 4) {
		if (gain_out) *gain_out = 1.0f;
		if (muted_out) *muted_out = 0;
		return;
	}
	if (gain_out) *gain_out = (float)atomic_load_explicit(&g_ai5_user_permille[bus], memory_order_relaxed) * 0.001f;
	if (muted_out) *muted_out = atomic_load_explicit(&g_ai5_user_muted[bus], memory_order_relaxed) ? 1 : 0;
}
#ifndef _WIN32
static pthread_mutex_t audio_dev_mtx = PTHREAD_MUTEX_INITIALIZER;
static inline void audio_dev_lock(void) { pthread_mutex_lock(&audio_dev_mtx); }
static inline void audio_dev_unlock(void) { pthread_mutex_unlock(&audio_dev_mtx); }
#else
static inline void audio_dev_lock(void) {}
static inline void audio_dev_unlock(void) {}
#endif

static inline SDL_AudioDeviceID lock_audio(void)
{
	SDL_AudioDeviceID dev = atomic_load(&audio_device);
	if (dev)
		SDL_LockAudioDevice(dev);
	return dev;
}

static inline void unlock_audio(SDL_AudioDeviceID dev)
{
	if (dev)
		SDL_UnlockAudioDevice(dev);
}

static int refill_stream(sts_mixer_sample_t *sample, void *data);

static void mixer_stop_voices_locked(struct mixer *m)
{
	if (!m)
		return;
	if (m == master) {
		for (int i = 0; i < nr_mixers; i++) {
			if (&mixers[i] != master)
				mixer_stop_voices_locked(&mixers[i]);
		}
		return;
	}
	for (int i = 0; i < STS_MIXER_VOICES; i++) {
		sts_mixer_voice_t *v = &m->mixer.voices[i];
		if (v->state == STS_MIXER_VOICE_STREAMING && v->stream
				&& v->stream->callback == refill_stream && v->stream->userdata) {
			struct mixer_stream *ch = v->stream->userdata;
			ch->voice = -1;
			ch->fade.fading = false;
			ch->eof = false;
		}
	}
	sts_mixer_stop_all_voices(&m->mixer);
}

static float cb_calc_fade(struct fade *fade);

static bool mixer_is_all_silent_locked(void)
{
	if (!master || !mixers)
		return true;
	if (master->fade.fading)
		return false;
	for (int i = 0; i < nr_mixers; i++) {
		if (&mixers[i] == master)
			continue;
		if (mixers[i].fade.fading || sts_mixer_get_active_voices(&mixers[i].mixer) != 0)
			return false;
	}
	for (int i = 0; i < STS_MIXER_VOICES; i++) {
		sts_mixer_voice_t *v = &master->mixer.voices[i];
		if (v->state == STS_MIXER_VOICE_STOPPED)
			continue;
		if (v->state == STS_MIXER_VOICE_PLAYING)
			return false;
		bool is_child = false;
		for (int j = 0; j < nr_mixers; j++) {
			if (&mixers[j] != master && v->stream == &mixers[j].stream) {
				is_child = true;
				break;
			}
		}
		if (!is_child)
			return false;
	}
	return true;
}

/*
 * The SDL2 audio callback.
 */
static void audio_callback(void *data, Uint8 *stream, int len)
{
	if (mixer_is_all_silent_locked()) {
		memset(stream, 0, len);
		return;
	}
	unsigned frames = (unsigned)(len / (sizeof(float) * 2));
	if (master->fade.fading) {
		float gain = cb_calc_fade(&master->fade);
		master->mixer.gain = gain;
		master->fade.elapsed += frames;
		if (master->fade.elapsed >= master->fade.frames) {
			master->fade.fading = false;
			master->mixer.gain = master->fade.end_volume;
			if (master->fade.stop)
				mixer_stop_voices_locked(master);
		}
	}
	sts_mixer_mix_audio(&master->mixer, stream, frames);
	float u_master = ai5_user_bus_gain(0);
	if (master->muted || u_master <= 0.0f) {
		memset(stream, 0, len);
	} else if (u_master < 0.9995f) {
		float *fbuf = (float *)stream;
		unsigned count = (unsigned)(len / sizeof(float));
		for (unsigned i = 0; i < count; i++) {
			fbuf[i] *= u_master;
		}
	}
}

/*
 * Seek to the specified position in the stream.
 * Returns true if the seek succeeded, otherwise returns false.
 */
static bool cb_seek(struct mixer_stream *ch, uint_least32_t pos)
{
	if (ch->info.frames > 0 && pos > (uint_least32_t)ch->info.frames) {
		pos = (uint_least32_t)ch->info.frames;
	}
	sf_count_t r = sf_seek(ch->file, pos, SEEK_SET);
	if (r < 0) {
		WARNING("sf_seek failed");
		return false;
	}
	ch->frame = (uint_least32_t)r;
	ch->eof = false;
	return true;
}

/*
 * Seek to loop start, if the stream should loop.
 * Returns true if the stream should loop, false if it should stop.
 */
static bool cb_loop(struct mixer_stream *ch)
{
	if (ch->loop_count == 1 || !cb_seek(ch, ch->loop_start)) {
		return false;
	}
	if (ch->loop_count > 1) {
		ch->loop_count--;
	}
	return true;
}

/*
 * Callback to refill the stream's audio data.
 * Called from sys_mixer_mix_audio.
 */
static int cb_read_frames(struct mixer_stream *ch, float *out, sf_count_t frame_count, uint_least32_t *num_read)
{
	*num_read = 0;

	if (ch->eof)
		return STS_STREAM_COMPLETE;

	// handle case where chunk is at/past or crosses loop point (seamless)
	// NOTE: it's assumed that the length of the loop is greater than the chunk length
	if (ch->loop_end > 0) {
		if (ch->frame >= ch->loop_end) {
			// seek to loop_start
			if (!cb_loop(ch))
				return STS_STREAM_COMPLETE;
		} else if (ch->frame + frame_count >= ch->loop_end) {
			// read frames up to loop_end
			sf_count_t to_read = ch->loop_end - ch->frame;
			if (to_read > frame_count)
				to_read = frame_count;
			sf_count_t r1 = sf_readf_float(ch->file, out, to_read);
			if (r1 < 0)
				return STS_STREAM_COMPLETE;
			*num_read = (uint_least32_t)r1;
			// adjust parameters for later
			ch->frame += (uint_least32_t)r1;
			out += r1 * ch->info.channels;
			frame_count -= r1;
			// seek to loop_start
			if (!cb_loop(ch)) {
				if (frame_count > 0)
					memset(out, 0, sizeof(float) * (size_t)frame_count * ch->info.channels);
				if (*num_read > 0) {
					ch->eof = true;
					return STS_STREAM_CONTINUE;
				}
				return STS_STREAM_COMPLETE;
			}
		}
	}
	if (frame_count <= 0)
		return STS_STREAM_CONTINUE;

	// read remaining data
	sf_count_t n = sf_readf_float(ch->file, out, frame_count);
	if (n < 0) {
		if (*num_read > 0) {
			memset(out, 0, sizeof(float) * (size_t)frame_count * ch->info.channels);
			ch->eof = true;
			return STS_STREAM_CONTINUE;
		}
		return STS_STREAM_COMPLETE;
	}
	*num_read += (uint_least32_t)n;
	ch->frame += (uint_least32_t)n;
	out += n * ch->info.channels;
	frame_count -= n;

	// Handle EOF before filling chunk (including streams with unknown total frames / loop_end == 0)
	if (frame_count > 0) {
		if (!cb_loop(ch)) {
			memset(out, 0, sizeof(float) * (size_t)frame_count * ch->info.channels);
			if (*num_read > 0) {
				ch->eof = true;
				return STS_STREAM_CONTINUE;
			}
			return STS_STREAM_COMPLETE;
		}
		sf_count_t r2 = sf_readf_float(ch->file, out, frame_count);
		if (r2 > 0) {
			*num_read += (uint_least32_t)r2;
			ch->frame += (uint_least32_t)r2;
		} else if (*num_read == 0) {
			return STS_STREAM_COMPLETE;
		}
	}

	return STS_STREAM_CONTINUE;
}

/*
 * Calculate the gain for a fade at a given sample.
 */
static float cb_calc_fade(struct fade *fade)
{
	if (fade->elapsed >= fade->frames)
		return fade->stop ? 0.0 : fade->end_volume;

	float progress = (float)fade->elapsed / (float)fade->frames;
	float delta_v = fade->end_volume - fade->start_volume;
	float gain = fade->start_volume + delta_v * progress;
	if (gain < 0.0) return 0.0;
	if (gain > 1.0) return 1.0;
	return gain;
}

static int refill_stream(sts_mixer_sample_t *sample, void *data)
{
	struct mixer_stream *ch = data;
	uint_least32_t frames_read;
	memset(ch->data, 0, sizeof(float) * sample->length);

	// read audio data from file
	int r = cb_read_frames(ch, ch->data, CHUNK_SIZE, &frames_read);

	// convert mono to stereo
	if (ch->info.channels == 1) {
		for (int i = CHUNK_SIZE-1; i >= 0; i--) {
			ch->data[i*2+1] = ch->data[i];
			ch->data[i*2] = ch->data[i];
		}
	}

	// reverse LR channels
	else if (ch->swapped) {
		for (int i = 0; i < CHUNK_SIZE; i++) {
			float tmp = ch->data[i*2];
			ch->data[i*2] = ch->data[i*2+1];
			ch->data[i*2+1] = tmp;
		}
	}

	// set gain for fade
	int voice = ch->voice;
	if (ch->fade.fading) {
		float gain = cb_calc_fade(&ch->fade);
		if (voice >= 0 && voice < STS_MIXER_VOICES)
			mixers[ch->mixer_no].mixer.voices[voice].gain = gain;
		ch->volume = gain * 100.0;

		ch->fade.elapsed += frames_read;
		if (ch->fade.elapsed >= ch->fade.frames) {
			ch->fade.fading = false;
			ch->volume = ch->fade.end_volume * 100.0;
			if (ch->fade.stop) {
				cb_seek(ch, 0);
				r = STS_STREAM_COMPLETE;
			}
		}
	} else {
		float gain = ch->volume / 100.0;
		if (voice >= 0 && voice < STS_MIXER_VOICES)
			mixers[ch->mixer_no].mixer.voices[voice].gain = gain;
	}

	if (r == STS_STREAM_COMPLETE) {
		ch->voice = -1;
	}

	return r;
}

static int refill_mixer(sts_mixer_sample_t *sample, void *data)
{
	struct mixer *mixer = data;

	if (sts_mixer_get_active_voices(&mixer->mixer) == 0 && !mixer->fade.fading) {
		if (!mixer->data_zeroed) {
			memset(mixer->data, 0, sizeof(float) * sample->length);
			mixer->data_zeroed = true;
		}
		return STS_STREAM_CONTINUE;
	}
	mixer->data_zeroed = false;

	// mix child mixers/streams
	sts_mixer_mix_audio(&mixer->mixer, &mixer->data, CHUNK_SIZE);
	int user_bus = -1;
	if (mixers) {
		ptrdiff_t idx = mixer - mixers;
		if (idx == MIXER_MUSIC) user_bus = 1;
		else if (idx == MIXER_EFFECT) user_bus = 2;
		else if (idx == MIXER_VOICE || idx == MIXER_VOICESUB) user_bus = 3;
	}
	float u_gain = (user_bus >= 0) ? ai5_user_bus_gain(user_bus) : 1.0f;
	if (mixer->muted || u_gain <= 0.0f) {
		memset(mixer->data, 0, sizeof(float) * sample->length);
		mixer->data_zeroed = true;
	} else if (u_gain < 0.9995f) {
		for (unsigned int i = 0; i < sample->length; i++) {
			mixer->data[i] *= u_gain;
		}
	}

	// set gain for fade
	if (mixer->fade.fading) {
		float gain = cb_calc_fade(&mixer->fade);
		mixer->mixer.gain = gain;

		mixer->fade.elapsed += CHUNK_SIZE;
		if (mixer->fade.elapsed >= mixer->fade.frames) {
			mixer->fade.fading = false;
			mixer->mixer.gain = mixer->fade.end_volume;
			if (mixer->fade.stop) {
				mixer_stop_voices_locked(mixer);
			}
		}
	}

	return STS_STREAM_CONTINUE;
}

int mixer_stream_play(struct mixer_stream *ch)
{
	if (!ch || !mixers || ch->mixer_no < 0 || ch->mixer_no >= nr_mixers)
		return 0;
	SDL_AudioDeviceID dev = lock_audio();
	int voice = ch->voice;
	if (voice >= 0 && voice < STS_MIXER_VOICES) {
		sts_mixer_voice_t *v = &mixers[ch->mixer_no].mixer.voices[voice];
		if (v->state == STS_MIXER_VOICE_STREAMING && v->stream == &ch->stream) {
			unlock_audio(dev);
			return 1;
		}
		ch->voice = -1;
	}
	ch->eof = false;
	memset(ch->data, 0, sizeof(ch->data));
	ch->voice = sts_mixer_play_stream(&mixers[ch->mixer_no].mixer, &ch->stream, 1.0f);
	unlock_audio(dev);
	return 1;
}

static void mixer_stream_detach_locked(struct mixer_stream *ch)
{
	if (!ch || !mixers || ch->mixer_no < 0 || ch->mixer_no >= nr_mixers)
		return;
	int voice = ch->voice;
	if (voice >= 0 && voice < STS_MIXER_VOICES) {
		sts_mixer_voice_t *v = &mixers[ch->mixer_no].mixer.voices[voice];
		if (v->state == STS_MIXER_VOICE_STREAMING && v->stream == &ch->stream)
			sts_mixer_stop_voice(&mixers[ch->mixer_no].mixer, voice);
	}
	sts_mixer_stop_stream(&mixers[ch->mixer_no].mixer, &ch->stream);
	ch->voice = -1;
	ch->fade.fading = false;
	ch->eof = false;
}

int mixer_stream_stop(struct mixer_stream *ch)
{
	if (!ch || !mixers || ch->mixer_no < 0 || ch->mixer_no >= nr_mixers)
		return 0;
	SDL_AudioDeviceID dev = lock_audio();
	mixer_stream_detach_locked(ch);
	cb_seek(ch, 0);
	unlock_audio(dev);
	return 1;
}

int mixer_stream_is_playing(struct mixer_stream *ch)
{
	if (!ch || !mixers || ch->mixer_no < 0 || ch->mixer_no >= nr_mixers)
		return 0;
	SDL_AudioDeviceID dev = lock_audio();
	int voice = ch->voice;
	bool playing = false;
	if (voice >= 0 && voice < STS_MIXER_VOICES) {
		sts_mixer_voice_t *v = &mixers[ch->mixer_no].mixer.voices[voice];
		if (v->state == STS_MIXER_VOICE_STREAMING && v->stream == &ch->stream) {
			playing = true;
		} else {
			ch->voice = -1;
		}
	}
	unlock_audio(dev);
	return playing ? 1 : 0;
}

int mixer_stream_set_loop_count(struct mixer_stream *ch, int count)
{
	SDL_AudioDeviceID dev = lock_audio();
	ch->loop_count = count;
	unlock_audio(dev);
	return 1;
}

int mixer_stream_get_loop_count(struct mixer_stream *ch)
{
	return ch->loop_count;
}

int mixer_stream_set_loop_start_pos(struct mixer_stream *ch, int pos)
{
	SDL_AudioDeviceID dev = lock_audio();
	ch->loop_start = pos;
	unlock_audio(dev);
	return 1;
}

int mixer_stream_set_loop_end_pos(struct mixer_stream *ch, int pos)
{
	SDL_AudioDeviceID dev = lock_audio();
	ch->loop_end = pos;
	unlock_audio(dev);
	return 1;
}

int mixer_stream_set_volume(struct mixer_stream *ch, int volume)
{
	SDL_AudioDeviceID dev = lock_audio();
	ch->fade.fading = false;
	ch->volume = max(0, min(100, volume));
	unlock_audio(dev);
	return 1;
}

int mixer_stream_fade(struct mixer_stream *ch, int time, int volume, bool stop)
{
	if (!ch)
		return 0;
	if (time <= 0 || !atomic_load(&audio_device) || atomic_load(&mixer_paused) || ch->info.samplerate <= 0) {
		if (stop)
			return mixer_stream_stop(ch);
		return mixer_stream_set_volume(ch, volume);
	}

	SDL_AudioDeviceID dev = lock_audio();
	ch->fade.fading = true;
	ch->fade.stop = stop;
	ch->fade.frames = muldiv(time, ch->info.samplerate, 1000);
	ch->fade.elapsed = 0;
	ch->fade.start_volume = (float)ch->volume / 100.0;
	ch->fade.end_volume = clamp(0.0f, 1.0f, (float)volume / 100.0f);
	unlock_audio(dev);
	return 1;
}

int mixer_stream_stop_fade(struct mixer_stream *ch)
{
	if (!ch)
		return 0;
	SDL_AudioDeviceID dev = lock_audio();
	// XXX: we need to set the volume to end_volume and potentially stop the
	//      stream here; better to let the callback do it
	ch->fade.elapsed = ch->fade.frames;
	unlock_audio(dev);
	return 1;
}

int mixer_stream_is_fading(struct mixer_stream *ch)
{
	if (!ch || !atomic_load(&audio_device) || atomic_load(&mixer_paused) || ch->info.samplerate <= 0)
		return 0;
	return mixer_stream_is_playing(ch) && ch->fade.fading;
}

int mixer_stream_pause(struct mixer_stream *ch)
{
	WARNING("mixer_stream_pause not implemented");
	return 0;
}

int mixer_stream_restart(struct mixer_stream *ch)
{
	WARNING("mixer_stream_restart not implemented");
	return 0;
}

int mixer_stream_is_paused(struct mixer_stream *ch)
{
	return 0;
}

int mixer_stream_get_pos(struct mixer_stream *ch)
{
	if (!ch || ch->info.samplerate <= 0)
		return 0;
	return muldiv(ch->frame, 1000, ch->info.samplerate);
}

int mixer_stream_get_length(struct mixer_stream *ch)
{
	if (!ch || ch->info.samplerate <= 0)
		return 0;
	// FIXME: how is this different than mixer_stream_get_time_length?
	return muldiv(ch->info.frames, 1000, ch->info.samplerate);
}

int mixer_stream_get_sample_pos(struct mixer_stream *ch)
{
	return ch->frame;
}

int mixer_stream_get_sample_length(struct mixer_stream *ch)
{
	return ch->info.frames;
}

int mixer_stream_seek(struct mixer_stream *ch, int pos)
{
	SDL_AudioDeviceID dev = lock_audio();
	int r = cb_seek(ch, muldiv(pos, ch->info.samplerate, 1000));
	unlock_audio(dev);
	return r;
}

int mixer_stream_reverse_LR(struct mixer_stream *ch)
{
	ch->swapped = !ch->swapped;
	return 1;
}

int mixer_stream_get_volume(struct mixer_stream *ch)
{
	return ch->volume;
}

int mixer_stream_get_time_length(struct mixer_stream *ch)
{
	if (!ch || ch->info.samplerate <= 0)
		return 0;
	return muldiv(ch->info.frames, 1000, ch->info.samplerate);
}

static sf_count_t mixer_stream_vio_get_filelen(void *data)
{
	return ((struct mixer_stream*)data)->dfile->size;
}

static sf_count_t mixer_stream_vio_seek(sf_count_t offset, int whence, void *data)
{
	struct mixer_stream *ch = data;
	switch (whence) {
	case SEEK_CUR:
		ch->offset += offset;
		break;
	case SEEK_SET:
		ch->offset = offset;
		break;
	case SEEK_END:
		ch->offset = ch->dfile->size + offset;
		break;
	}
	ch->offset = clamp(0, (sf_count_t)ch->dfile->size, ch->offset);
	return ch->offset;
}

static sf_count_t mixer_stream_vio_read(void *ptr, sf_count_t count, void *data)
{
	struct mixer_stream *ch = data;
	if (count <= 0 || ch->offset < 0 || ch->offset >= (sf_count_t)ch->dfile->size)
		return 0;
	sf_count_t avail = (sf_count_t)ch->dfile->size - ch->offset;
	sf_count_t c = min(count, avail);
	if (c <= 0)
		return 0;
	memcpy(ptr, ch->dfile->data + ch->offset, (size_t)c);
	ch->offset += c;
	return c;
}

static sf_count_t mixer_stream_vio_write(const void *ptr, sf_count_t count, void *user_data)
{
	ERROR("sndfile vio write not supported");
}

static sf_count_t mixer_stream_vio_tell(void *data)
{
	return ((struct mixer_stream*)data)->offset;
}

static SF_VIRTUAL_IO mixer_stream_vio = {
	.get_filelen = mixer_stream_vio_get_filelen,
	.seek = mixer_stream_vio_seek,
	.read = mixer_stream_vio_read,
	.write = mixer_stream_vio_write,
	.tell = mixer_stream_vio_tell
};

struct mixer_stream *mixer_stream_open(struct archive_data *dfile, enum mix_channel mixer)
{
	if (!dfile || !mixers || (int)mixer < 0 || (int)mixer >= nr_mixers)
		return NULL;
	struct mixer_stream *ch = xcalloc(1, sizeof(struct mixer_stream));

	// take ownership of archive file
	if (!archive_data_load(dfile)) {
		WARNING("Failed to load archive file: %s", dfile->name);
		free(ch);
		return NULL;
	}
	ch->dfile = dfile;

	// open file
	ch->file = sf_open_virtual(&mixer_stream_vio, SFM_READ, &ch->info, ch);
	if (!ch->file || sf_error(ch->file) != SF_ERR_NO_ERROR) {
		WARNING("sf_open_virtual failed: %s", sf_strerror(ch->file));
		goto error;
	}
	if (ch->info.channels < 1 || ch->info.channels > 2) {
		WARNING("Audio file has unsupported channel count: %d", ch->info.channels);
		goto error;
	}
	if (ch->info.samplerate <= 0) {
		WARNING("Audio file has invalid sample rate: %d", ch->info.samplerate);
		goto error;
	}
	if (ch->info.frames < 0)
		ch->info.frames = 0;

	// create stream
	ch->stream.userdata = ch;
	ch->stream.callback = refill_stream;
	ch->stream.sample.frequency = ch->info.samplerate;
	ch->stream.sample.audio_format = STS_MIXER_SAMPLE_FORMAT_FLOAT;
	ch->stream.sample.length = CHUNK_SIZE * 2;
	ch->stream.sample.data = ch->data;
	ch->voice = -1;

	ch->volume = 100;
	ch->mixer_no = mixer;

	// get loop info
	unsigned loop_start = 0;
	unsigned loop_end = 0;
	unsigned loop_count = 0;
	if (dfile->archive && (dfile->archive->meta.type == ARCHIVE_TYPE_AWD
			|| dfile->archive->meta.type == ARCHIVE_TYPE_AWF)) {
		// loop info stored in archive
		if (dfile->meta.loop_start != 0xffffffff && dfile->meta.loop_end > dfile->meta.loop_start) {
			// XXX: convert to sample offsets (assuming 16-bit mono PCM)
			loop_start = dfile->meta.loop_start * 2;
			loop_end = dfile->meta.loop_end * 2;
			loop_count = -1;
		}
	} else {
		// loop info stored in file
		SF_INSTRUMENT instr;
		if (sf_command(ch->file, SFC_GET_INSTRUMENT, &instr, sizeof(instr)) == SF_TRUE) {
			if (instr.loop_count > 0) {
				loop_start = instr.loops[0].start;
				loop_end = instr.loops[0].end;
				loop_count = instr.loops[0].count;
			}
		}
	}

	if (ch->info.frames > 0 && loop_end > (uint64_t)ch->info.frames)
		loop_end = (unsigned)ch->info.frames;

	if (loop_end > loop_start) {
		ch->loop_start = loop_start;
		ch->loop_end = loop_end;
		ch->loop_count = loop_count;
	} else {
		ch->loop_start = 0;
		ch->loop_end = ch->info.frames;
		ch->loop_count = 1;
	}

	return ch;

error:
	if (ch->file)
		sf_close(ch->file);
	archive_data_release(dfile);
	free(ch);
	return NULL;
}

void mixer_stream_close(struct mixer_stream *ch)
{
	if (!ch)
		return;
	SDL_AudioDeviceID dev = lock_audio();
	mixer_stream_detach_locked(ch);
	unlock_audio(dev);
	if (ch->file) {
		sf_close(ch->file);
		ch->file = NULL;
	}
	if (ch->dfile) {
		archive_data_release(ch->dfile);
		ch->dfile = NULL;
	}
	free(ch);
}

static bool mixer_open_audio_device_locked(void)
{
	if (!mixers || !master)
		return false;
	if (atomic_load(&audio_device) != 0)
		return true;
	if (!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO)) {
		if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
			WARNING("SDL_InitSubSystem(SDL_INIT_AUDIO) failed: %s (running silent)",
					SDL_GetError());
			atomic_store(&audio_device, 0);
			atomic_store(&mixer_paused, true);
			return false;
		}
	}

	SDL_AudioSpec have;
	SDL_AudioSpec want = {
		.format = AUDIO_F32,
		.freq = 44100,
		.channels = 2,
		.samples = CHUNK_SIZE,
		.callback = audio_callback,
	};
	SDL_AudioDeviceID dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
	if (dev) {
		bool paused = atomic_load(&g_user_audio_paused);
		atomic_store(&audio_device, dev);
		atomic_store(&mixer_paused, paused);
		SDL_PauseAudioDevice(dev, paused ? 1 : 0);
		return true;
	}
	WARNING("SDL_OpenAudioDevice failed: %s (running silent)", SDL_GetError());
	atomic_store(&audio_device, 0);
	atomic_store(&mixer_paused, true);
	return false;
}

void mixer_init(void)
{
	audio_dev_lock();
	atomic_store(&g_user_audio_paused, false);
	atomic_store(&g_audio_retry_pending, false);
	nr_mixers = 5;
	mixers = xcalloc(nr_mixers, sizeof(struct mixer));
	mixers[MIXER_MUSIC].name = strdup("Music");
	mixers[MIXER_EFFECT].name = strdup("Sound");
	mixers[MIXER_VOICE].name = strdup("Voice");
	mixers[MIXER_VOICESUB].name = strdup("VoiceSub");
	mixers[MIXER_MASTER].name = strdup("Master");
	master = &mixers[MIXER_MASTER];
	mixers[MIXER_MUSIC].parent = master;
	mixers[MIXER_EFFECT].parent = master;
	mixers[MIXER_VOICE].parent = master;
	mixers[MIXER_VOICESUB].parent = master;

	// initialize mixers
	for (int i = 0; i < nr_mixers; i++) {
		sts_mixer_init(&mixers[i].mixer, 44100, STS_MIXER_SAMPLE_FORMAT_FLOAT);
		mixers[i].mixer.gain = 1.0f;
		mixers[i].data_zeroed = true;
	}

	// initialize mixer streams
	for (int i = 0; i < nr_mixers; i++) {
		if (&mixers[i] == master)
			continue;
		mixers[i].stream.userdata = &mixers[i];
		mixers[i].stream.callback = refill_mixer;
		mixers[i].stream.sample.frequency = 44100;
		mixers[i].stream.sample.audio_format = STS_MIXER_SAMPLE_FORMAT_FLOAT;
		mixers[i].stream.sample.length = CHUNK_SIZE * 2;
		mixers[i].stream.sample.data = mixers[i].data;
		mixers[i].voice = sts_mixer_play_stream(&mixers[i].parent->mixer, &mixers[i].stream, 1.0f);
	}

	// initialize SDL audio (non-fatal if no device is available)
	mixer_open_audio_device_locked();
	audio_dev_unlock();
}

int mixer_get_numof(void)
{
	return nr_mixers;
}

const char *mixer_get_name(int n)
{
	if (n < 0 || n >= nr_mixers)
		return NULL;
	return mixers[n].name;
}

int mixer_set_name(int n, const char *name)
{
	if (n < 0 || n >= nr_mixers)
		return 0;
	free(mixers[n].name);
	mixers[n].name = strdup(name);
	return 1;
}

int mixer_stop(int n)
{
	if (n < 0 || n >= nr_mixers || !mixers)
		return 0;

	SDL_AudioDeviceID dev = lock_audio();
	mixer_stop_voices_locked(&mixers[n]);
	unlock_audio(dev);
	return 1;
}

int mixer_get_volume(int n, int *volume)
{
	if (n < 0 || n >= nr_mixers || !mixers)
		return 0;
	SDL_AudioDeviceID dev = lock_audio();
	*volume = clamp(0, 100, (int)(mixers[n].mixer.gain * 100));
	unlock_audio(dev);
	return 1;
}

int mixer_set_volume(int n, int volume)
{
	if (n < 0 || n >= nr_mixers || !mixers)
		return 0;
	SDL_AudioDeviceID dev = lock_audio();
	mixers[n].fade.fading = false;
	mixers[n].mixer.gain = clamp(0.0f, 1.0f, (float)volume / 100.0f);
	unlock_audio(dev);
	return 1;
}

int mixer_fade(int n, int time, int volume, bool stop)
{
	if (n < 0 || n >= nr_mixers || !mixers)
		return 0;
	int freq = (&mixers[n] == master)
		? (int)mixers[n].mixer.frequency
		: (int)mixers[n].stream.sample.frequency;
	if (time <= 0 || !atomic_load(&audio_device) || atomic_load(&mixer_paused) || freq <= 0) {
		if (stop)
			mixer_stop(n);
		return mixer_set_volume(n, volume);
	}

	SDL_AudioDeviceID dev = lock_audio();
	mixers[n].fade.fading = true;
	mixers[n].fade.stop = stop;
	mixers[n].fade.frames = muldiv(time, freq, 1000);
	mixers[n].fade.elapsed = 0;
	mixers[n].fade.start_volume = mixers[n].mixer.gain;
	mixers[n].fade.end_volume = clamp(0.0f, 1.0f, (float)volume / 100.0f);
	unlock_audio(dev);
	return 1;
}

int mixer_is_fading(int n)
{
	if (n < 0 || n >= nr_mixers || !mixers || !atomic_load(&audio_device) || atomic_load(&mixer_paused))
		return 0;
	int freq = (&mixers[n] == master)
		? (int)mixers[n].mixer.frequency
		: (int)mixers[n].stream.sample.frequency;
	if (freq <= 0)
		return 0;
	return mixers[n].fade.fading;
}

int mixer_get_mute(int n, int *mute)
{
	if (n < 0 || n >= nr_mixers)
		return 0;
	*mute = mixers[n].muted;
	return 1;
}

int mixer_set_mute(int n, int mute)
{
	if (n < 0 || n >= nr_mixers)
		return 0;
	mixers[n].muted = !!mute;
	return 1;
}

int mixer_sts_stream_play(sts_mixer_stream_t* stream, int volume)
{
	if (!master)
		return -1;
	SDL_AudioDeviceID dev = lock_audio();
	float gain = clamp(0.0f, 1.0f, (float)volume / 100.0f);
	int voice = sts_mixer_play_stream(&master->mixer, stream, gain);
	unlock_audio(dev);
	return voice;
}

bool mixer_sts_stream_set_volume(int voice, int volume)
{
	if (!master || voice < 0 || voice >= STS_MIXER_VOICES)
		return false;
	SDL_AudioDeviceID dev = lock_audio();
	master->mixer.voices[voice].gain = clamp(0.0f, 1.0f, (float)volume / 100.0f);
	unlock_audio(dev);
	return true;
}

void mixer_sts_stream_stop(int voice)
{
	if (!master)
		return;
	SDL_AudioDeviceID dev = lock_audio();
	sts_mixer_stop_voice(&master->mixer, voice);
	unlock_audio(dev);
}

void mixer_pause(bool pause)
{
	audio_dev_lock();
	atomic_store(&g_user_audio_paused, pause);
	atomic_store(&mixer_paused, pause);
	SDL_AudioDeviceID dev = atomic_load(&audio_device);
	if (dev)
		SDL_PauseAudioDevice(dev, pause ? 1 : 0);
	audio_dev_unlock();
}

void ai5_audio_set_paused(int paused)
{
	mixer_pause(paused != 0);
}

static void mixer_retry_device_now(void)
{
	audio_dev_lock();
	if (!mixers || !master) {
		audio_dev_unlock();
		return;
	}
	SDL_AudioDeviceID dev = atomic_load(&audio_device);
	if (dev != 0) {
		if (SDL_GetAudioDeviceStatus(dev) == SDL_AUDIO_STOPPED) {
			SDL_AudioDeviceID old = atomic_exchange(&audio_device, 0);
			if (old)
				SDL_CloseAudioDevice(old);
		} else {
			bool paused = atomic_load(&g_user_audio_paused);
			atomic_store(&mixer_paused, paused);
			SDL_PauseAudioDevice(dev, paused ? 1 : 0);
			audio_dev_unlock();
			return;
		}
	}
	mixer_open_audio_device_locked();
	audio_dev_unlock();
}

void mixer_process_pending_retry(void)
{
#ifdef ELFHUB_IOS
	if (!atomic_exchange(&g_audio_retry_pending, false))
		return;
	mixer_retry_device_now();
#endif
}

void ai5_audio_retry_device(void)
{
#ifdef ELFHUB_IOS
	atomic_store(&g_audio_retry_pending, true);
#else
	mixer_retry_device_now();
#endif
}

void mixer_fini(void)
{
	audio_dev_lock();
	atomic_store(&g_audio_retry_pending, false);
	atomic_store(&g_user_audio_paused, false);
	atomic_store(&mixer_paused, true);
	SDL_AudioDeviceID dev = atomic_exchange(&audio_device, 0);
	if (dev) {
		SDL_PauseAudioDevice(dev, 1);
		SDL_CloseAudioDevice(dev);
	}
	if (mixers) {
		for (int i = 0; i < nr_mixers; i++) {
			free(mixers[i].name);
		}
		free(mixers);
		mixers = NULL;
		master = NULL;
		nr_mixers = 0;
	}
	audio_dev_unlock();
}
