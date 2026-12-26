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

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <time.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <getopt.h>

#if defined(ELFHUB_IOS) || defined(ELFHUB_SWITCH)
#ifndef SDL_MAIN_HANDLED
#define SDL_MAIN_HANDLED
#endif
#endif

#include <SDL.h>
#include <SDL_ttf.h>

#include "ai5.h"
#include "ai5/arc.h"
#include "ai5/game.h"
#include "ai5/mes.h"
#include "ai5/anim.h"
#include "nulib/file.h"
#include "nulib/string.h"
#include "nulib/utfsjis.h"

#include "ai5_platform.h"
#include "ai5_android.h"
#include "ai5_bridge.h"
#include "ai5_ai_translate.h"
#include "ai5_encoding.h"
#include "ai5_secdic.h"
#if defined(ELFHUB_IOS) || defined(ELFHUB_SWITCH)
#include "elfhub_platform.h"
#endif
#include "anim.h"
#include "asset.h"
#include "audio.h"
#include "backlog.h"
#include "classics.h"
#include "cursor.h"
#include "debug.h"
#include "game.h"
#include "gfx_private.h"
#include "ini.h"
#include "input.h"
#include "map.h"
#include "memory.h"
#include "savedata.h"
#include "sys.h"
#include "texthook.h"
#include "vm_private.h"

#ifdef EMBED_TAHOMA
extern const unsigned char font_tahoma[];
extern const unsigned int  font_tahoma_len;
#endif

extern void anim_reset(void);
extern void menu_reset(void);
extern void map_reset(void);
extern void dungeon_reset(void);
extern void classics_reset(void);
extern void input_reset(void);

#include "version.h"

#define DEFAULT_MSG_SKIP_DELAY 16
struct config config = {
	// XXX: Different games have different defaults for bMESTYPE/bDATATYPE.
	//      We follow Kakyuusei here because that's the only game (so far) that relies
	//      on the default rather than an explicit value in AI5WIN.ini
	.mes = { .mes_type = 1 },
	.data = { .data_type = 0 },
	.font_face = -1,
	.transition_speed = 1.0,
	.msg_skip_delay = DEFAULT_MSG_SKIP_DELAY,
	.volume.music = -1,
	.volume.se = -1,
	.volume.effect = -1,
	.volume.voice = -1,
	.controller = {
		.enabled = true,
#ifdef AI5_EMBEDDED
		.ui = true,
#endif
		.dead_zone = 0.15f,
		.cursor_speed = 16,
		.left_stick = CONFIG_STICK_CURSOR,
		.right_stick = CONFIG_STICK_CURSOR,
	},
};
bool yuno_eng = false;
static char *config_title_raw = NULL;
static bool ini_bg_arc_set = false;
static bool ini_mes_arc_set = false;
static bool ini_bgm_arc_set = false;
static bool ini_voice_arc_set = false;
static bool ini_voicesub_arc_set = false;
static bool ini_effect_arc_set = false;
static bool ini_data_arc_set = false;
static bool ini_priv_arc_set = false;
static bool ini_start_mes_set = false;
static bool ini_has_arc_section = false;

static string ini_clean_string(const char *raw)
{
	if (!raw)
		return NULL;
	while (*raw && isspace((unsigned char)*raw))
		raw++;
	size_t len = strlen(raw);
	while (len > 0 && isspace((unsigned char)raw[len - 1]))
		len--;
	if (len >= 2 && ((raw[0] == '"' && raw[len - 1] == '"')
			|| (raw[0] == '\'' && raw[len - 1] == '\''))) {
		raw++;
		len -= 2;
	}
	if (!len)
		return NULL;
	return string_new_len(raw, len);
}

static void ini_set_arc_name(struct config_arcfile *dst, const char *value, bool enable_arc)
{
	string cleaned = ini_clean_string(value);
	if (!cleaned)
		return;
	if (dst->name)
		string_free(dst->name);
	dst->name = cleaned;
	if (enable_arc)
		dst->arc = true;
}

static enum config_stick_behavior parse_stick_behavior(const char *str)
{
	if (!strcasecmp(str, "DISABLED"))
		return CONFIG_STICK_DISABLED;
	if (!strcasecmp(str, "CURSOR"))
		return CONFIG_STICK_CURSOR;
	if (!strcasecmp(str, "DPAD"))
		return CONFIG_STICK_DPAD;
	WARNING("Invalid stick configuration: \"%s\"", str);
	return CONFIG_STICK_DISABLED;
}

static int cfg_handler(void *user, const char *section, const char *name, const char *value)
{
	struct config *config = user;

#define MATCH(s, n) (!strcasecmp(section, s) && !strcasecmp(name, n))
	// [CONFIG]
	if (MATCH("CONFIG", "TITLE")) {
		free(config_title_raw);
		config_title_raw = strdup(value);
		if (config->title)
			string_free(config->title);
		config->title = sjis_cstring_to_utf8(value, strlen(value));
	} else if (MATCH("CONFIG", "STARTMES")) {
		string cleaned = ini_clean_string(value);
		if (cleaned) {
			if (config->start_mes)
				string_free(config->start_mes);
			config->start_mes = cleaned;
			ini_start_mes_set = true;
		}
	} else if (MATCH("CONFIG", "VOICE")) {
		config->voice = atoi(value);
	} else if (MATCH("CONFIG", "SOUND")) {
		config->sound = atoi(value);
	} else if (MATCH("CONFIG", "MUSIC")) {
		config->music = atoi(value);
	} else if (MATCH("CONFIG", "EFFECT")) {
		config->effect = atoi(value);
	} else if (MATCH("CONFIG", "SCREEN")) {
		config->screen = atoi(value);
	} else if (MATCH("CONFIG", "bNOTIFY")) {
		config->notify = atoi(value);
	} else if (MATCH("CONFIG", "DUNGEON") || MATCH("CONFIG", "bDEBUG")
			|| MATCH("CONFIG", "MOVE") || MATCH("CONFIG", "SUBMAP")
			|| MATCH("CONFIG", "SoundType") || MATCH("CONFIG", "TITLE1")
			|| MATCH("CONFIG", "Mode")) {
		// ignore
	// [GAME] (datsuijan2, AppSetup, Cai5*)
	} else if (MATCH("GAME", "APPTITLE")) {
		free(config_title_raw);
		config_title_raw = strdup(value);
		if (config->title)
			string_free(config->title);
		config->title = sjis_cstring_to_utf8(value, strlen(value));
	} else if (MATCH("GAME", "STARTDEF")) {
		string cleaned = ini_clean_string(value);
		if (cleaned) {
			if (config->start_def)
				string_free(config->start_def);
			config->start_def = cleaned;
		}
	} else if (MATCH("GAME", "STARTMES")) {
		string cleaned = ini_clean_string(value);
		if (cleaned) {
			if (config->start_mes)
				string_free(config->start_mes);
			config->start_mes = cleaned;
			ini_start_mes_set = true;
		}
	// [FILES] (datsuijan2)
	} else if (MATCH("FILES", "bCOMMES")) {
		config->mes.mes_type = atoi(value);
		config->mes.mes_type_set = true;
	} else if (MATCH("FILES", "bCOMDAT")) {
		config->data.data_type = atoi(value);
		config->data.data_type_set = true;
	} else if (MATCH("FILES", "bARCMES")) {
		config->file.mes.arc = atoi(value);
		ini_mes_arc_set = true;
	} else if (MATCH("FILES", "bARCDAT") || MATCH("FILES", "bARCDATA")) {
		config->file.data.arc = atoi(value);
		ini_data_arc_set = true;
	} else if (MATCH("FILES", "bARCPIC") || MATCH("FILES", "bARCBG")) {
		config->file.bg.arc = atoi(value);
		ini_bg_arc_set = true;
	} else if (MATCH("FILES", "bARCBGM")) {
		config->file.bgm.arc = atoi(value);
		ini_bgm_arc_set = true;
	} else if (MATCH("FILES", "bARCVOC") || MATCH("FILES", "bARCVOICE")) {
		config->file.voice.arc = atoi(value);
		ini_voice_arc_set = true;
	} else if (MATCH("FILES", "MESARCNAME")) {
		ini_set_arc_name(&config->file.mes, value, false);
	} else if (MATCH("FILES", "DATARCNAME") || MATCH("FILES", "DATAARCNAME")) {
		ini_set_arc_name(&config->file.data, value, false);
	} else if (MATCH("FILES", "PICARCNAME") || MATCH("FILES", "BGARCNAME")) {
		ini_set_arc_name(&config->file.bg, value, false);
	} else if (MATCH("FILES", "BGMARCNAME")) {
		ini_set_arc_name(&config->file.bgm, value, false);
	} else if (MATCH("FILES", "VOCARCNAME")) {
		ini_set_arc_name(&config->file.voice, value, false);
	// [SYSTEM] (AIWIN kisaku/hagesaku/kawarazakike + datsuijan2)
	} else if (MATCH("SYSTEM", "ARCDECODE")) {
		config->mes.xor_key = atoi(value) ? 0x55 : 0;
	// [Common] (2008 Elf Original / Reissue editions: Doukyuusei Original, Kakyuusei Original, etc.)
	} else if (MATCH("Common", "StartMes")) {
		string cleaned = ini_clean_string(value);
		if (cleaned) {
			if (config->start_mes)
				string_free(config->start_mes);
			config->start_mes = cleaned;
			ini_start_mes_set = true;
		}
	} else if (MATCH("Common", "MesType")) {
		config->mes.mes_type = atoi(value);
		config->mes.mes_type_set = true;
	} else if (MATCH("Common", "DataType")) {
		config->data.data_type = atoi(value);
		config->data.data_type_set = true;
	} else if (MATCH("Common", "BgType")) {
		config->graphics.bg_type = atoi(value);
	// [ARC] (2008 Elf Original / Reissue editions)
	} else if (MATCH("ARC", "IsArcMes")) {
		config->file.mes.arc = atoi(value);
		ini_mes_arc_set = true;
		ini_has_arc_section = true;
	} else if (MATCH("ARC", "ArcMesName")) {
		ini_set_arc_name(&config->file.mes, value, false);
		ini_has_arc_section = true;
	} else if (MATCH("ARC", "IsArcData")) {
		config->file.data.arc = atoi(value);
		ini_data_arc_set = true;
		ini_has_arc_section = true;
	} else if (MATCH("ARC", "ArcDataName")) {
		ini_set_arc_name(&config->file.data, value, false);
		ini_has_arc_section = true;
	} else if (MATCH("ARC", "IsArcBg")) {
		config->file.bg.arc = atoi(value);
		ini_bg_arc_set = true;
		ini_has_arc_section = true;
	} else if (MATCH("ARC", "ArcBgName")) {
		ini_set_arc_name(&config->file.bg, value, false);
		ini_has_arc_section = true;
	} else if (MATCH("ARC", "IsArcMusic") || MATCH("ARC", "IsArcBgm")) {
		config->file.bgm.arc = atoi(value);
		ini_bgm_arc_set = true;
		ini_has_arc_section = true;
	} else if (MATCH("ARC", "ArcMusicName") || MATCH("ARC", "ArcBgmName")) {
		ini_set_arc_name(&config->file.bgm, value, false);
		ini_has_arc_section = true;
	} else if (MATCH("ARC", "IsArcEffect")) {
		config->file.effect.arc = atoi(value);
		ini_effect_arc_set = true;
		ini_has_arc_section = true;
	} else if (MATCH("ARC", "ArcEffectName")) {
		ini_set_arc_name(&config->file.effect, value, false);
		ini_has_arc_section = true;
	} else if (MATCH("ARC", "IsArcVoice")) {
		config->file.voice.arc = atoi(value);
		ini_voice_arc_set = true;
		ini_has_arc_section = true;
	} else if (MATCH("ARC", "ArcVoiceName")) {
		if (config->file.voice.name && config->file.voice.name[0]) {
			/* e.g. hyakki has a second ArcVoiceName=Rapidfire.Arc */
			ini_set_arc_name(&config->file.voice2, value, true);
		} else {
			ini_set_arc_name(&config->file.voice, value, false);
		}
		ini_has_arc_section = true;
	} else if (MATCH("Music", "IsMusic")) {
		config->soundinfo.music = !!atoi(value);
	} else if (MATCH("Music", "Volume")) {
		config->volume.music = atoi(value);
	} else if (MATCH("Effect", "IsEffect")) {
		config->soundinfo.effect = !!atoi(value);
	} else if (MATCH("Effect", "Volume")) {
		config->volume.effect = atoi(value);
	} else if (MATCH("Voice", "IsVoice")) {
		config->soundinfo.voice = !!atoi(value);
	} else if (MATCH("Voice", "Volume")) {
		config->volume.voice = atoi(value);
	} else if (MATCH("Msg", "IsOneMes")) {
		config->d2008.is_one_mes = atoi(value);
	} else if (MATCH("Msg", "IsAutoMes")) {
		config->d2008.is_auto_mes = atoi(value);
	} else if (MATCH("Msg", "AutoMesSpeed")) {
		config->d2008.auto_mes_speed = atoi(value);
	} else if (MATCH("DispEffect", "IsPlay")) {
		config->d2008.disp_effect = atoi(value);
	} else if (MATCH("FILE", "StdCDDrive") || MATCH("FILE", "IsVrCDRom")
			|| MATCH("Font", "Mode") || MATCH("Font", "Face")
			|| MATCH("DirectDraw", "HellMode") || MATCH("DirectSound", "PlayMode")) {
		// ignore harmless Windows reissue UI/driver keys
	// [FILE]
	} else if (MATCH("FILE", "bARCBG")) {
		config->file.bg.arc = atoi(value);
		ini_bg_arc_set = true;
	} else if (MATCH("FILE", "bARCMES")) {
		config->file.mes.arc = atoi(value);
		ini_mes_arc_set = true;
	} else if (MATCH("FILE", "bARCBGM")) {
		config->file.bgm.arc = atoi(value);
		ini_bgm_arc_set = true;
	} else if (MATCH("FILE", "bARCVOICE")) {
		config->file.voice.arc = atoi(value);
		ini_voice_arc_set = true;
	} else if (MATCH("FILE", "bARCVOICESUB")) {
		config->file.voicesub.arc = atoi(value);
		ini_voicesub_arc_set = true;
	} else if (MATCH("FILE", "bARCEFFECT")) {
		config->file.effect.arc = atoi(value);
		ini_effect_arc_set = true;
	} else if (MATCH("FILE", "bARCDATA")) {
		config->file.data.arc = atoi(value);
		ini_data_arc_set = true;
	} else if (MATCH("FILE", "bARCPRIV")) {
		config->file.priv.arc = atoi(value);
		ini_priv_arc_set = true;
	} else if (MATCH("FILE", "ARCBGNAME")) {
		ini_set_arc_name(&config->file.bg, value, false);
	} else if (MATCH("FILE", "ARCMESNAME")) {
		ini_set_arc_name(&config->file.mes, value, false);
	} else if (MATCH("FILE", "ARCBGMNAME")) {
		ini_set_arc_name(&config->file.bgm, value, false);
	} else if (MATCH("FILE", "bCDROM")) {
		// ignore
	} else if (MATCH("FILE", "ARCVOICENAME") || MATCH("FILE", "ARCVOICENAME0")
			|| MATCH("FILE", "ARCVOICENAME1")) {
		ini_set_arc_name(&config->file.voice, value, false);
	} else if (MATCH("FILE", "ARCVOICENAME2") || MATCH("FILE", "ARCVOICE2NAME")) {
		ini_set_arc_name(&config->file.voice2, value, false);
	} else if (MATCH("FILE", "ARCVOICENAME3") || MATCH("FILE", "ARCVOICE3NAME")) {
		ini_set_arc_name(&config->file.voice3, value, false);
	} else if (MATCH("FILE", "ARCVOICENAME4") || MATCH("FILE", "ARCVOICE4NAME")) {
		ini_set_arc_name(&config->file.voice4, value, false);
	} else if (MATCH("FILE", "STARTMES")) {
		string cleaned = ini_clean_string(value);
		if (cleaned) {
			if (config->start_mes)
				string_free(config->start_mes);
			config->start_mes = cleaned;
			ini_start_mes_set = true;
		}
	} else if (MATCH("FILE", "ARCVOICESUBNAME")) {
		ini_set_arc_name(&config->file.voicesub, value, false);
	} else if (MATCH("FILE", "ARCEFFECTNAME")) {
		ini_set_arc_name(&config->file.effect, value, false);
	} else if (MATCH("FILE", "ARCDATANAME")) {
		ini_set_arc_name(&config->file.data, value, false);
	} else if (MATCH("FILE", "ARCSPECIALNAME")) {
		ini_set_arc_name(&config->file.priv, value, false);
	} else if (MATCH("FILE", "CDDRV")) {
		if (config->file.cddrv)
			string_free(config->file.cddrv);
		config->file.cddrv = string_new(value);
	} else if (MATCH("FILE", "MES")) {
		ini_set_arc_name(&config->file.mes, value, true);
		if (config->file.mes.arc)
			ini_mes_arc_set = true;
	} else if (MATCH("FILE", "PIC")) {
		ini_set_arc_name(&config->file.bg, value, true);
		if (config->file.bg.arc)
			ini_bg_arc_set = true;
	} else if (MATCH("FILE", "SEQ")) {
		ini_set_arc_name(&config->file.data, value, true);
		if (config->file.data.arc)
			ini_data_arc_set = true;
	} else if (MATCH("FILE", "BGM")) {
		ini_set_arc_name(&config->file.bgm, value, true);
		if (config->file.bgm.arc)
			ini_bgm_arc_set = true;
	} else if (MATCH("FILE", "SE")) {
		ini_set_arc_name(&config->file.effect, value, true);
		if (config->file.effect.arc)
			ini_effect_arc_set = true;
	} else if (MATCH("FILE", "SYSSE")) {
		ini_set_arc_name(&config->file.sysse, value, true);
	} else if (MATCH("FILE", "MOVIE")) {
		ini_set_arc_name(&config->file.movie, value, true);
	} else if (MATCH("FILE", "VOICE")) {
		ini_set_arc_name(&config->file.voice, value, true);
		if (config->file.voice.arc)
			ini_voice_arc_set = true;
	} else if (MATCH("FILE", "bMESTYPE")) {
		config->mes.mes_type = atoi(value);
		config->mes.mes_type_set = true;
	} else if (MATCH("FILE", "bDATATYPE")) {
		config->data.data_type = atoi(value);
		config->data.data_type_set = true;
	// [GRAPHICS]
	} else if (MATCH("GRAPHICS", "bBGTYPE")) {
		config->graphics.bg_type = atoi(value);
	// [MES]
	} else if (MATCH("MES", "bMESTYPE")) {
		config->mes.mes_type = atoi(value);
		config->mes.mes_type_set = true;
	// [DATA]
	} else if (MATCH("DATA", "bDATATYPE")) {
		config->data.data_type = atoi(value);
		config->data.data_type_set = true;
	// [MONITOR]
	} else if (MATCH("MONITOR", "SCREEN")) {
		config->monitor.screen = atoi(value);
	// [ENV]
	} else if (MATCH("ENV", "SOUNDBGM")) {
		config->soundinfo.music = !!atoi(value);
	} else if (MATCH("ENV", "SOUNDSE")) {
		config->soundinfo.effect = !!atoi(value);
	} else if (MATCH("ENV", "SOUNDVOICE")) {
		config->soundinfo.voice = !!atoi(value);
	} else if (MATCH("ENV", "VOLUMEBGM")) {
		config->volume.music = atoi(value);
	} else if (MATCH("ENV", "VOLUMESE")) {
		config->volume.se = atoi(value);
	} else if (MATCH("ENV", "VOLUMEVOICE")) {
		config->volume.voice = atoi(value);
	} else if (MATCH("ENV", "KETTEI")) {
		config->shuusaku.kettei = !!atoi(value);
	// [VOLUME] / [VOLUMEINFO]
	} else if (MATCH("VOLUME", "MUSIC") || MATCH("VOLUMEINFO", "MUSIC")) {
		config->volume.music = atoi(value);
	} else if (MATCH("VOLUME", "SE") || MATCH("VOLUMEINFO", "SE")) {
		config->volume.se = atoi(value);
	} else if (MATCH("VOLUME", "EFFECT") || MATCH("VOLUMEINFO", "EFFECT")) {
		config->volume.effect = atoi(value);
	} else if (MATCH("VOLUME", "VOICE") || MATCH("VOLUMEINFO", "VOICE")) {
		config->volume.voice = atoi(value);
	// [SOUNDINFO]
	} else if (MATCH("SOUNDINFO", "MUSIC")) {
		config->soundinfo.music = atoi(value);
	} else if (MATCH("SOUNDINFO", "VOICE")) {
		config->soundinfo.voice = atoi(value);
	} else if (MATCH("SOUNDINFO", "EFFECT")) {
		config->soundinfo.effect = atoi(value);
	// [ITEMWIN]
	} else if (MATCH("ITEMWIN", "X")) {
		config->itemwin.x = atoi(value);
	} else if (MATCH("ITEMWIN", "Y")) {
		config->itemwin.y = atoi(value);
	// [AI5SDL2]
	} else if (MATCH("AI5SDL2", "FONT")) {
		free(config->font_path);
		config->font_path = strdup(value);
	} else if (MATCH("AI5SDL2", "FONTFACE")) {
		config->font_face = atoi(value);
	} else if (MATCH("AI5SDL2", "TRANSITIONSPEED")) {
		config->transition_speed = clamp(0.0, 10.0, atof(value));
	} else if (MATCH("AI5SDL2", "MSGSKIPDELAY")) {
		config->msg_skip_delay = clamp(0, 5000, atoi(value));
	} else if (MATCH("AI5SDL2", "TEXTHOOKCLIPBOARD")) {
		config->texthook_clipboard = !!atoi(value);
	} else if (MATCH("AI5SDL2", "TEXTHOOKSTDOUT")) {
		config->texthook_stdout = !!atoi(value);
	} else if (MATCH("AI5SDL2", "NOWARPMOUSE")) {
		config->no_warp_mouse = !!atoi(value);
	} else if (MATCH("AI5SDL2", "MAPNOWALLSLIDE")) {
		config->map_no_wallslide = !!atoi(value);
	} else if (MATCH("CONTROLLER", "ENABLED")) {
		config->controller.enabled = !!atoi(value);
	} else if (MATCH("CONTROLLER", "DEADZONE")) {
		char *endptr;
		float f = strtof(value, &endptr);
		if (*value == '\0' || *endptr != '\0' || f < 0.0f || f > 1.0f)
			WARNING("Invalid value for CONTROLLER.DEADZONE: \"%s\"", value);
		else
			config->controller.dead_zone = f;
	} else if (MATCH("CONTROLLER", "CURSORSPEED")) {
		char *endptr;
		long i = strtol(value, &endptr, 10);
		if (*value == '\0' || *endptr != '\0' || i < 0 || i > 128)
			WARNING("Invalid value for CONTROLLER.CURSORSPEED: \"%s\"", value);
		else
			config->controller.cursor_speed = i;
	} else if (MATCH("CONTROLLER", "LEFTANALOG")) {
		config->controller.left_stick = parse_stick_behavior(value);
	} else if (MATCH("CONTROLLER", "RIGHTANALOG")) {
		config->controller.right_stick = parse_stick_behavior(value);
	} else if (MATCH("CONTROLLER", "LEFTTRIGGER")) {
		map_controller_button(INPUT_LTRIGGER_BUTTON,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "RIGHTTRIGGER")) {
		map_controller_button(INPUT_RTRIGGER_BUTTON,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "A")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_A,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "B")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_B,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "X")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_X,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "Y")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_Y,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "BACK")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_BACK,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "GUIDE")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_GUIDE,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "START")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_START,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "LEFTSTICK")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_LEFTSTICK,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "RIGHTSTICK")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_RIGHTSTICK,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "LEFTSHOULDER")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_LEFTSHOULDER,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "RIGHTSHOULDER")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "UP")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_DPAD_UP,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "DOWN")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_DPAD_DOWN,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "LEFT")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_DPAD_LEFT,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "RIGHT")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "MISC1")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_MISC1,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "PADDLE1")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_PADDLE1,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "PADDLE2")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_PADDLE2,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "PADDLE3")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_PADDLE3,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "PADDLE4")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_PADDLE4,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "TOUCHPAD")) {
		map_controller_button(SDL_CONTROLLER_BUTTON_TOUCHPAD,
				parse_input_event_type(value));
	} else if (MATCH("CONTROLLER", "UI")) {
		config->controller.ui = !!atoi(value);
	} else if (!strcasecmp(section, "SYSTEM") || !strcasecmp(section, "SYSTEMSTATE")
			|| !strcasecmp(section, "MULTIMEDIA") || !strcasecmp(section, "EASDJ2")
			|| !strcasecmp(section, "MEDIATYPE") || !strcasecmp(section, "MsgMode")
			|| !strcasecmp(section, "Msg") || !strcasecmp(section, "Mes")
			|| !strcasecmp(section, "Wheel") || !strcasecmp(section, "DispEffect")
			|| !strcasecmp(section, "ManVoice") || !strcasecmp(section, "WomanVoice")
			|| !strcasecmp(section, "SOUND") || !strcasecmp(section, "MESSAGE")
			|| !strcasecmp(section, "SELECT") || !strcasecmp(section, "WEEK_DATA")
			|| !strcasecmp(section, "WEEKEND_DATA") || !strcasecmp(section, "3DCONFIG")
			|| !strcasecmp(section, "Effect2") || !strcasecmp(section, "Se")
			|| !strcasecmp(section, "OPTION") || !strcasecmp(section, "Movie")
			|| !strcasecmp(section, "VOICE") || !strcasecmp(section, "Common")
			|| !strcasecmp(section, "ARC") || !strcasecmp(section, "DirectDraw")
			|| !strcasecmp(section, "DirectSound") || !strcasecmp(section, "Font")
			|| !strcasecmp(section, "CONFIG") || !strcasecmp(section, "VOLUME")
			|| !strcasecmp(section, "Battle") || !strcasecmp(section, "SYSTEMWND")
			|| !strcasecmp(section, "Map") || !strcasecmp(section, "NETWORK")
			|| !strcasecmp(section, "MAHJONGG") || !strcasecmp(section, "Reaction")
			|| !strcasecmp(section, "MONITOR") || !strncasecmp(section, "FACEWINDOW", 10)) {
		// Silently ignore harmless game-specific Windows INI settings
	} else {
		WARNING("Unknown INI value: %s.%s", section, name);
		return 0;
	}
#undef MATCH
	return 1;
}

static void usage(void)
{
	printf("Usage: ai5 [options] [inifile-or-directory]\n");
	printf("    --controller-cursor-speed=<n>  Set the cursor movement speed (default: 16)\n");
	printf("    --controller-dead-zone=<n>     Set the dead zone for analog stick input (default: 0.15)\n");
	printf("    --controller-disable           Disable controller input\n");
	printf("    --controller-ui                Use controller-friendly interface\n");
	printf("    -d, --debug                    Start in the debugger REPL\n");
	printf("    --font                         Specify the font\n");
	printf("    --font-face=<n>                Specify the font face index\n");
	printf("    --game=<game>                  Specify the game to run\n");
	printf("                                   (valid options are: yuno, yuno-eng)\n");
	printf("    -h, --help                     Display this message and exit\n");
	printf("    --msg-skip-delay=<ms>          Set the message skip delay time (default: %u)\n",
			DEFAULT_MSG_SKIP_DELAY);
	printf("    --no-warp-mouse                Don't move the mouse\n");
	printf("    --selftest                     Run built-in 640x480 diagnostic self-test\n");
	printf("    --headless                     Use software renderer without a window (with --selftest)\n");
	printf("    --shot=<path>                  Save diagnostic BMP screenshot (with --selftest)\n");
	printf("    --max-frames=<n>               Number of frames to render (with --selftest)\n");
	printf("    --texthook-clipboard           Copy text to the system clipboard\n");
	printf("    --texthook-stdout              Copy text to standard output\n");
	printf("    --transition-speed=<ms>        Set the speed of CG transition effects (default: 1.0)\n");
	printf("    --version                      Display the AI5-SDL2 version and exit\n");

	if (ai5_target_game == GAME_DOUKYUUSEI) {
		printf("    --map-no-wallslide       Don't slide character along walls of map\n");
	}

}

static _Noreturn void _usage_error(const char *fmt, ...)
{
	usage();
	puts("");

	va_list ap;
	va_start(ap, fmt);
	sys_verror(fmt, ap);
}
#define usage_error(fmt, ...) _usage_error("Error: " fmt "\n", ##__VA_ARGS__)

static bool dir_has_icase(const char *name)
{
	if (!name || !*name)
		return false;
	size_t len = strlen(name);
	char *norm = xmalloc(len + 1);
	for (size_t i = 0; i < len; i++)
		norm[i] = (name[i] == '\\') ? '/' : name[i];
	norm[len] = '\0';
	const char *q = norm;
	while (q[0] == '.' && q[1] == '/')
		q += 2;
	char *p = path_get_icase(q);
	free(norm);
	if (!p)
		return false;
	free(p);
	return true;
}

static bool dir_has_ext(const char *ext)
{
	DIR *d = opendir(".");
	if (!d)
		return false;
	struct dirent *ent;
	bool found = false;
	while ((ent = readdir(d)) != NULL) {
		const char *e = file_extension(ent->d_name);
		if (e && !strcasecmp(e, ext)) {
			found = true;
			break;
		}
	}
	closedir(d);
	return found;
}

static bool str_contains_icase(const char *haystack, const char *needle)
{
	if (!haystack || !needle || !*needle)
		return false;
	size_t nlen = strlen(needle);
	for (const char *p = haystack; *p; p++) {
		if (!strncasecmp(p, needle, nlen))
			return true;
	}
	return false;
}

static bool str_contains_word_icase(const char *haystack, const char *needle)
{
	if (!haystack || !needle || !*needle)
		return false;
	size_t nlen = strlen(needle);
	for (const char *p = haystack; *p; p++) {
		if (!strncasecmp(p, needle, nlen)) {
			bool left_ok = (p == haystack) || !isalnum((unsigned char)p[-1]);
			bool right_ok = !isalnum((unsigned char)p[nlen]);
			if (left_ok && right_ok)
				return true;
		}
	}
	return false;
}

static bool stem_equals_icase(const char *path, const char *target)
{
	if (!path || !*path || !target || !*target)
		return false;
	const char *end = path + strlen(path);
	while (end > path && (end[-1] == '/' || end[-1] == '\\'))
		end--;
	const char *base = end;
	while (base > path && base[-1] != '/' && base[-1] != '\\')
		base--;
	size_t blen = (size_t)(end - base);
	if (!blen)
		return false;
	const char *dot = NULL;
	for (const char *p = end; p > base; p--) {
		if (p[-1] == '.') {
			dot = p - 1;
			break;
		}
	}
	size_t slen = dot ? (size_t)(dot - base) : blen;
	size_t tlen = strlen(target);
	return slen == tlen && !strncasecmp(base, target, tlen);
}

static const char *game_description_for_id(enum ai5_game_id id)
{
	for (unsigned i = 0; i < ARRAY_SIZE(ai5_games); i++) {
		if (ai5_games[i].id == id)
			return ai5_games[i].description;
	}
	return "AI5WIN";
}

static bool has_aiwin_structure(void)
{
	return dir_has_icase("aiwin.ini") || dir_has_icase("syuusaku.ini")
		|| dir_has_icase("syuusak2.ini") || dir_has_icase("shuusaku.ini")
		|| dir_has_icase("syuusaku.exe") || dir_has_icase("shuusaku.exe")
		|| dir_has_icase("hagesaku.ini") || dir_has_icase("kisakudvd.ini")
		|| dir_has_icase("script.arc") || dir_has_icase("scriph.arc")
		|| dir_has_ext("awd") || dir_has_ext("awf")
		|| (dir_has_icase("mes.dat") && dir_has_icase("pic.dat"));
}

struct game_media_probe {
	bool has_s4_gp4;
	bool has_gp8;
	bool has_g16;
	bool has_24bit;
	bool has_aiwin;
};

static bool media_probed = false;
static struct game_media_probe media_probe = {0};
static struct game generic_game_copy;

#define NONOMURA_MES_NAME_SIZE 128
#define NONOMURA_VAR4_SIZE     2048
#define NONOMURA_MEM16_SIZE    4096
#define NONOMURA_VAR4_OFF      NONOMURA_MES_NAME_SIZE
#define NONOMURA_SV16_PTR_OFF  (NONOMURA_VAR4_OFF + NONOMURA_VAR4_SIZE)
#define NONOMURA_VAR16_OFF     (NONOMURA_SV16_PTR_OFF + 4)
#define NONOMURA_SYSVAR16_OFF  (NONOMURA_VAR16_OFF + 26 * 2)
#define NONOMURA_VAR32_OFF     (NONOMURA_SYSVAR16_OFF + 28 * 2)
#define NONOMURA_SYSVAR32_OFF  (NONOMURA_VAR32_OFF + 26 * 4)
#define NONOMURA_HEAP_OFF      (NONOMURA_SYSVAR32_OFF + 110 * 4)

static void nonomura_mem_restore(void)
{
	mem_set_sysvar16_ptr(NONOMURA_SYSVAR16_OFF);
	mem_set_sysvar32(mes_sysvar32_memory, offsetof(struct memory, mem16));
	mem_set_sysvar32(mes_sysvar32_file_data, offsetof(struct memory, file_data));
	mem_set_sysvar32(mes_sysvar32_menu_entry_addresses,
			offsetof(struct memory, menu_entry_addresses));
	mem_set_sysvar32(mes_sysvar32_menu_entry_numbers,
			offsetof(struct memory, menu_entry_numbers));
	mem_set_sysvar32(mes_sysvar32_map_data,
			offsetof(struct memory, map_data));
	mem_set_sysvar16(mes_sysvar16_index(MES_SYS_VAR_HEAP), NONOMURA_HEAP_OFF);
}

static void nonomura_mem_init(void)
{
	memory_ptr.mes_name = memory_raw;
	memory_ptr.var4 = memory_raw + NONOMURA_VAR4_OFF;
	memory_ptr.system_var16_ptr = memory_raw + NONOMURA_SV16_PTR_OFF;
	memory_ptr.var16 = memory_raw + NONOMURA_VAR16_OFF;
	memory_ptr.system_var16 = memory_raw + NONOMURA_SYSVAR16_OFF;
	memory_ptr.var32 = memory_raw + NONOMURA_VAR32_OFF;
	memory_ptr.system_var32 = memory_raw + NONOMURA_SYSVAR32_OFF;

	uint16_t init_flags = 0x27;
	if (game && game->flags[FLAG_LOAD_PALETTE]
			&& game->flags[FLAG_LOAD_PALETTE] != FLAG_ALWAYS_ON)
		init_flags |= (uint16_t)game->flags[FLAG_LOAD_PALETTE];
	mem_set_sysvar16(mes_sysvar16_flags, init_flags);
	mem_set_sysvar16(mes_sysvar16_text_start_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_y, 0);
	mem_set_sysvar16(mes_sysvar16_text_end_x, 640);
	mem_set_sysvar16(mes_sysvar16_text_end_y,
			(game && game->surface_sizes[0].h) ? game->surface_sizes[0].h : 480);
	mem_set_sysvar16(mes_sysvar16_bg_color, (game && game->bpp == 8) ? 7 : 0);
	mem_set_sysvar16(mes_sysvar16_fg_color, (game && game->bpp == 8) ? 15 : 0x7fff);
	mem_set_sysvar16(mes_sysvar16_font_width, 16);
	mem_set_sysvar16(mes_sysvar16_font_height, 16);
	mem_set_sysvar16(mes_sysvar16_font_weight, 1);
	mem_set_sysvar16(mes_sysvar16_char_space, 16);
	mem_set_sysvar16(mes_sysvar16_line_space, 16);
	mem_set_sysvar16(mes_sysvar16_cg_x, 0);
	mem_set_sysvar16(mes_sysvar16_cg_y, 0);
	if (mes_sysvar16_mask_color != MES_CODE_INVALID)
		mem_set_sysvar16(mes_sysvar16_mask_color, (game && game->bpp == 8) ? 8 : 0);
	mem_set_sysvar32(mes_sysvar32_cg_offset, 0x20000);
	nonomura_mem_restore();
}

static void nonomura_savedata(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: savedata_resume_load(sys_save_name(params)); break;
	case 1: savedata_resume_save(sys_save_name(params)); break;
	case 2: savedata_load(sys_save_name(params), NONOMURA_VAR4_OFF); break;
	case 3: savedata_save(sys_save_name(params), NONOMURA_VAR4_OFF); break;
	case 4: savedata_load_var4(sys_save_name(params)); break;
	case 5: savedata_save_var4(sys_save_name(params)); break;
	case 6: savedata_save_union_var4(sys_save_name(params)); break;
	case 7: {
		unsigned from = vm_expr_param(params, 2);
		unsigned to = vm_expr_param(params, 3);
		if (from > to || to >= game->var4_size) {
			WARNING("Invalid var4 slice [%u..%u] in System.savedata[7]", from, to);
			break;
		}
		savedata_load_var4_slice(sys_save_name(params), from, to);
		break;
	}
	case 8: {
		unsigned from = vm_expr_param(params, 2);
		unsigned to = vm_expr_param(params, 3);
		if (from > to || to >= game->var4_size) {
			WARNING("Invalid var4 slice [%u..%u] in System.savedata[8]", from, to);
			break;
		}
		savedata_save_var4_slice(sys_save_name(params), from, to);
		break;
	}
	case 9: {
		char src_name[16];
		snprintf(src_name, sizeof(src_name), "%s", sys_save_name(params));
		savedata_copy(src_name, _sys_save_name(vm_expr_param(params, 2)));
		break;
	}
	case 13: savedata_set_mes_name(sys_save_name(params), vm_string_param(params, 2)); break;
	default: WARNING("System.savedata.function[%u] not implemented", params->params[0].val); break;
	}
}

static void generic_aiwin_init_volume(int *val, int ch)
{
	if (*val < 0 || *val > 191)
		*val = 191;
	int vol = -6000 + (int)lroundf((*val / 191.f) * 6000.f);
	audio_set_volume(ch, vol);
}

static void generic_aiwin_anim_load_palette(uint8_t *src)
{
	uint8_t pal[256 * 4];
	memset(pal, 0, sizeof(pal));
	uint8_t *dst = pal + 10 * 4;
	for (int i = 0; i < 236; i++, src += 3, dst += 4) {
		// XXX: BRG -> BGR
		dst[0] = src[0];
		dst[1] = src[2];
		dst[2] = src[1];
		dst[3] = 1;
	}
	if (!mem_get_sysvar16(69))
		gfx_palette_set(pal + 10 * 4, 10, 16);
	gfx_palette_set(pal + 42 * 4, 42, 204);
}

static void generic_aiwin_init(void)
{
	if (game_shuusaku.fini)
		game_shuusaku.fini();
	generic_aiwin_init_volume(&config.volume.music, AUDIO_CH_BGM);
	generic_aiwin_init_volume(&config.volume.se, AUDIO_CH_SE0);
	generic_aiwin_init_volume(&config.volume.voice, AUDIO_CH_VOICE0);
	asset_effect_is_bgm = false;
	text_shadow = TEXT_SHADOW_B;
	gfx_text_set_size(16, 1);
	anim_frame_t = 20;
	anim_load_palette = generic_aiwin_anim_load_palette;
}

static void generic_gp8_anim_load_palette(uint8_t *src)
{
	uint8_t pal[256 * 4];
	memset(pal, 0, sizeof(pal));
	uint8_t *dst = pal;
	for (int i = 0; i < 236; i++, src += 3, dst += 4) {
		// XXX: BRG -> BGR
		dst[0] = src[0];
		dst[1] = src[2];
		dst[2] = src[1];
		dst[3] = 1;
	}
	gfx_palette_set(pal, 0, 236);
}

static void generic_gp8_init(void)
{
	if (game_doukyuusei2.fini)
		game_doukyuusei2.fini();
	map_version = MAP_VERSION_OLD;
	text_shadow = TEXT_SHADOW_A;
	gfx_update_palette(0, 256);
	anim_load_palette = generic_gp8_anim_load_palette;
}

static void generic_classics_init(void)
{
	asset_effect_is_bgm = false;
}

static struct game *use_generic_profile(const struct game *base)
{
	generic_game_copy = *base;
	generic_game_copy.is_generic = true;
	generic_game_copy.update = NULL;
	generic_game_copy.handle_event = NULL;
	generic_game_copy.fini = base->fini;
	memset(generic_game_copy.util, 0, sizeof(generic_game_copy.util));
	if (base == &game_shuusaku) {
		generic_game_copy.init = generic_aiwin_init;
	} else if (base == &game_generic_24bit) {
		generic_game_copy.init = base->init;
		generic_game_copy.handle_event = base->handle_event;
	} else if (base == &game_doukyuusei2) {
		generic_game_copy.id = (enum ai5_game_id)-1;
		generic_game_copy.init = generic_gp8_init;
		generic_game_copy.update = base->update;
	} else if (base == &game_yuno) {
		generic_game_copy.init = generic_classics_init;
		generic_game_copy.util[1] = classics_get_text_colors;
	} else {
		generic_game_copy.init = NULL;
	}
	return &generic_game_copy;
}

static void probe_classify_name(const char *name, struct game_media_probe *out)
{
	if (!name)
		return;
	const char *ext = file_extension(name);
	if (!ext || !*ext)
		return;
	if (!strcasecmp(ext, "s4") || !strcasecmp(ext, "gp4")) {
		out->has_s4_gp4 = true;
	} else if (!strcasecmp(ext, "gp8") || !strcasecmp(ext, "gpx")) {
		out->has_gp8 = true;
	} else if (!strcasecmp(ext, "g16")) {
		out->has_g16 = true;
	} else if (!strcasecmp(ext, "g24") || !strcasecmp(ext, "g32")
			|| !strcasecmp(ext, "akb") || !strcasecmp(ext, "gcc")
			|| !strcasecmp(ext, "gpr") || !strcasecmp(ext, "mmo")) {
		out->has_24bit = true;
	} else if (!strcasecmp(ext, "awd") || !strcasecmp(ext, "awf")) {
		out->has_aiwin = true;
	}
}

static void probe_archive_entries(const char *arc_name, struct game_media_probe *out)
{
	if (!arc_name || !*arc_name)
		return;
	char *path = path_get_icase(arc_name);
	if (!path)
		return;
	struct archive *arc = archive_open(path, ARCHIVE_RAW);
	free(path);
	if (!arc)
		return;
	if (arc->meta.type == ARCHIVE_TYPE_DAT
			|| arc->meta.type == ARCHIVE_TYPE_AWD
			|| arc->meta.type == ARCHIVE_TYPE_AWF) {
		out->has_aiwin = true;
	}
	unsigned scanned = 0;
	struct archive_data *ent;
	archive_foreach(ent, arc) {
		probe_classify_name(ent->name, out);
		if (++scanned >= 256 && (out->has_24bit || out->has_g16 || out->has_gp8 || out->has_s4_gp4))
			break;
	}
	archive_close(arc);
}

static const struct game_media_probe *probe_game_media(void)
{
	if (media_probed)
		return &media_probe;
	memset(&media_probe, 0, sizeof(media_probe));
	media_probe.has_aiwin = has_aiwin_structure();

	// 1. Scan loose files in game directory
	DIR *d = opendir(".");
	if (d) {
		struct dirent *ent;
		while ((ent = readdir(d)) != NULL) {
			if (ent->d_name[0] == '.')
				continue;
			probe_classify_name(ent->d_name, &media_probe);
		}
		closedir(d);
	}

	// 2. Inspect entries inside configured and common CG/DATA/MES archives
	const char *candidates[] = {
		config.file.bg.name,
		config.file.data.name,
		config.file.mes.name,
		"BG.ARC",
		"BGCHN.ARC",
		"BG.CHS",
		"BITMAP.ARC",
		"GCC.ARC",
		"MMO.ARC",
		"PIC.DAT",
		"GRP.ARC",
		"CG.ARC",
		"BG.DAT",
		"DATA.ARC",
		"DATA.CHS",
		"SEQUENCE.ARC",
		"MES.ARC",
		"MESCHN.ARC",
		"MES.CHS",
		"SCRIPH.ARC",
		"SCRIPT.ARC",
		"MES.DAT",
	};
	for (unsigned i = 0; i < ARRAY_SIZE(candidates); i++) {
		if (!candidates[i] || !candidates[i][0])
			continue;
		bool dup = false;
		for (unsigned j = 0; j < i; j++) {
			if (candidates[j] && !strcasecmp(candidates[i], candidates[j])) {
				dup = true;
				break;
			}
		}
		if (!dup)
			probe_archive_entries(candidates[i], &media_probe);
	}

	media_probed = true;
	return &media_probe;
}

static void select_generic_profile_from_media(const char *name, bool prefer_allstars, bool allow_aiwin)
{
	const struct game_media_probe *m = probe_game_media();
	if (allow_aiwin && m->has_aiwin) {
		NOTICE("Booting \"%s\" with AIWIN (shuusaku) fallback profile", name);
		ai5_set_game("shuusaku");
		game = use_generic_profile(&game_shuusaku);
	} else if (m->has_24bit) {
		NOTICE("Booting \"%s\" with generic 24-bit AI5WIN profile", name);
		ai5_target_game = GAME_YUKINOJOU;
		mes_set_game(GAME_YUKINOJOU);
		anim_set_game(GAME_AI_SHIMAI);
		game = use_generic_profile(&game_generic_24bit);
	} else if (m->has_s4_gp4) {
		NOTICE("Booting \"%s\" with classics (yuno) fallback profile", name);
		ai5_set_game("yuno");
		game = use_generic_profile(&game_yuno);
	} else if (m->has_gp8) {
		NOTICE("Booting \"%s\" with 8-bit AI5WIN (doukyuusei2) fallback profile", name);
		ai5_set_game("doukyuusei2");
		game = use_generic_profile(&game_doukyuusei2);
	} else if (prefer_allstars) {
		NOTICE("Booting \"%s\" with 16-bit AI5WIN (beyond/allstars) fallback profile", name);
		ai5_set_game("allstars");
		game = use_generic_profile(&game_beyond);
		game->init = allstars_init;
		game->sys[17] = allstars_sys_map;
	} else {
		NOTICE("Booting \"%s\" with 16-bit AI5WIN (isaku) fallback profile", name);
		ai5_set_game("isaku");
		game = use_generic_profile(&game_isaku);
	}
}

static char *resolve_probe_path(const char *raw)
{
	if (!raw || !*raw)
		return NULL;
	size_t len = strlen(raw);
	char *norm = xmalloc(len + 1);
	for (size_t i = 0; i < len; i++)
		norm[i] = (raw[i] == '\\') ? '/' : raw[i];
	norm[len] = '\0';
	const char *p = norm;
	while (p[0] == '.' && p[1] == '/')
		p += 2;
	char *path = path_get_icase(p);
	free(norm);
	return path;
}

static bool is_doukyuusei_2008_dir(void)
{
	if (config.file.bg.name && str_contains_icase(config.file.bg.name, "mmo"))
		return true;
	char *mmo_p = path_get_icase("ELFIMAGE/mmo.arc");
	if (!mmo_p)
		mmo_p = path_get_icase("mmo.arc");
	if (mmo_p) {
		free(mmo_p);
		return true;
	}
	if (ini_has_arc_section)
		return true;
	// Check mes.arc for LIBLARY.LIB or START.MES starting with 00 00 00 00 1f
	const char *mes_cands[] = { config.file.mes.name, "ELFIMAGE/mes.arc", "mes.arc" };
	for (unsigned i = 0; i < ARRAY_SIZE(mes_cands); i++) {
		char *p = resolve_probe_path(mes_cands[i]);
		if (!p)
			continue;
		struct archive *arc = archive_open(p, 0);
		free(p);
		if (!arc)
			continue;
		bool match = false;
		if (archive_get_index(arc, "LIBLARY.LIB") >= 0) {
			match = true;
		} else {
			struct archive_data *st = archive_get(arc, "START.MES");
			if (st) {
				if (st->size >= 5 && st->data[0] == 0x00 && st->data[1] == 0x00
						&& st->data[2] == 0x00 && st->data[3] == 0x00
						&& st->data[4] == 0x1f) {
					match = true;
				}
				archive_data_release(st);
			}
		}
		archive_close(arc);
		if (match)
			return true;
	}
	// Check loose START.MES
	char *st_p = path_get_icase("START.MES");
	if (st_p) {
		FILE *fp = fopen(st_p, "rb");
		free(st_p);
		if (fp) {
			uint8_t hdr[5] = {0};
			bool match = (fread(hdr, 1, 5, fp) == 5 && hdr[0] == 0x00 && hdr[1] == 0x00
					&& hdr[2] == 0x00 && hdr[3] == 0x00 && hdr[4] == 0x1f);
			fclose(fp);
			if (match)
				return true;
		}
	}
	return false;
}

static bool set_game(const char *name)
{
	if (!name || !*name || !strcasecmp(name, "auto"))
		return false;

	yuno_eng = false;

	if (!strcasecmp(name, "yuno-eng") || !strcasecmp(name, "yuno_eng")) {
		yuno_eng = true;
		ai5_set_game("yuno");
		game = &game_yuno;
		return true;
	}
	if (!strcasecmp(name, "yuno")) {
		ai5_set_game("yuno");
		game = &game_yuno;
		return true;
	}
	if (!strcasecmp(name, "aishimai") || !strcasecmp(name, "ai_shimai") || !strcasecmp(name, "ai-shimai")) {
		ai5_set_game("aishimai");
		game = &game_ai_shimai;
		return true;
	}
	if (!strcasecmp(name, "isaku") || !strcasecmp(name, "isaku98")) {
		ai5_set_game("isaku");
		game = &game_isaku;
		return true;
	}
	if (!strcasecmp(name, "shuusaku") || !strcasecmp(name, "syuusaku")) {
		ai5_set_game("shuusaku");
		game = &game_shuusaku;
		return true;
	}
	if (!strcasecmp(name, "shangrlia")) {
		ai5_set_game("shangrlia");
		game = &game_shangrlia;
		return true;
	}
	if (!strcasecmp(name, "shangrlia2")) {
		ai5_set_game("shangrlia2");
		game = &game_shangrlia;
		return true;
	}
	if (!strcasecmp(name, "beyond") || !strcasecmp(name, "be-yond") || !strcasecmp(name, "be_yond")) {
		ai5_set_game("beyond");
		game = &game_beyond;
		return true;
	}
	if (!strcasecmp(name, "allstars")) {
		ai5_set_game("allstars");
		game = use_generic_profile(&game_beyond);
		game->id = GAME_ALLSTARS;
		game->init = allstars_init;
		game->sys[17] = allstars_sys_map;
		return true;
	}
	if (!strcasecmp(name, "kakyuusei2") || !strcasecmp(name, "kakyusei2")) {
		NOTICE("Booting \"%s\" with Cai5* (kakyuusei2) profile", name);
		ai5_set_game("kakyuusei2");
		game = cai5_get_game(GAME_KAKYUUSEI2);
		if (!config.data.data_type_set)
			config.data.data_type = 1;
		return true;
	}
	if (!strcasecmp(name, "hanatohebi") || !strcasecmp(name, "hanahebi")) {
		NOTICE("Booting \"%s\" with Cai5* (hanatohebi 2D) profile", name);
		ai5_set_game("hanatohebi");
		game = cai5_get_game(GAME_HANATOHEBI);
		if (!config.data.data_type_set)
			config.data.data_type = 1;
		return true;
	}
	if (!strcasecmp(name, "datsuijan3")) {
		NOTICE("Booting \"%s\" with Cai5* (datsuijan3 800x600) profile", name);
		ai5_set_game("datsuijan3");
		game = cai5_get_game(GAME_DATSUIJAN3);
		if (!config.data.data_type_set)
			config.data.data_type = 1;
		return true;
	}
	if (!strcasecmp(name, "raimuiro_ryuukitan_x") || !strcasecmp(name, "raimuiro-ryuukitan-x")
			|| !strcasecmp(name, "raimuiro_ryuukitan")) {
		NOTICE("Booting \"%s\" with Cai5* (raimuiro_ryuukitan_x) profile", name);
		ai5_set_game("raimuiro_ryuukitan_x");
		game = cai5_get_game(GAME_RAIMUIRO_RYUUKITAN_X);
		if (!config.data.data_type_set)
			config.data.data_type = 1;
		return true;
	}
	if (!strcasecmp(name, "kakyuusei") || !strcasecmp(name, "kakyusei")) {
		ai5_set_game("kakyuusei");
		game = &game_kakyuusei;
		if ((!ini_voice_arc_set || config.file.voice.arc)
				&& !config.file.voice.name && dir_has_icase("EVENT.ARC")) {
			config.file.voice.arc = true;
			config.file.voice.name = string_new("EVENT.ARC");
		}
		if ((!ini_voice_arc_set || config.file.voice.arc)
				&& !config.file.voice2.name && dir_has_icase("EVERY.ARC")) {
			config.file.voice2.arc = true;
			config.file.voice2.name = string_new("EVERY.ARC");
		}
		return true;
	}
	if (!strcasecmp(name, "doukyuusei-2008") || !strcasecmp(name, "doukyuusei_2008")
			|| !strcasecmp(name, "doukyuusei2008")) {
		NOTICE("Booting \"%s\" with Doukyuusei Original (2008) profile", name);
		ai5_set_game("doukyuusei-2008");
		game = &game_doukyuusei_2008;
		return true;
	}
	if (!strcasecmp(name, "doukyuusei") || !strcasecmp(name, "doukyusei")
			|| !strcasecmp(name, "doukyuusei-win")) {
		if (is_doukyuusei_2008_dir()) {
			NOTICE("Detected Doukyuusei Original (2008) directory; selecting doukyuusei-2008 profile");
			ai5_set_game("doukyuusei-2008");
			game = &game_doukyuusei_2008;
			return true;
		}
		ai5_set_game("doukyuusei");
		game = &game_doukyuusei;
		return true;
	}
	if (!strcasecmp(name, "doushuusei")) {
		NOTICE("Booting \"%s\" with Doukyuusei (1999 Win95) profile", name);
		ai5_set_game("doukyuusei");
		game = &game_doukyuusei;
		return true;
	}
	if (!strcasecmp(name, "generic-24bit") || !strcasecmp(name, "generic_24bit")) {
		NOTICE("Booting \"%s\" with generic 24-bit AI5WIN profile", name);
		ai5_target_game = GAME_YUKINOJOU;
		mes_set_game(GAME_YUKINOJOU);
		anim_set_game(GAME_AI_SHIMAI);
		game = use_generic_profile(&game_generic_24bit);
		return true;
	}
	if (!strcasecmp(name, "doukyuusei2") || !strcasecmp(name, "doukyusei2")) {
		ai5_set_game("doukyuusei2");
		game = &game_doukyuusei2;
		return true;
	}
	if (!strcasecmp(name, "doukyuusei2-dl") || !strcasecmp(name, "doukyuusei2_dl")) {
		ai5_set_game("doukyuusei2-dl");
		game = &game_doukyuusei2;
		return true;
	}

	/* Related AI5WIN / AIWIN titles: boot with best-matching runtime profile */
	if (!strcasecmp(name, "kawarazaki") || !strcasecmp(name, "kawarazakike")
			|| !strcasecmp(name, "kawarazaki-ke")) {
		NOTICE("Booting \"%s\" with 24-bit AIWIN (kawarazakike) profile", name);
		ai5_set_game("kawarazakike");
		game = &game_aiwin_24;
		if (!config.mes.mes_type_set)
			config.mes.mes_type = 0;
		if (!config.data.data_type_set)
			config.data.data_type = 0;
		if (!config.start_mes)
			config.start_mes = string_new("STARTUP.MES");
		return true;
	}
	if (!strcasecmp(name, "kisaku")) {
		NOTICE("Booting \"%s\" with 16-bit AIWIN (kisaku) profile", name);
		ai5_set_game("kisaku");
		game = &game_aiwin_16;
		game->id = GAME_KISAKU;
		if (!config.mes.mes_type_set)
			config.mes.mes_type = 0;
		if (!config.data.data_type_set)
			config.data.data_type = 0;
		if (!config.start_mes)
			config.start_mes = string_new("STARTUP.MES");
		if (config.mes.xor_key == 0 && (dir_has_icase("kisakudvd.ini")
				|| dir_has_icase("scriph.arc") || dir_has_icase("kisakudvd.exe")))
			config.mes.xor_key = 0x55;
		return true;
	}
	if (!strcasecmp(name, "kisaku-anim") || !strcasecmp(name, "kisaku_anim")) {
		NOTICE("Booting \"%s\" with generic 24-bit AI5WIN profile + kisaku-anim archive cipher", name);
		ai5_target_game = GAME_KISAKU_ANIM;
		mes_set_game(GAME_KISAKU_ANIM);
		anim_set_game(GAME_AI_SHIMAI);
		game = use_generic_profile(&game_generic_24bit);
		return true;
	}
	if (!strcasecmp(name, "nonomura")) {
		const struct game_media_probe *m = probe_game_media();
		if (is_doukyuusei_2008_dir() || m->has_24bit) {
			NOTICE("Booting \"%s\" with Cai5* (2008 nonomura) profile", name);
			ai5_set_game("nonomura");
			game = cai5_get_game(GAME_NONOMURA);
			if (!config.data.data_type_set)
				config.data.data_type = 1;
			return true;
		}
		const struct game *base;
		enum ai5_game_id anim_gid;
		if (m->has_s4_gp4) {
			base = &game_yuno;
			anim_gid = GAME_YUNO;
		} else if (m->has_gp8) {
			base = &game_doukyuusei2;
			anim_gid = GAME_DOUKYUUSEI2;
		} else if (m->has_g16) {
			base = &game_isaku;
			anim_gid = GAME_ISAKU;
		} else {
			base = &game_doukyuusei2;
			anim_gid = GAME_DOUKYUUSEI2;
		}
		NOTICE("Booting \"%s\" with classic Nonomura opcodes (base %dbpp)", name, base->bpp);
		ai5_set_game("nonomura");
		anim_set_game(anim_gid);
		game = use_generic_profile(base);
		game->id = GAME_NONOMURA;
		if (!m->has_s4_gp4) {
			for (unsigned i = 0; i < ARRAY_SIZE(game->surface_sizes); i++) {
				if (game->surface_sizes[i].w == 640 && game->surface_sizes[i].h == 400)
					game->surface_sizes[i].h = 480;
			}
		}
		game->mem_init = nonomura_mem_init;
		game->mem_restore = nonomura_mem_restore;
		game->var4_size = NONOMURA_VAR4_SIZE;
		game->mem16_size = NONOMURA_MEM16_SIZE;
		if (base == &game_yuno)
			game->sys[4] = nonomura_savedata;
		vm_install_nonomura_ops(game);
		return true;
	}
	if (!strcasecmp(name, "koihime")) {
		const struct game_media_probe *m = probe_game_media();
		if (m->has_24bit) {
			NOTICE("Booting \"%s\" with generic 24-bit AI5WIN profile", name);
			ai5_target_game = GAME_KOIHIME;
			mes_set_game(GAME_YUKINOJOU);
			anim_set_game(GAME_AI_SHIMAI);
			game = use_generic_profile(&game_generic_24bit);
		} else {
			NOTICE("Booting \"%s\" with 16-bit AI5WIN (elle/koihime) profile", name);
			ai5_set_game("koihime");
			game = &game_elle_koihime;
			game->id = GAME_KOIHIME;
		}
		return true;
	}
	if (!strcasecmp(name, "yukinojou")) {
		NOTICE("Booting \"%s\" with dedicated 24-bit Yukinojou profile", name);
		ai5_set_game("yukinojou");
		game = &game_yukinojou;
		return true;
	}
	if (!strcasecmp(name, "yukinojou2")) {
		NOTICE("Booting \"%s\" with dedicated 24-bit Yukinojou 2 profile", name);
		ai5_set_game("yukinojou2");
		game = &game_yukinojou2;
		return true;
	}
	if (!strcasecmp(name, "refrain_blue") || !strcasecmp(name, "refrainblue")
			|| !strcasecmp(name, "refrain-blue")) {
		NOTICE("Booting \"%s\" with dedicated Refrain Blue profile", name);
		ai5_set_game("refrain_blue");
		game = &game_refrain_blue;
		if (!config.mes.mes_type_set)
			config.mes.mes_type = 0;
		if (!config.data.data_type_set)
			config.data.data_type = 0;
		if (!config.start_mes)
			config.start_mes = string_new("MAIN.MES");
		if (!config.file.bgm.name && dir_has_icase("BGM.ARC"))
			config.file.bgm.name = string_new("BGM.ARC");
		if (!ini_bgm_arc_set && !config.file.bgm.arc && config.file.bgm.name
				&& dir_has_icase(config.file.bgm.name))
			config.file.bgm.arc = true;
		if (!config.file.voice.name) {
			if (dir_has_icase("VOICEMEN.ARC"))
				config.file.voice.name = string_new("VOICEMEN.ARC");
			else if (dir_has_icase("VOICE3.ARC"))
				config.file.voice.name = string_new("VOICE3.ARC");
		}
		if (!config.file.voice2.name) {
			if (dir_has_icase("VOICEGIRLS.ARC"))
				config.file.voice2.name = string_new("VOICEGIRLS.ARC");
			else if (dir_has_icase("VOICE1.ARC"))
				config.file.voice2.name = string_new("VOICE1.ARC");
		}
		if (!config.file.voice3.name) {
			if (dir_has_icase("VOICEOTHER.ARC"))
				config.file.voice3.name = string_new("VOICEOTHER.ARC");
			else if (dir_has_icase("VOICE2.ARC"))
				config.file.voice3.name = string_new("VOICE2.ARC");
		}
		if (!ini_voice_arc_set) {
			if (config.file.voice.name && dir_has_icase(config.file.voice.name))
				config.file.voice.arc = true;
			if (config.file.voice2.name && dir_has_icase(config.file.voice2.name))
				config.file.voice2.arc = true;
			if (config.file.voice3.name && dir_has_icase(config.file.voice3.name))
				config.file.voice3.arc = true;
		}
		return true;
	}
	if (!strcasecmp(name, "raimuiro_senkitan") || !strcasecmp(name, "raimuiro-senkitan")
			|| !strcasecmp(name, "raimuiro")) {
		NOTICE("Booting \"%s\" with Cai5* (raimuiro_senkitan) profile", name);
		ai5_set_game("raimuiro_senkitan");
		game = cai5_get_game(GAME_RAIMUIRO_SENKITAN);
		if (!config.data.data_type_set)
			config.data.data_type = 1;
		return true;
	}
	if (!strcasecmp(name, "dragon_knight4") || !strcasecmp(name, "dragonknight4")
			|| !strcasecmp(name, "dragon-knight4") || !strcasecmp(name, "dk4")) {
		NOTICE("Booting \"%s\" with Cai5* (dragon_knight4) profile", name);
		ai5_set_game("dragon_knight4");
		game = cai5_get_game(GAME_DRAGON_KNIGHT4);
		if (!config.data.data_type_set)
			config.data.data_type = 1;
		return true;
	}
	if (!strcasecmp(name, "hagesaku")) {
		NOTICE("Booting \"%s\" with 16-bit AIWIN (hagesaku) profile", name);
		ai5_set_game("hagesaku");
		game = &game_aiwin_16;
		game->id = GAME_HAGESAKU;
		if (!config.mes.mes_type_set)
			config.mes.mes_type = 0;
		if (!config.data.data_type_set)
			config.data.data_type = 0;
		if (!config.start_mes)
			config.start_mes = string_new("STARTUP.MES");
		return true;
	}
	if (!strcasecmp(name, "datsuijan2") || !strcasecmp(name, "allstars2")) {
		NOTICE("Booting \"%s\" with dedicated Datsuijan 2 profile", name);
		ai5_set_game("datsuijan2");
		game = &game_datsuijan2;
		if (!config.data.data_type_set)
			config.data.data_type = 1;
		return true;
	}
	if (!strcasecmp(name, "hyakki")) {
		NOTICE("Booting \"%s\" with dedicated 16-bit Hyakki profile", name);
		ai5_set_game("hyakki");
		game = &game_hyakki;
		if (!config.data.data_type_set)
			config.data.data_type = 1;
		return true;
	}
	if (!strcasecmp(name, "words_worth") || !strcasecmp(name, "wordsworth")
			|| !strcasecmp(name, "words-worth")) {
		select_generic_profile_from_media(name, false, false);
		return true;
	}
	if (!strcasecmp(name, "tousaku")) {
		select_generic_profile_from_media(name, false, true);
		return true;
	}
	if (!strcasecmp(name, "elle")) {
		const struct game_media_probe *m = probe_game_media();
		if (m->has_g16 || (dir_has_icase("DATA.ARC") && dir_has_icase("BG.ARC") && !m->has_s4_gp4)) {
			NOTICE("Booting \"%s\" with 16-bit AI5WIN (elle/koihime) profile", name);
			ai5_set_game("elle");
			game = &game_elle_koihime;
			game->id = GAME_ELLE;
		} else if (m->has_24bit || m->has_gp8) {
			select_generic_profile_from_media(name, false, false);
		} else {
			NOTICE("Booting \"%s\" with classics (yuno) fallback profile", name);
			ai5_set_game("yuno");
			game = use_generic_profile(&game_yuno);
		}
		return true;
	}

	WARNING("Unrecognized game ID \"%s\"; will auto-detect best matching profile", name);
	return false;
}

static const char *match_game_from_title_str(const char *t)
{
	if (!t || !*t)
		return NULL;
	if (!strcmp(t, "YU-NO - The Girl that Chants Love at the Edge of the World"))
		return "yuno-eng";
	if (str_contains_icase(t, "YU-NO") || strstr(t, "この世の果てで恋を唄う少女")
			|| strstr(t, "在世界尽头咏唱恋曲的少女"))
		return "yuno";
	if (strstr(t, "ｼｬﾝｸﾞﾘﾗ2") || str_contains_icase(t, "SHANGRLIA2"))
		return "shangrlia2";
	if (strstr(t, "ｼｬﾝｸﾞﾘﾗ") || str_contains_icase(t, "SHANGRLIA") || strstr(t, "香格里拉"))
		return "shangrlia";
	if ((strstr(t, "鬼作") && strstr(t, "アニメ"))
			|| str_contains_icase(t, "KISAKU-ANIM") || str_contains_icase(t, "KISAKU_ANIM"))
		return "kisaku-anim";
	if (strstr(t, "鬼作") || str_contains_icase(t, "KISAKU"))
		return "kisaku";
	if (strstr(t, "遺作") || strstr(t, "遗作") || str_contains_icase(t, "ISAKU"))
		return "isaku";
	if (strstr(t, "臭作") || str_contains_icase(t, "SHUUSAKU") || str_contains_icase(t, "SYUUSAKU"))
		return "shuusaku";
	if (strstr(t, "禿作") || strstr(t, "秃作") || str_contains_icase(t, "HAGESAKU"))
		return "hagesaku";
	if (strstr(t, "盗作") || str_contains_icase(t, "TOUSAKU"))
		return "tousaku";
	if (strstr(t, "河原崎") || str_contains_icase(t, "KAWARAZAKI"))
		return "kawarazakike";
	if (strstr(t, "愛姉妹") || strstr(t, "爱姐妹") || str_contains_icase(t, "AISHIMAI"))
		return "aishimai";
	if (strstr(t, "同臭生") || str_contains_icase(t, "DOUSHUUSEI"))
		return "doushuusei";
	if ((strstr(t, "同級生２") || strstr(t, "同級生2") || strstr(t, "同级生２") || strstr(t, "同级生2")
			|| str_contains_icase(t, "DOUKYUSEI2") || str_contains_icase(t, "DOUKYUUSEI2"))
			&& (strstr(t, "ＤＬ") || str_contains_word_icase(t, "DL") || strstr(t, "ダウンロード")))
		return "doukyuusei2-dl";
	if (strstr(t, "同級生２") || strstr(t, "同級生2") || strstr(t, "同级生２") || strstr(t, "同级生2")
			|| str_contains_icase(t, "DOUKYUSEI2") || str_contains_icase(t, "DOUKYUUSEI2"))
		return "doukyuusei2";
	if (strstr(t, "同級生") || strstr(t, "同级生")
			|| str_contains_icase(t, "DOUKYUSEI") || str_contains_icase(t, "DOUKYUUSEI"))
		return "doukyuusei";
	if (strstr(t, "下級生2") || strstr(t, "下級生２") || strstr(t, "下级生2") || strstr(t, "下级生２")
			|| str_contains_icase(t, "KAKYUUSEI2") || str_contains_icase(t, "KAKYUSEI2"))
		return "kakyuusei2";
	if (strstr(t, "下級生") || strstr(t, "下级生")
			|| str_contains_icase(t, "KAKYUUSEI") || str_contains_icase(t, "KAKYUSEI"))
		return "kakyuusei";
	if (strstr(t, "花と蛇") || strstr(t, "花与蛇") || str_contains_icase(t, "HANATOHEBI")
			|| str_contains_icase(t, "HANAHEBI"))
		return "hanatohebi";
	if (str_contains_icase(t, "BE-YOND") || str_contains_icase(t, "BEYOND") || strstr(t, "ヨンド"))
		return "beyond";
	if (strstr(t, "野々村") || strstr(t, "野野村") || str_contains_icase(t, "NONOMURA"))
		return "nonomura";
	if (str_contains_icase(t, "WORDS WORTH") || str_contains_icase(t, "WORDSWORTH")
			|| str_contains_icase(t, "WORDS・WORTH") || str_contains_icase(t, "WORDS·WORTH")
			|| strstr(t, "ワーズ・ワース") || strstr(t, "ワーズワース"))
		return "words_worth";
	if (strstr(t, "恋姫") || strstr(t, "恋姬") || str_contains_icase(t, "KOIHIME"))
		return "koihime";
	if (strstr(t, "リフレイン") || strstr(t, "蓝色乐章") || strstr(t, "藍色樂章")
			|| str_contains_icase(t, "REFRAIN"))
		return "refrain_blue";
	if (strstr(t, "流奇譚") || strstr(t, "流奇谭") || str_contains_icase(t, "RYUUKITAN"))
		return "raimuiro_ryuukitan_x";
	if (strstr(t, "らいむいろ") || strstr(t, "莱姆色") || strstr(t, "萊姆色")
			|| strstr(t, "礼武战奇谭") || strstr(t, "禮武戰奇譚")
			|| str_contains_icase(t, "RAIMUIRO"))
		return "raimuiro_senkitan";
	if (strstr(t, "ドラゴンナイト") || strstr(t, "龙骑士4") || strstr(t, "龙骑士４")
			|| strstr(t, "龍騎士4") || strstr(t, "龍騎士４")
			|| str_contains_icase(t, "DRAGON KNIGHT") || str_contains_icase(t, "DRAGONKNIGHT"))
		return "dragon_knight4";
	if (strstr(t, "百鬼") || str_contains_icase(t, "HYAKKI"))
		return "hyakki";
	if (strstr(t, "雪之丞2") || strstr(t, "雪之丞２")
			|| str_contains_icase(t, "YUKINOJOU2") || str_contains_icase(t, "YUKINO2"))
		return "yukinojou2";
	if (strstr(t, "雪之丞") || str_contains_icase(t, "YUKINO"))
		return "yukinojou";
	if (strstr(t, "脱衣雀3") || strstr(t, "脱衣雀３") || strstr(t, "脫衣雀3") || strstr(t, "脫衣雀３")
			|| strstr(t, "脱衣麻将3") || strstr(t, "脱衣麻将３") || strstr(t, "脱衣麻将 3")
			|| strstr(t, "脱衣麻雀3") || strstr(t, "脱衣麻雀３")
			|| str_contains_icase(t, "DATSUIJAN3") || str_contains_icase(t, "DATSUIJAN 3")
			|| str_contains_icase(t, "DATSUI-JAN-3") || str_contains_icase(t, "DATSUI JAN 3")
			|| str_contains_icase(t, "DATUIJAN3") || str_contains_icase(t, "DATUIJAN 3"))
		return "datsuijan3";
	if (strstr(t, "脱衣雀2") || strstr(t, "脱衣雀２") || strstr(t, "脫衣雀2") || strstr(t, "脫衣雀２")
			|| strstr(t, "脱衣麻将2") || strstr(t, "脱衣麻将２") || strstr(t, "脱衣麻雀2")
			|| str_contains_icase(t, "DATSUIJAN2") || str_contains_icase(t, "DATSUIJAN 2")
			|| str_contains_icase(t, "DATUIJAN2"))
		return "datsuijan2";
	if (strstr(t, "オールスターズ") || strstr(t, "脱衣雀") || strstr(t, "脫衣雀")
			|| strstr(t, "脱衣麻将") || strstr(t, "脱衣麻雀")
			|| str_contains_icase(t, "ALLSTARS") || str_contains_icase(t, "DATSUIJAN"))
		return "allstars";
	if (str_contains_word_icase(t, "ELLE"))
		return "elle";
	return NULL;
}

static const char *match_game_from_keyword(const char *s)
{
	if (!s || !*s)
		return NULL;
	if (str_contains_icase(s, "ai5eng")) return "yuno-eng";
	if (str_contains_icase(s, "yuno") || str_contains_icase(s, "yu-no")) return "yuno";
	if (str_contains_icase(s, "doushuusei")) return "doushuusei";
	if (str_contains_icase(s, "doukyuusei2-dl") || str_contains_icase(s, "doukyuusei2_dl")
			|| str_contains_icase(s, "doukyusei2-dl") || str_contains_icase(s, "doukyusei2_dl"))
		return "doukyuusei2-dl";
	if (str_contains_icase(s, "doukyuusei2") || str_contains_icase(s, "doukyusei2")
			|| str_contains_icase(s, "dou2")) return "doukyuusei2";
	if (str_contains_icase(s, "doukyuusei") || str_contains_icase(s, "doukyusei")) return "doukyuusei";
	if (str_contains_icase(s, "kakyuusei2") || str_contains_icase(s, "kakyusei2")) return "kakyuusei2";
	if (str_contains_icase(s, "kakyuusei") || str_contains_icase(s, "kakyusei")) return "kakyuusei";
	if (str_contains_icase(s, "hanatohebi") || str_contains_icase(s, "hanahebi")) return "hanatohebi";
	if (str_contains_icase(s, "shuusaku") || str_contains_icase(s, "syuusaku")) return "shuusaku";
	if (str_contains_icase(s, "kisaku-anim") || str_contains_icase(s, "kisaku_anim")) return "kisaku-anim";
	if (str_contains_icase(s, "kisaku")) return "kisaku";
	if (str_contains_icase(s, "hagesaku")) return "hagesaku";
	if (str_contains_icase(s, "tousaku")) return "tousaku";
	if (str_contains_icase(s, "isaku")) return "isaku";
	if (str_contains_icase(s, "aishimai")) return "aishimai";
	if (str_contains_icase(s, "kawarazaki")) return "kawarazakike";
	if (str_contains_icase(s, "nonomura")) return "nonomura";
	if (str_contains_icase(s, "wordsworth") || str_contains_icase(s, "words_worth")) return "words_worth";
	if (str_contains_icase(s, "koihime")) return "koihime";
	if (str_contains_icase(s, "beyond") || str_contains_icase(s, "be-yond")) return "beyond";
	if (str_contains_icase(s, "refrain")) return "refrain_blue";
	if (str_contains_icase(s, "ryuukitan")) return "raimuiro_ryuukitan_x";
	if (str_contains_icase(s, "raimuiro")) return "raimuiro_senkitan";
	if (str_contains_icase(s, "dragon_knight") || str_contains_icase(s, "dragonknight")
			|| str_contains_icase(s, "dk4")) return "dragon_knight4";
	if (str_contains_icase(s, "hyakki")) return "hyakki";
	if (str_contains_icase(s, "yukinojou2") || str_contains_icase(s, "yukino2")) return "yukinojou2";
	if (str_contains_icase(s, "yukino")) return "yukinojou";
	if (str_contains_icase(s, "shangrlia2")) return "shangrlia2";
	if (str_contains_icase(s, "shangrlia")) return "shangrlia";
	if (str_contains_icase(s, "datsuijan3") || str_contains_icase(s, "datsui-jan-3")
			|| str_contains_icase(s, "datuijan3") || strstr(s, "脱衣雀3") || strstr(s, "脱衣雀３")
			|| strstr(s, "脱衣麻将3") || strstr(s, "脱衣麻将３") || strstr(s, "脱衣麻雀3"))
		return "datsuijan3";
	if (str_contains_icase(s, "datsuijan2") || str_contains_icase(s, "allstars2")
			|| str_contains_icase(s, "datuijan2") || strstr(s, "脱衣雀2") || strstr(s, "脱衣麻将2"))
		return "datsuijan2";
	if (str_contains_icase(s, "allstars") || str_contains_icase(s, "datsuijan")) return "allstars";
	if (stem_equals_icase(s, "elle")) return "elle";
	return NULL;
}

static const char *match_game_from_encoded_line(const char *raw)
{
	if (!raw || !*raw)
		return NULL;
	const char *hit = match_game_from_title_str(raw);
	if (hit)
		return hit;
	string t932 = ai5_cstring_to_utf8_enc(raw, strlen(raw), AI5_ENC_CP932);
	if (t932) {
		hit = match_game_from_title_str(t932);
		string_free(t932);
		if (hit)
			return hit;
	}
	string t936 = ai5_cstring_to_utf8_enc(raw, strlen(raw), AI5_ENC_CP936);
	if (t936) {
		hit = match_game_from_title_str(t936);
		string_free(t936);
		if (hit)
			return hit;
	}
	return NULL;
}

static const char *match_game_from_id_ini(void)
{
	char *p = path_get_icase("ID.ini");
	if (!p)
		return NULL;
	FILE *fp = fopen(p, "rb");
	free(p);
	if (!fp)
		return NULL;
	char buf[1024];
	size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
	fclose(fp);
	buf[n] = '\0';

	const char *hit = NULL;
	char *line = buf;
	while (line && *line) {
		char *nl = strpbrk(line, "\r\n");
		if (nl)
			*nl++ = '\0';
		while (*line && isspace((unsigned char)*line))
			line++;
		char *eq = strchr(line, '=');
		if (eq) {
			*eq = '\0';
			char *val = eq + 1;
			while (*val && isspace((unsigned char)*val))
				val++;
			if (!strcasecmp(line, "NAME") || !strcasecmp(line, "TITLE")) {
				hit = match_game_from_encoded_line(val);
				if (hit)
					break;
			}
		}
		line = nl;
	}
	return hit;
}

static size_t append_utf8_cp(char *dst, size_t pos, size_t cap, uint16_t cp)
{
	if (cp < 0x80) {
		if (pos + 1 < cap)
			dst[pos++] = (char)cp;
	} else if (cp < 0x800) {
		if (pos + 2 < cap) {
			dst[pos++] = (char)(0xC0 | (cp >> 6));
			dst[pos++] = (char)(0x80 | (cp & 0x3F));
		}
	} else {
		if (pos + 3 < cap) {
			dst[pos++] = (char)(0xE0 | (cp >> 12));
			dst[pos++] = (char)(0x80 | ((cp >> 6) & 0x3F));
			dst[pos++] = (char)(0x80 | (cp & 0x3F));
		}
	}
	return pos;
}

/* Scan AI5WIN.exe .rsrc UTF-16LE window near "Software\\elf" for embedded title strings. */
static const char *match_game_from_exe_title(const char *exe_path)
{
	if (!exe_path || !*exe_path)
		return NULL;
	FILE *fp = fopen(exe_path, "rb");
	if (!fp)
		return NULL;
	if (fseek(fp, 0, SEEK_END) != 0) {
		fclose(fp);
		return NULL;
	}
	long fsz = ftell(fp);
	if (fsz <= 0 || fsz > 8 * 1024 * 1024) {
		fclose(fp);
		return NULL;
	}
	rewind(fp);
	uint8_t *buf = malloc((size_t)fsz);
	if (!buf) {
		fclose(fp);
		return NULL;
	}
	size_t nr = fread(buf, 1, (size_t)fsz, fp);
	fclose(fp);

	static const char needle[] = "Software\\elf";
	const size_t nlen = sizeof(needle) - 1;
	const size_t nbytes = nlen * 2;
	const char *hit = NULL;

	for (size_t i = 0; i + nbytes <= nr; i++) {
		bool ok = true;
		for (size_t j = 0; j < nlen; j++) {
			uint8_t lo = buf[i + j * 2];
			uint8_t hi = buf[i + j * 2 + 1];
			if (hi != 0 || tolower(lo) != tolower((unsigned char)needle[j])) {
				ok = false;
				break;
			}
		}
		if (!ok)
			continue;

		size_t start = (i > 256) ? (i - 256) : 0;
		if (((i - start) & 1) != 0)
			start++;
		size_t end = (i + 256 < nr) ? (i + 256) : nr;

		char utf8[512];
		size_t ulen = 0;
		for (size_t p = start; p + 1 < end; p += 2) {
			uint16_t ch = (uint16_t)buf[p] | ((uint16_t)buf[p + 1] << 8);
			bool printable = (ch >= 0x20 && ch != 0x7f)
				&& (ch < 0x80 || (ch >= 0x3000 && ch <= 0x9FFF) || (ch >= 0xFF00 && ch <= 0xFFEF));
			if (printable) {
				ulen = append_utf8_cp(utf8, ulen, sizeof(utf8), ch);
			} else if (ulen > 0) {
				utf8[ulen] = '\0';
				hit = match_game_from_title_str(utf8);
				if (hit)
					break;
				ulen = 0;
			}
		}
		if (!hit && ulen > 0) {
			utf8[ulen] = '\0';
			hit = match_game_from_title_str(utf8);
		}
		if (hit)
			break;
	}
	free(buf);
	return hit;
}

static bool filename_is_ignored_for_detect(const char *fname)
{
	if (!fname || !*fname || fname[0] == '.')
		return true;
	if (!strcasecmp(fname, "AI5SDL2.INI") || !strcasecmp(fname, "desktop.ini")
			|| !strcasecmp(fname, "id.ini") || !strcasecmp(fname, "autorun.ini"))
		return true;
	if (str_contains_icase(fname, "uninst") || str_contains_icase(fname, "install")
			|| str_contains_icase(fname, "setup"))
		return true;
	return false;
}

static bool set_game_from_config(const char *ini_name, const char *game_dir_hint)
{
	const char *name = NULL;

	/* 1. Try [CONFIG] TITLE decoded as CP932, CP936, and UTF-8 */
	if (config.title)
		name = match_game_from_title_str(config.title);
	if (!name && config_title_raw) {
		string t932 = ai5_cstring_to_utf8_enc(config_title_raw, strlen(config_title_raw), AI5_ENC_CP932);
		name = match_game_from_title_str(t932);
		string_free(t932);
	}
	if (!name && config_title_raw) {
		string t936 = ai5_cstring_to_utf8_enc(config_title_raw, strlen(config_title_raw), AI5_ENC_CP936);
		name = match_game_from_title_str(t936);
		if (name && ai5_encoding_get() == AI5_ENC_AUTO) {
			/* Localized Chinese title matched in CP936 */
			if (config.title) string_free(config.title);
			config.title = t936;
			t936 = NULL;
		}
		if (t936) string_free(t936);
	}

	/* 2. Check well-known file signatures inside game directory */
	if (!name) {
		if (ini_name && !strcasecmp(path_basename(ini_name), "AI5ENG.INI"))
			name = "yuno-eng";
		else if (dir_has_icase("AI5ENG.EXE") || dir_has_icase("AI5ENG.INI"))
			name = "yuno-eng";
		else if (dir_has_icase("EVENT.ARC") && dir_has_icase("EVERY.ARC"))
			name = "kakyuusei";
		else if (dir_has_icase("VOICEMEN.ARC") || dir_has_icase("VOICEGIRLS.ARC")
				|| (dir_has_icase("VOICE1.ARC") && dir_has_icase("VOICE2.ARC") && dir_has_icase("VOICE3.ARC")))
			name = "refrain_blue";
		else if (dir_has_icase("savedatsui3") || dir_has_icase("aa_mj_voice.arc")
				|| (dir_has_icase("ha_voice.arc") && dir_has_icase("gcc.arc")))
			name = "datsuijan3";
		else if (ini_name) {
			char base_buf[PATH_MAX];
			snprintf(base_buf, sizeof(base_buf), "%s", path_basename(ini_name));
			name = match_game_from_keyword(base_buf);
		}
	}

	/* 2b. Check ID.ini [CDINFO] NAME= and AI5WIN.exe embedded UTF-16LE title strings */
	if (!name)
		name = match_game_from_id_ini();
	if (!name && config.exe_path)
		name = match_game_from_exe_title(config.exe_path);

	/* 3. Scan directory filenames prioritizing .ini > .exe > .arc/.dat > other */
	if (!name) {
		DIR *d = opendir(".");
		if (d) {
			const char *best_hit = NULL;
			int best_prio = 99;
			struct dirent *ent;
			while ((ent = readdir(d)) != NULL) {
				if (filename_is_ignored_for_detect(ent->d_name))
					continue;
				const char *ext = file_extension(ent->d_name);
				int prio = 4;
				if (ext && !strcasecmp(ext, "ini"))
					prio = 1;
				else if (ext && !strcasecmp(ext, "exe"))
					prio = 2;
				else if (ext && (!strcasecmp(ext, "arc") || !strcasecmp(ext, "dat")))
					prio = 3;
				else if (ext && !strcasecmp(ext, "dll"))
					continue;
				if (prio >= best_prio)
					continue;
				const char *hit = match_game_from_keyword(ent->d_name);
				if (hit) {
					best_hit = hit;
					best_prio = prio;
					if (best_prio == 1)
						break;
				}
			}
			closedir(d);
			name = best_hit;
		}
	}
	if (!name && game_dir_hint) {
		char base_buf[PATH_MAX];
		snprintf(base_buf, sizeof(base_buf), "%s", path_basename(game_dir_hint));
		name = match_game_from_title_str(base_buf);
		if (!name)
			name = match_game_from_keyword(base_buf);
	}

	/* 4. Structural fallback inspecting both loose files and archive contents */
	if (!name && is_doukyuusei_2008_dir()) {
		name = "doukyuusei-2008";
	}
	if (!name) {
		select_generic_profile_from_media("auto-fallback", false, true);
		return true;
	}
	NOTICE("Auto-detected AI5WIN game: \"%s\"", name);
	return set_game(name);
}

static bool ini_looks_like_ai5_config(const char *path)
{
	FILE *fp = fopen(path, "rb");
	if (!fp)
		return false;
	char buf[2048];
	size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
	fclose(fp);
	buf[n] = '\0';
	return str_contains_icase(buf, "[FILE]")
		|| str_contains_icase(buf, "[FILES]")
		|| str_contains_icase(buf, "[GAME]")
		|| str_contains_icase(buf, "[CONFIG]")
		|| str_contains_icase(buf, "[ARC]")
		|| str_contains_icase(buf, "[Common]")
		|| str_contains_icase(buf, "[SYSTEM]")
		|| str_contains_icase(buf, "[SYSTEMSTATE]")
		|| str_contains_icase(buf, "[ENV]")
		|| str_contains_icase(buf, "[MES]")
		|| str_contains_icase(buf, "[GRAPHICS]");
}

static char *find_any_game_ini(void)
{
	bool allow_cn = (ai5_encoding_get() != AI5_ENC_CP932);
	if (allow_cn) {
		/* Localized CN INIs — only pick when their referenced CN archive exists */
		if (dir_has_icase("CHS.ARC") || dir_has_icase("HATA.ARC")) {
			char *ini = path_get_icase("AI5HAN.INI");
			if (ini) return ini;
		}
		if (dir_has_icase("MSG2CHS.ARC")) {
			char *ini = path_get_icase("syuusak2.ini");
			if (ini) return ini;
		}
		if (dir_has_icase("CHS.ARC")) {
			char *ini = path_get_icase("Hanclub.ini");
			if (ini) return ini;
		}
		{
			char *ini = path_get_icase("AI5CHN.INI");
			if (ini) return ini;
		}
		if (dir_has_icase("MES.CHS") || dir_has_icase("BG.CHS")) {
			char *ini = path_get_icase("Ai5win.CINI");
			if (ini) return ini;
		}
	}

	static const char *const preferred[] = {
		"AI5WIN_CHS.INI",
		"AI5WIN_CN.INI",
		"AI5CHS.INI",
		"AI5CN.INI",
		"AI5ENG.INI",
		"AI5WIN.INI",
		"ELFIMAGE/AI5WIN.INI",
		"syuusaku.ini",
		"shuusaku.ini",
		"aiwin.ini",
		"kisakudvd.ini",
		"HAGESAKU.INI",
		"AI.INI",
		"Fanclub.ini",
	};
	for (unsigned i = 0; i < ARRAY_SIZE(preferred); i++) {
		char *ini = path_get_icase(preferred[i]);
		if (ini)
			return ini;
	}

	/* Fallback: look for any AI5WIN/AIWIN *.ini or *.cini in game directory */
	DIR *d = opendir(".");
	if (!d)
		return NULL;
	struct dirent *ent;
	char *found = NULL;
	while ((ent = readdir(d)) != NULL) {
		const char *ext = file_extension(ent->d_name);
		if (!ext || (strcasecmp(ext, "ini") != 0 && strcasecmp(ext, "cini") != 0))
			continue;
		if (!strcasecmp(ent->d_name, "AI5SDL2.INI")
				|| !strcasecmp(ent->d_name, "desktop.ini")
				|| !strcasecmp(ent->d_name, "id.ini")
				|| str_contains_icase(ent->d_name, "uninst")
				|| str_contains_icase(ent->d_name, "setup")
				|| str_contains_icase(ent->d_name, "install")
				|| str_contains_icase(ent->d_name, "mahjong")
				|| !strcasecmp(ent->d_name, "autorun.ini"))
			continue;
		if (!ini_looks_like_ai5_config(ent->d_name))
			continue;
		found = strdup(ent->d_name);
		break;
	}
	closedir(d);
	return found;
}

static void synthesize_default_archives(void)
{
	bool allow_cn = (ai5_encoding_get() != AI5_ENC_CP932);
	struct { struct config_arcfile *dst; bool skip; const char *names[10]; } probes[] = {
		{ &config.file.mes,
		  ini_mes_arc_set && !config.file.mes.arc,
		  { allow_cn ? "MES_CHS.ARC" : NULL,
		    allow_cn ? "MES_CN.ARC" : NULL,
		    allow_cn ? "MESCHN.ARC" : NULL,
		    allow_cn ? "MES.CHS" : NULL,
		    allow_cn ? "SCRIPH.ARC" : NULL,
		    "MES.ARC", "MES.DAT", "SCRIPT.ARC", NULL, NULL } },
		{ &config.file.bg,
		  ini_bg_arc_set && !config.file.bg.arc,
		  { allow_cn ? "BGCHN.ARC" : NULL,
		    allow_cn ? "BG.CHS" : NULL,
		    "BG.ARC", "PIC.DAT", "BITMAP.ARC", "GCC.ARC", "MMO.ARC", "GRP.ARC", "CG.ARC", "BG.DAT" } },
		{ &config.file.bgm,
		  ini_bgm_arc_set && !config.file.bgm.arc,
		  { "BGM.ARC", "BGM.AWD", "BGM.AWF", "MUSIC.ARC", "SOUND.ARC", NULL, NULL, NULL, NULL, NULL } },
		{ &config.file.voice,
		  ini_voice_arc_set && !config.file.voice.arc,
		  { "VOICEMEN.ARC", "VOICE3.ARC", "VOICE.ARC", "VOICE_A.ARC", "VOICE.AWD", "VOICE.AWF", "EVENT.ARC", NULL, NULL, NULL } },
		{ &config.file.voice2,
		  ini_voice_arc_set && !config.file.voice.arc,
		  { "VOICEGIRLS.ARC", "VOICE1.ARC", "EVERY.ARC",
		    ai5_target_game == GAME_KISAKU ? "VOICE2.AWF" : NULL, NULL, NULL, NULL, NULL, NULL, NULL } },
		{ &config.file.voice3,
		  ini_voice_arc_set && !config.file.voice.arc,
		  { "VOICEOTHER.ARC", "VOICE2.ARC", NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL } },
		{ &config.file.voicesub,
		  ini_voicesub_arc_set && !config.file.voicesub.arc,
		  { "VOICESUB.ARC", NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL } },
		{ &config.file.effect,
		  ini_effect_arc_set && !config.file.effect.arc,
		  { "SE.ARC", "SE.AWD", "SE.AWF", "EFFECT.ARC", "EFFECT.AWF", NULL, NULL, NULL, NULL, NULL } },
		{ &config.file.sysse,  false, { "SYSSE.AWD", "SYSSE.AWF", "SYSSE.ARC", NULL, NULL, NULL, NULL, NULL, NULL, NULL } },
		{ &config.file.movie,  false, { "MOVIE.DAT", "MOVIE.ARC", NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL } },
		{ &config.file.data,
		  ini_data_arc_set && !config.file.data.arc,
		  { allow_cn ? "DATA_CHS.ARC" : NULL,
		    allow_cn ? "DATA_CN.ARC" : NULL,
		    allow_cn ? "DATA.CHS" : NULL,
		    "DATA.ARC", "DATA.DAT", "SEQUENCE.ARC", "SEQ.DAT", NULL, NULL, NULL } },
		{ &config.file.priv,
		  ini_priv_arc_set && !config.file.priv.arc,
		  { "PRIV.ARC", NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL } },
	};
	for (unsigned i = 0; i < ARRAY_SIZE(probes); i++) {
		if (probes[i].skip)
			continue;
		if (probes[i].dst->arc && probes[i].dst->name && probes[i].dst->name[0])
			continue;
		if (probes[i].dst->name && probes[i].dst->name[0] && dir_has_icase(probes[i].dst->name)) {
			probes[i].dst->arc = true;
			continue;
		}
		for (unsigned j = 0; j < 10; j++) {
			if (!probes[i].names[j])
				continue;
			if (dir_has_icase(probes[i].names[j])) {
				probes[i].dst->arc = true;
				if (probes[i].dst->name)
					string_free(probes[i].dst->name);
				probes[i].dst->name = string_new(probes[i].names[j]);
				break;
			}
		}
	}
}

enum {
	LOPT_HELP = 256,
	LOPT_VERSION,
	LOPT_CONTROLLER_CURSOR_SPEED,
	LOPT_CONTROLLER_DEAD_ZONE,
	LOPT_CONTROLLER_DISABLE,
	LOPT_CONTROLLER_UI,
	LOPT_DEBUG,
	LOPT_FONT,
	LOPT_FONT_FACE,
	LOPT_GAME,
	LOPT_GAME_DIR,
	LOPT_SAVE_DIR,
	LOPT_ENCODING,
	LOPT_MAP_NO_WALLSLIDE,
	LOPT_NO_WARP_MOUSE,
	LOPT_SELFTEST,
	LOPT_HEADLESS,
	LOPT_SHOT,
	LOPT_MAX_FRAMES,
	LOPT_MSG_SKIP_DELAY,
	LOPT_TEXTHOOK_CLIPBOARD,
	LOPT_TEXTHOOK_STDOUT,
	LOPT_TRANSITION_SPEED,
};

static int saved_argc;
static char **saved_argv;
static char saved_cwd[PATH_MAX];
static char *cli_ini_name = NULL;
static char *cli_game_dir_arg = NULL;
static char *cli_game_id_arg = NULL;
static char *cli_shot_path = NULL;

static void ai5_free_cli_args(void)
{
	free(cli_ini_name);     cli_ini_name = NULL;
	free(cli_game_dir_arg); cli_game_dir_arg = NULL;
	free(cli_game_id_arg);  cli_game_id_arg = NULL;
	free(cli_shot_path);    cli_shot_path = NULL;
}

void restart(void)
{
#ifdef AI5_EMBEDDED
	NOTICE("Restart requested on embedded platform; reloading %s", config.start_mes ? config.start_mes : "START.MES");
	if (config.start_mes && game) {
		audio_stop(AUDIO_CH_BGM);
		for (unsigned i = 0; i < 3; i++)
			audio_se_stop(i);
		for (unsigned i = 0; i < 2; i++)
			audio_voice_stop(i);
		anim_reset();
		menu_reset();
		backlog_clear();
		map_reset();
		dungeon_reset();
		classics_reset();
		gfx_display_unhide();
		vm_request_restart();
		return;
	}
	sys_exit(0);
#else
	if (saved_cwd[0] && chdir(saved_cwd))
		ERROR("chdir(\"%s\"): %s", saved_cwd, strerror(errno));
	execv(saved_argv[0], saved_argv);
#endif
}

static void ai5_free_config_strings(void)
{
	if (config.title) string_free(config.title);
	if (config.start_def) string_free(config.start_def);
	if (config.start_mes) string_free(config.start_mes);
	if (config.file.bg.name) string_free(config.file.bg.name);
	if (config.file.mes.name) string_free(config.file.mes.name);
	if (config.file.bgm.name) string_free(config.file.bgm.name);
	if (config.file.voice.name) string_free(config.file.voice.name);
	if (config.file.voice2.name) string_free(config.file.voice2.name);
	if (config.file.voice3.name) string_free(config.file.voice3.name);
	if (config.file.voice4.name) string_free(config.file.voice4.name);
	if (config.file.voice5.name) string_free(config.file.voice5.name);
	if (config.file.voice6.name) string_free(config.file.voice6.name);
	if (config.file.voice7.name) string_free(config.file.voice7.name);
	if (config.file.voice8.name) string_free(config.file.voice8.name);
	if (config.file.voicesub.name) string_free(config.file.voicesub.name);
	if (config.file.effect.name) string_free(config.file.effect.name);
	if (config.file.data.name) string_free(config.file.data.name);
	if (config.file.priv.name) string_free(config.file.priv.name);
	if (config.file.movie.name) string_free(config.file.movie.name);
	if (config.file.sysse.name) string_free(config.file.sysse.name);
	if (config.file.cddrv) string_free(config.file.cddrv);
	free(config.ini_path);
	free(config.exe_path);
	free(config.save_dir);
	free(config.font_path);
}

static void ai5_reset_subsystems(void)
{
	vm_reset();
	anim_reset();
	menu_reset();
	backlog_clear();
	map_reset();
	dungeon_reset();
	classics_reset();
	input_reset();
	ai5_ai_capture_reset();
	texthook_reset();
	dbg_reset();
	asset_effect_is_bgm = true;
	text_antialias = false;
	text_shadow = TEXT_SHADOW_NONE;
	debug_on_error = false;
	debug_on_F12 = false;
}

static void ai5_reset_config(void)
{
	ai5_free_config_strings();
	free(config_title_raw);
	config_title_raw = NULL;
	ini_bg_arc_set = false;
	ini_mes_arc_set = false;
	ini_bgm_arc_set = false;
	ini_voice_arc_set = false;
	ini_voicesub_arc_set = false;
	ini_effect_arc_set = false;
	ini_data_arc_set = false;
	ini_priv_arc_set = false;
	ini_start_mes_set = false;
	ini_has_arc_section = false;
	media_probed = false;
	memset(&media_probe, 0, sizeof(media_probe));
	memset(&config, 0, sizeof(config));
	config.d2008.auto_mes_speed = 5;
	config.mes.mes_type = 1;
	config.data.data_type = 0;
	config.font_face = -1;
	config.transition_speed = 1.0;
	config.msg_skip_delay = DEFAULT_MSG_SKIP_DELAY;
	config.volume.music = -1;
	config.volume.se = -1;
	config.volume.effect = -1;
	config.volume.voice = -1;
	config.controller.enabled = true;
#ifdef AI5_EMBEDDED
	config.controller.ui = true;
#endif
	config.controller.dead_zone = 0.15f;
	config.controller.cursor_speed = 16;
	config.controller.left_stick = CONFIG_STICK_CURSOR;
	config.controller.right_stick = CONFIG_STICK_CURSOR;
}

#ifdef AI5_EMBEDDED
static void ai5_embedded_cleanup(void)
{
	SDL_StopTextInput();
	gfx_unregister_event_watch();
	gfx_unregister_ios_hooks();
	if (game && game->fini)
		game->fini();
	ai5_secdic_fini();
	audio_fini();
	asset_fini();
	gfx_text_fini();
	cursor_fini();
	input_reset();
	gfx_fini();
	ai5_reset_subsystems();
	ai5_reset_config();
	ai5_free_cli_args();
	if (saved_cwd[0]) {
		if (chdir(saved_cwd) != 0)
			WARNING("Failed to restore cwd \"%s\": %s", saved_cwd, strerror(errno));
	}
}
#endif

static void selftest_draw_text(SDL_Renderer *ren, TTF_Font *font, int x, int y,
		const char *text, SDL_Color color)
{
	if (!ren || !font || !text || !text[0])
		return;
	SDL_Surface *s = TTF_RenderUTF8_Solid(font, text, color);
	if (!s)
		return;
	SDL_Texture *t = SDL_CreateTextureFromSurface(ren, s);
	if (t) {
		SDL_Rect dst = { x, y, s->w, s->h };
		SDL_RenderCopy(ren, t, NULL, &dst);
		SDL_DestroyTexture(t);
	}
	SDL_FreeSurface(s);
}

static TTF_Font *selftest_open_font(const char *font_path, int font_face, int ptsize)
{
	if (font_path && font_path[0]) {
		if (!file_exists(font_path))
			return NULL;
		return TTF_OpenFontIndex(font_path, ptsize, font_face >= 0 ? font_face : 0);
	}
	TTF_Font *f = NULL;
#ifdef EMBED_TAHOMA
	SDL_RWops *rw = SDL_RWFromConstMem(font_tahoma, (int)font_tahoma_len);
	if (rw)
		f = TTF_OpenFontIndexRW(rw, 1, ptsize, 0);
#endif
	return f;
}

#ifdef ELFHUB_IOS
static atomic_bool g_selftest_ios_paused = false;
static SDL_mutex *g_selftest_render_mutex = NULL;

static void ai5_selftest_ios_bg_hook(int background)
{
	bool bg = (background != 0);
	atomic_store(&g_selftest_ios_paused, bg);
	if (bg && g_selftest_render_mutex) {
		SDL_LockMutex(g_selftest_render_mutex);
		SDL_UnlockMutex(g_selftest_render_mutex);
	}
}
#endif

static int ai5_run_selftest(bool headless, const char *shot_path, int max_frames,
		const char *font_path, int font_face)
{
	const int W = 640;
	const int H = 480;
	int frames = max_frames > 0 ? max_frames : 10;

	Uint32 sdl_flags = headless ? (SDL_INIT_EVENTS | SDL_INIT_TIMER)
	                            : (SDL_INIT_VIDEO | SDL_INIT_TIMER);
	if (SDL_Init(sdl_flags) < 0) {
		WARNING("selftest: SDL_Init failed: %s", SDL_GetError());
		return 1;
	}

	SDL_Surface *canvas = SDL_CreateRGBSurfaceWithFormat(0, W, H, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!canvas) {
		WARNING("selftest: SDL_CreateRGBSurfaceWithFormat failed: %s", SDL_GetError());
		SDL_Quit();
		return 1;
	}
	SDL_Renderer *sw_ren = SDL_CreateSoftwareRenderer(canvas);
	if (!sw_ren) {
		WARNING("selftest: SDL_CreateSoftwareRenderer failed: %s", SDL_GetError());
		SDL_FreeSurface(canvas);
		SDL_Quit();
		return 1;
	}

	gfx_view.w = (unsigned)W;
	gfx_view.h = (unsigned)H;

	SDL_Window *win = NULL;
	SDL_Renderer *win_ren = NULL;
	SDL_Texture *win_tex = NULL;

	if (!headless) {
#ifdef ELFHUB_IOS
		atomic_store(&g_selftest_ios_paused, false);
		g_selftest_render_mutex = SDL_CreateMutex();
		SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#ifdef SDL_HINT_IOS_HIDE_HOME_INDICATOR
		SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
#endif
		Uint32 win_flags = SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_ALLOW_HIGHDPI;
#elif defined(AI5_EMBEDDED)
		Uint32 win_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_FULLSCREEN_DESKTOP;
#else
		Uint32 win_flags = SDL_WINDOW_SHOWN;
#endif
		win = SDL_CreateWindow("ElfHub AI5WIN Self-Test",
				SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, W, H, win_flags);
#ifdef ELFHUB_IOS
		if (win) {
			elfhub_ios_set_background_hook(ai5_selftest_ios_bg_hook);
			elfhub_ios_begin_window(win);
		}
#endif
		if (win) {
			win_ren = SDL_CreateRenderer(win, -1, 0);
			if (!win_ren)
				win_ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
		}
		if (win_ren) {
#ifdef ELFHUB_IOS
			if (g_selftest_render_mutex)
				SDL_LockMutex(g_selftest_render_mutex);
			if (!atomic_load(&g_selftest_ios_paused)) {
#endif
				SDL_SetRenderDrawColor(win_ren, 0, 0, 0, SDL_ALPHA_OPAQUE);
				SDL_RenderSetLogicalSize(win_ren, W, H);
				win_tex = SDL_CreateTexture(win_ren, SDL_PIXELFORMAT_ARGB8888,
						SDL_TEXTUREACCESS_STREAMING, W, H);
#ifdef ELFHUB_IOS
			}
			if (g_selftest_render_mutex)
				SDL_UnlockMutex(g_selftest_render_mutex);
#endif
		}
		gfx.window = win;
		gfx.renderer = win_ren ? win_ren : sw_ren;
#ifdef ELFHUB_SWITCH
		if (win && win_ren)
			elfhub_switch_runtime_init("ai5win", "AI5WIN Self-Test", win, win_ren, W, H);
#endif
	} else {
		gfx.window = NULL;
		gfx.renderer = sw_ren;
	}

	bool ttf_ok = (TTF_Init() == 0);
	TTF_Font *title_font = ttf_ok ? selftest_open_font(font_path, font_face, 28) : NULL;
	TTF_Font *body_font = ttf_ok ? selftest_open_font(font_path, font_face, 16) : NULL;
	bool font_cjk_ok = (body_font && TTF_FontRendersCJK(body_font));
	bool explicit_font_failed = false;
	if (font_path && font_path[0]) {
		if (!title_font || !body_font || !font_cjk_ok) {
			WARNING("selftest: explicit --font \"%s\" failed to render CJK glyphs", font_path);
			explicit_font_failed = true;
		} else {
			NOTICE("selftest: CJK font verified: \"%s\"", font_path);
		}
	}

	static const SDL_Color bars[8] = {
		{ 235, 235, 235, 255 },
		{ 235, 210,  40, 255 },
		{  40, 215, 225, 255 },
		{  50, 200,  75, 255 },
		{ 215,  60, 215, 255 },
		{ 220,  55,  55, 255 },
		{  55,  95, 225, 255 },
		{  52,  58,  72, 255 },
	};

	bool quit = explicit_font_failed;
	for (int f = 0; f < frames && !quit; f++) {
		SDL_SetRenderDrawColor(sw_ren, 20, 24, 36, 255);
		SDL_RenderClear(sw_ren);

		SDL_Rect header = { 0, 0, W, 116 };
		SDL_SetRenderDrawColor(sw_ren, 31, 42, 64, 255);
		SDL_RenderFillRect(sw_ren, &header);

		SDL_Rect border = { 10, 10, W - 20, H - 20 };
		SDL_SetRenderDrawColor(sw_ren, 74, 144, 217, 255);
		SDL_RenderDrawRect(sw_ren, &border);

		const int bar_x = 40, bar_y = 140, bar_w = 560, bar_h = 152;
		for (int b = 0; b < 8; b++) {
			SDL_Rect r = { bar_x + b * (bar_w / 8), bar_y, bar_w / 8, bar_h };
			SDL_SetRenderDrawColor(sw_ren, bars[b].r, bars[b].g, bars[b].b, 255);
			SDL_RenderFillRect(sw_ren, &r);
		}

		SDL_Rect track = { 40, 318, 560, 22 };
		SDL_SetRenderDrawColor(sw_ren, 38, 46, 64, 255);
		SDL_RenderFillRect(sw_ren, &track);
		SDL_Rect fill = { 42, 320, (556 * (f + 1)) / frames, 18 };
		SDL_SetRenderDrawColor(sw_ren, 56, 193, 114, 255);
		SDL_RenderFillRect(sw_ren, &fill);

		SDL_Color white = { 245, 248, 255, 255 };
		SDL_Color cyan = { 130, 210, 255, 255 };
		SDL_Color silver = { 205, 214, 230, 255 };
		SDL_Color muted = { 145, 158, 182, 255 };

		selftest_draw_text(sw_ren, title_font, 40, 28, "ElfHub AI5WIN Self-Test", white);
		selftest_draw_text(sw_ren, body_font, 40, 76,
				title_font ? "Engine: AI5-SDL2 | Canvas: 640x480 | FreeType2: OK"
				           : "Engine: AI5-SDL2 | Canvas: 640x480 | Font: fallback",
				cyan);

		char line1[160];
		snprintf(line1, sizeof(line1), "Frame %d / %d  |  Renderer: %s",
				f + 1, frames, headless ? "headless-software" : "windowed");
		selftest_draw_text(sw_ren, body_font, 40, 362, line1, silver);

		char line2[160];
		snprintf(line2, sizeof(line2), "Build: %s", AI5_SDL2_VERSION);
		selftest_draw_text(sw_ren, body_font, 40, 398, line2, muted);
		if (font_cjk_ok) {
			SDL_Color mint = { 134, 239, 172, 255 };
			selftest_draw_text(sw_ren, body_font, 40, 430, "CJK: 日本語 / 简体中文 OK", mint);
		}

		SDL_RenderPresent(sw_ren);

		if (win_ren && win_tex) {
#ifdef ELFHUB_IOS
			if (g_selftest_render_mutex)
				SDL_LockMutex(g_selftest_render_mutex);
			if (!atomic_load(&g_selftest_ios_paused)) {
#endif
				SDL_UpdateTexture(win_tex, NULL, canvas->pixels, canvas->pitch);
				SDL_SetRenderDrawColor(win_ren, 0, 0, 0, 255);
				SDL_RenderClear(win_ren);
				SDL_RenderCopy(win_ren, win_tex, NULL, NULL);
#ifdef ELFHUB_SWITCH
				elfhub_switch_runtime_present_overlay(win_ren);
#endif
				SDL_RenderPresent(win_ren);
#ifdef ELFHUB_IOS
			}
			if (g_selftest_render_mutex)
				SDL_UnlockMutex(g_selftest_render_mutex);
#endif
		}

		SDL_Event ev;
		while (SDL_PollEvent(&ev)) {
			if (ev.type == SDL_QUIT || ev.type == SDL_APP_TERMINATING)
				quit = true;
#ifdef ELFHUB_SWITCH
			if (win_ren)
				elfhub_switch_runtime_handle_event(&ev);
#endif
		}
#ifdef ELFHUB_IOS
		elfhub_ios_set_runtime_state(0, 0, 1, 0);
		elfhub_ios_tick();
#endif
#ifdef ELFHUB_SWITCH
		if (win_ren) {
			int sw_paused = 0;
			if (elfhub_switch_runtime_tick(&sw_paused))
				quit = true;
		}
#endif
		if (atomic_load(&g_ai5_quit_requested))
			quit = true;
		if (!headless && !quit)
			SDL_Delay(16);
	}

	int rc = explicit_font_failed ? 1 : 0;
	if (rc == 0 && shot_path && shot_path[0]) {
		const char *slash = strrchr(shot_path, '/');
		if (slash && slash > shot_path) {
			size_t dlen = (size_t)(slash - shot_path);
			if (dlen < PATH_MAX) {
				char dir[PATH_MAX];
				memcpy(dir, shot_path, dlen);
				dir[dlen] = '\0';
				if (mkdir_p(dir) < 0)
					WARNING("selftest: mkdir_p(\"%s\"): %s", dir, strerror(errno));
			}
		}
		char tmp_path[PATH_MAX + 8];
		int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", shot_path);
		if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) {
			WARNING("selftest: shot path too long: %s", shot_path);
			rc = 1;
		} else {
			SDL_Surface *rgb24 = SDL_ConvertSurfaceFormat(canvas, SDL_PIXELFORMAT_RGB24, 0);
			SDL_Surface *save_s = rgb24 ? rgb24 : canvas;
			if (SDL_SaveBMP(save_s, tmp_path) != 0) {
				WARNING("selftest: SDL_SaveBMP failed: %s", SDL_GetError());
				remove(tmp_path);
				rc = 1;
			} else if (!file_replace(tmp_path, shot_path)) {
				WARNING("selftest: file_replace(\"%s\", \"%s\") failed: %s",
						tmp_path, shot_path, strerror(errno));
				remove(tmp_path);
				rc = 1;
			} else {
				NOTICE("selftest: saved diagnostic BMP to \"%s\"", shot_path);
			}
			if (rgb24)
				SDL_FreeSurface(rgb24);
		}
	}

	if (title_font)
		TTF_CloseFont(title_font);
	if (body_font)
		TTF_CloseFont(body_font);
	if (ttf_ok)
		TTF_Quit();

#ifdef ELFHUB_IOS
	if (win)
		elfhub_ios_set_background_hook(NULL);
#endif
#ifdef ELFHUB_SWITCH
	if (win && win_ren)
		elfhub_switch_runtime_fini();
#endif
#ifdef ELFHUB_IOS
	if (g_selftest_render_mutex)
		SDL_LockMutex(g_selftest_render_mutex);
#endif
	if (win_tex)
		SDL_DestroyTexture(win_tex);
	if (win_ren)
		SDL_DestroyRenderer(win_ren);
#ifdef ELFHUB_IOS
	if (g_selftest_render_mutex) {
		SDL_UnlockMutex(g_selftest_render_mutex);
		SDL_DestroyMutex(g_selftest_render_mutex);
		g_selftest_render_mutex = NULL;
	}
	if (win)
		elfhub_ios_end_window(win);
	atomic_store(&g_selftest_ios_paused, false);
#endif
	if (win)
		SDL_DestroyWindow(win);
	SDL_DestroyRenderer(sw_ren);
	SDL_FreeSurface(canvas);
	gfx.window = NULL;
	gfx.renderer = NULL;
	SDL_Quit();
	return rc;
}

int ai5_engine_main(int argc, char *argv[])
{
	ai5_android_reset_state();
	ai5_encoding_set(AI5_ENC_AUTO);
	ai5_encoding_reset_auto();
	ai5_secdic_fini();
	ai5_reset_config();
	ai5_reset_subsystems();
	ai5_free_cli_args();
	optind = 1;
#if defined(__APPLE__) || defined(__FreeBSD__)
	optreset = 1;
#endif

	saved_argc = argc;
	saved_argv = argv;
	if (!getcwd(saved_cwd, PATH_MAX)) {
		WARNING("Failed to get cwd");
		saved_cwd[0] = '\0';
	}

	ai5_target_game = -1;
	game = NULL;
	yuno_eng = false;
	bool have_game = false;
	bool debug = false;
	bool selftest = false;
	bool headless = false;
	int max_frames = 0;

#ifdef AI5_EMBEDDED
	if (setjmp(g_ai5_exit_jmp) != 0) {
		g_ai5_exit_jmp_active = false;
		ai5_embedded_cleanup();
		return g_ai5_exit_code;
	}
	g_ai5_exit_jmp_active = true;
#endif

	while (1) {
		static struct option long_options[] = {
			{ "game", required_argument, 0, LOPT_GAME },
			{ "game-id", required_argument, 0, LOPT_GAME },
			{ "game-dir", required_argument, 0, LOPT_GAME_DIR },
			{ "save-dir", required_argument, 0, LOPT_SAVE_DIR },
			{ "encoding", required_argument, 0, LOPT_ENCODING },
			{ "controller-cursor-speed", required_argument, 0, LOPT_CONTROLLER_CURSOR_SPEED },
			{ "controller-dead-zone", required_argument, 0, LOPT_CONTROLLER_DEAD_ZONE },
			{ "controller-disable", no_argument, 0, LOPT_CONTROLLER_DISABLE },
			{ "controller-ui", no_argument, 0, LOPT_CONTROLLER_UI },
			{ "debug", no_argument, 0, LOPT_DEBUG },
			{ "font", required_argument, 0, LOPT_FONT },
			{ "font-face", required_argument, 0, LOPT_FONT_FACE },
			{ "help", no_argument, 0, LOPT_HELP },
			{ "msg-skip-delay", required_argument, 0, LOPT_MSG_SKIP_DELAY },
			{ "no-warp-mouse", no_argument, 0, LOPT_NO_WARP_MOUSE },
			{ "selftest", no_argument, 0, LOPT_SELFTEST },
			{ "headless", no_argument, 0, LOPT_HEADLESS },
			{ "shot", required_argument, 0, LOPT_SHOT },
			{ "max-frames", required_argument, 0, LOPT_MAX_FRAMES },
			{ "texthook-clipboard", no_argument, 0, LOPT_TEXTHOOK_CLIPBOARD },
			{ "texthook-stdout", no_argument, 0, LOPT_TEXTHOOK_STDOUT },
			{ "transition-speed", required_argument, 0, LOPT_TRANSITION_SPEED },
			{ "version", no_argument, 0, LOPT_VERSION },
			// doukyuusei-specific
			{ "map-no-wallslide", no_argument, 0, LOPT_MAP_NO_WALLSLIDE },
			{0}
		};
		int option_index = 0;
		int c = getopt_long(argc, argv, "hd", long_options, &option_index);
		if (c == -1)
			break;

		switch (c) {
		case 'h':
		case LOPT_HELP:
			usage();
			g_ai5_exit_jmp_active = false;
			ai5_free_cli_args();
			return 0;
		case LOPT_VERSION:
			NOTICE("AI5-SDL2 version %s", AI5_SDL2_VERSION);
			sys_exit(0);
			break;
		case LOPT_GAME:
			free(cli_game_id_arg);
			cli_game_id_arg = strdup(optarg);
			break;
		case LOPT_GAME_DIR:
			free(cli_game_dir_arg);
			cli_game_dir_arg = strdup(optarg);
			break;
		case LOPT_SAVE_DIR:
			free(config.save_dir);
			config.save_dir = strdup(optarg);
			break;
		case LOPT_ENCODING:
			ai5_encoding_set(ai5_encoding_parse(optarg));
			break;
		case LOPT_CONTROLLER_CURSOR_SPEED: {
			char *endptr;
			long i = strtol(optarg, &endptr, 10);
			if (*optarg == '\0' || *endptr != '\0' || i < 0 || i > 128)
				WARNING("Invalid value for --controller-cursor-speed: \"%s\"",
						optarg);
			else
				config.controller.cursor_speed = i;
			break;
		}
		case LOPT_CONTROLLER_DEAD_ZONE: {
			char *endptr;
			float f = strtof(optarg, &endptr);
			if (*optarg == '\0' || *endptr != '\0' || f < 0.0f || f > 1.0f)
				WARNING("Invalid value for --controller-dead-zone: \"%s\"",
						optarg);
			else
				config.controller.dead_zone = f;
			break;
		}
		case LOPT_CONTROLLER_DISABLE:
			config.controller.enabled = false;
			break;
		case LOPT_CONTROLLER_UI:
			config.controller.ui = true;
			break;
		case 'd':
		case LOPT_DEBUG:
			debug = true;
			debug_on_error = true;
			debug_on_F12 = true;
			break;
		case LOPT_FONT:
			free(config.font_path);
			config.font_path = strdup(optarg);
			break;
		case LOPT_FONT_FACE:
			config.font_face = atoi(optarg);
			break;
		case LOPT_MSG_SKIP_DELAY:
			config.msg_skip_delay = clamp(0, 5000, atoi(optarg));
			break;
		case LOPT_NO_WARP_MOUSE:
			config.no_warp_mouse = true;
			break;
		case LOPT_SELFTEST:
			selftest = true;
			break;
		case LOPT_HEADLESS:
			headless = true;
			break;
		case LOPT_SHOT:
			free(cli_shot_path);
			cli_shot_path = strdup(optarg);
			break;
		case LOPT_MAX_FRAMES:
			max_frames = atoi(optarg);
			break;
		case LOPT_TEXTHOOK_CLIPBOARD:
			config.texthook_clipboard = true;
			break;
		case LOPT_TEXTHOOK_STDOUT:
			config.texthook_stdout = true;
			break;
		case LOPT_TRANSITION_SPEED:
			config.transition_speed = clamp(0.0, 10.0, atof(optarg));
			break;
		case LOPT_MAP_NO_WALLSLIDE:
			config.map_no_wallslide = true;
			break;
		}
	}
	argc -= optind;
	argv += optind;

	if (selftest) {
		int rc = ai5_run_selftest(headless, cli_shot_path, max_frames,
				config.font_path, config.font_face);
		g_ai5_exit_jmp_active = false;
		ai5_reset_subsystems();
		ai5_reset_config();
		ai5_free_cli_args();
		return rc;
	}

	if (argc > 1)
		usage_error("Too many arguments");

	const char *target_path = (argc > 0) ? argv[0] : cli_game_dir_arg;
	if (target_path && target_path[0]) {
		ustat s;
		if (stat_utf8(target_path, &s))
			usage_error("Couldn't read \"%s\": %s", target_path, strerror(errno));
		if (S_ISDIR(s.st_mode)) {
			if (chdir(target_path))
				ERROR("chdir(\"%s\"): %s", target_path, strerror(errno));
		} else if (S_ISREG(s.st_mode)) {
			char *dir = path_dirname(target_path);
			char *base = path_basename(target_path);
			if (chdir(dir))
				ERROR("chdir(\"%s\"): %s", dir, strerror(errno));
			cli_ini_name = strdup(base);
		} else {
			usage_error("\"%s\" isn't a regular file or directory", target_path);
		}
	}

	// get ini filename if not specified
	bool auto_select_ini = !cli_ini_name;
	if (auto_select_ini)
		cli_ini_name = find_any_game_ini();

	// parse ini file (missing/incomplete INI is filled by synthesize_default_archives below)
	if (cli_ini_name) {
		free(config.ini_path);
		config.ini_path = strdup(cli_ini_name);
		if (ini_parse(cli_ini_name, cfg_handler, &config) < 0)
			WARNING("Failed to read INI file \"%s\"; continuing with defaults", cli_ini_name);
	} else {
		WARNING("No AI5WIN INI file found; synthesizing archive config from directory");
	}

	// parse ai5-sdl2 ini file
	char *our_ini_name = path_get_icase("AI5SDL2.INI");
	if (our_ini_name) {
		if (ini_parse(our_ini_name, cfg_handler, &config) < 0)
			WARNING("Failed to read INI file \"%s\"", our_ini_name);
		free(our_ini_name);
	}

	if (cli_ini_name) {
		string exe_name = file_replace_extension(cli_ini_name, "EXE");
		config.exe_path = path_get_icase(exe_name);
		string_free(exe_name);
	}
	if (!config.exe_path)
		config.exe_path = path_get_icase("AI5WIN_CHS.EXE");
	if (!config.exe_path)
		config.exe_path = path_get_icase("AI5WIN_CN.EXE");
	if (!config.exe_path)
		config.exe_path = path_get_icase("AI5WIN.EXE");

	/* Apply explicit --game-id / --game first (after chdir & INI load so structural hints work) */
	if (cli_game_id_arg && cli_game_id_arg[0])
		have_game = set_game(cli_game_id_arg);

	if (!have_game)
		have_game = set_game_from_config(cli_ini_name, target_path);

	/* Always fill any unconfigured archive slots from files present in the game directory */
	synthesize_default_archives();

	if (!config.title)
		config.title = string_new(game_description_for_id(ai5_target_game));

	ai5_free_cli_args();

	if (!config.start_mes)
		config.start_mes = string_new("START.MES");
#define DEFAULT_NAME(f, n) if (f.arc && !f.name) { f.name = string_new(n); }
	DEFAULT_NAME(config.file.bg, "BG.ARC");
	DEFAULT_NAME(config.file.mes, "MES.ARC");
	DEFAULT_NAME(config.file.bgm, "BGM.ARC");
	DEFAULT_NAME(config.file.voice, "VOICE.ARC");
	DEFAULT_NAME(config.file.effect, "BGM.ARC");
	DEFAULT_NAME(config.file.data, "DATA.ARC");
	DEFAULT_NAME(config.file.priv, "PRIV.ARC");
#undef DEFAULT_NAME

	// initialize subsystems
	srand((unsigned)time(NULL));
	asset_init(auto_select_ini && (!ini_mes_arc_set || config.file.mes.arc));
	if (ai5_encoding_get() != AI5_ENC_CP932) {
		char *secdic_path = path_get_icase("mes_chs.bin");
		if (secdic_path) {
			ai5_secdic_load(secdic_path);
			free(secdic_path);
		}
	}
	if (!ini_start_mes_set && !asset_mes_exists(config.start_mes)) {
		static const char *const start_candidates[] = {
			"STARTUP.MES", "START.MES", "MAIN.MES", "TITLE.MES", "OPENING.MES", "OP.MES", "SYS.MES", "INIT.MES"
		};
		for (unsigned i = 0; i < ARRAY_SIZE(start_candidates); i++) {
			if (asset_mes_exists(start_candidates[i])) {
				NOTICE("Start MES \"%s\" not found; falling back to \"%s\"",
						config.start_mes, start_candidates[i]);
				string_free(config.start_mes);
				config.start_mes = string_new(start_candidates[i]);
				break;
			}
		}
	}
	game->mem_init();
	gfx_init(config.title);
	gfx_text_init(config.font_path, config.font_face);
	input_init();
	cursor_init(config.exe_path);
	gfx_set_icon();
	audio_init();
	vm_init();

	if (game->init)
		game->init();

	// Load & execute persistent definition script (e.g. datsuijan2 SYSTEMDEFINE.MES)
	if (config.start_def && config.start_def[0])
		vm_load_resident_mes(config.start_def, 0x580000);

	// execute start mes file
	vm_load_mes(config.start_mes);
	if (debug)
		dbg_repl();
	game->vm.exec();

#ifdef AI5_EMBEDDED
	g_ai5_exit_jmp_active = false;
	ai5_embedded_cleanup();
#else
	ai5_secdic_fini();
	ai5_free_cli_args();
#endif
	return 0;
}

#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
SDLMAIN_DECLSPEC int main(int argc, char *argv[])
{
	return ai5_engine_main(argc, argv);
}
#endif
