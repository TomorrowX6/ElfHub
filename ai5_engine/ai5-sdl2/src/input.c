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

#include <SDL.h>

#include "nulib.h"

#include "ai5.h"
#include "ai5_platform.h"
#include "ai5_android.h"
#include "ai5_bridge.h"
#if defined(ELFHUB_IOS) || defined(ELFHUB_SWITCH)
#include "elfhub_platform.h"
#endif
#include "cursor.h"
#include "debug.h"
#include "game.h"
#include "input.h"
#include "gfx_private.h"
#include "vm.h"

static const enum input_event_type default_controller_mappings[SDL_CONTROLLER_BUTTON_MAX] = {
	[SDL_CONTROLLER_BUTTON_A] = INPUT_ACTIVATE,
	[SDL_CONTROLLER_BUTTON_B] = INPUT_CANCEL,
	[SDL_CONTROLLER_BUTTON_X] = INPUT_CTRL,
	[SDL_CONTROLLER_BUTTON_Y] = INPUT_SPACE,
	[SDL_CONTROLLER_BUTTON_BACK] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_GUIDE] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_START] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_LEFTSTICK] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_RIGHTSTICK] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_LEFTSHOULDER] = INPUT_PAGE_UP,
	[SDL_CONTROLLER_BUTTON_RIGHTSHOULDER] = INPUT_PAGE_DOWN,
	[SDL_CONTROLLER_BUTTON_DPAD_UP] = INPUT_UP,
	[SDL_CONTROLLER_BUTTON_DPAD_DOWN] = INPUT_DOWN,
	[SDL_CONTROLLER_BUTTON_DPAD_LEFT] = INPUT_LEFT,
	[SDL_CONTROLLER_BUTTON_DPAD_RIGHT] = INPUT_RIGHT,
	[SDL_CONTROLLER_BUTTON_MISC1] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_PADDLE1] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_PADDLE2] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_PADDLE3] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_PADDLE4] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_TOUCHPAD] = INPUT_NONE,
};

static enum input_event_type controller_mappings[SDL_CONTROLLER_BUTTON_MAX] = {
	[SDL_CONTROLLER_BUTTON_A] = INPUT_ACTIVATE,
	[SDL_CONTROLLER_BUTTON_B] = INPUT_CANCEL,
	[SDL_CONTROLLER_BUTTON_X] = INPUT_CTRL,
	[SDL_CONTROLLER_BUTTON_Y] = INPUT_SPACE,
	[SDL_CONTROLLER_BUTTON_BACK] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_GUIDE] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_START] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_LEFTSTICK] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_RIGHTSTICK] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_LEFTSHOULDER] = INPUT_PAGE_UP,
	[SDL_CONTROLLER_BUTTON_RIGHTSHOULDER] = INPUT_PAGE_DOWN,
	[SDL_CONTROLLER_BUTTON_DPAD_UP] = INPUT_UP,
	[SDL_CONTROLLER_BUTTON_DPAD_DOWN] = INPUT_DOWN,
	[SDL_CONTROLLER_BUTTON_DPAD_LEFT] = INPUT_LEFT,
	[SDL_CONTROLLER_BUTTON_DPAD_RIGHT] = INPUT_RIGHT,
	[SDL_CONTROLLER_BUTTON_MISC1] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_PADDLE1] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_PADDLE2] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_PADDLE3] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_PADDLE4] = INPUT_NONE,
	[SDL_CONTROLLER_BUTTON_TOUCHPAD] = INPUT_NONE,
};
static bool controller_mapped_explicitly[SDL_CONTROLLER_BUTTON_MAX] = {0};
static enum input_event_type controller_ltrigger_mapping = INPUT_NONE;
static enum input_event_type controller_rtrigger_mapping = INPUT_NONE;
static bool controller_ltrigger_mapped_explicitly = false;
static bool controller_rtrigger_mapped_explicitly = false;

static uint32_t key_down_timestamp[INPUT_NR_INPUTS] = {0};
// set on press, cleared once input_down() reports it: a tap whose down and up
// arrive in one event batch must still be seen by a slow polling loop
static bool key_press_pending[INPUT_NR_INPUTS] = {0};
static uint32_t key_pulse_until[INPUT_NR_INPUTS] = {0};
static bool key_down[INPUT_NR_INPUTS] = {0};
// a touch moves the cursor and presses in one event; hold the press back for
// one poll so hover-driven menus see the new cursor position first
static bool touch_press_deferred = false;
static bool touch_two_finger = false;
static bool touch_hover_active = false;
static int wheel_delta = 0;
static uint64_t last_events_ms = 0;
static bool last_events_inited = false;
static unsigned tight_poll_count = 0;

uint32_t cursor_swap_event = 0;

#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
static vm_timer_t controller_poll_timer = 0;
static SDL_GameController *controller = NULL;
#endif
#ifdef ELFHUB_IOS
static int ios_last_skip_state = -1;
static uint64_t ios_last_tick_ms = 0;
static bool ios_tick_inited = false;
#endif
#ifdef ELFHUB_SWITCH
static bool sw_was_paused = false;
#endif

static inline uint64_t input_get_ticks64(void)
{
#if SDL_VERSION_ATLEAST(2, 0, 18)
	return SDL_GetTicks64();
#else
	return (uint64_t)SDL_GetTicks();
#endif
}

static void input_clear_state(void)
{
	memset(key_down, 0, sizeof(key_down));
	memset(key_down_timestamp, 0, sizeof(key_down_timestamp));
	memset(key_press_pending, 0, sizeof(key_press_pending));
	memset(key_pulse_until, 0, sizeof(key_pulse_until));
	touch_press_deferred = false;
	touch_two_finger = false;
	touch_hover_active = false;
	wheel_delta = 0;
}

static void input_pulse_key(enum input_event_type type, uint32_t duration_ms)
{
	if (type == INPUT_NONE || type < 0 || type >= INPUT_NR_INPUTS)
		return;
	uint32_t until = SDL_GetTicks() + duration_ms;
	if (!until)
		until = 1;
	key_pulse_until[type] = until;
}

static bool touch_uses_hover_click(void)
{
	return game && game->id == GAME_ISAKU && cursor_is_visible();
}

int input_wheel_consume(void)
{
	handle_events();
	int v = wheel_delta;
	wheel_delta = 0;
	return v;
}

int input_wheel_peek(void)
{
	handle_events();
	return wheel_delta;
}

void input_wheel_set(int val)
{
	wheel_delta = val;
}

void input_reset(void)
{
	input_clear_state();
#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
	if (controller) {
		if (SDL_WasInit(SDL_INIT_GAMECONTROLLER))
			SDL_GameControllerClose(controller);
		controller = NULL;
	}
	controller_poll_timer = 0;
#endif
	last_events_ms = 0;
	last_events_inited = false;
	tight_poll_count = 0;
	memcpy(controller_mappings, default_controller_mappings, sizeof(controller_mappings));
	memset(controller_mapped_explicitly, 0, sizeof(controller_mapped_explicitly));
	controller_ltrigger_mapping = INPUT_NONE;
	controller_rtrigger_mapping = INPUT_NONE;
	controller_ltrigger_mapped_explicitly = false;
	controller_rtrigger_mapped_explicitly = false;
#ifdef ELFHUB_IOS
	ios_last_skip_state = -1;
	ios_last_tick_ms = 0;
	ios_tick_inited = false;
#endif
#ifdef ELFHUB_SWITCH
	sw_was_paused = false;
#endif
}

#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
static SDL_GameController *find_controller(void)
{
	for (int i = 0; i < SDL_NumJoysticks(); i++) {
		if (SDL_IsGameController(i)) {
			NOTICE("Opening controller: \"%s\"",
					SDL_GameControllerNameForIndex(i));
			return SDL_GameControllerOpen(i);
		}
	}
	return NULL;
}
#endif

enum input_event_type parse_input_event_type(const char *str)
{
	if (!strcasecmp(str, "NONE"))
		return INPUT_NONE;
	if (!strcasecmp(str, "ACTIVATE") || !strcasecmp(str, "ENTER") || !strcasecmp(str, "LMOUSE"))
		return INPUT_ACTIVATE;
	if (!strcasecmp(str, "CANCEL") || !strcasecmp(str, "ESCAPE") || !strcasecmp(str, "RMOUSE"))
		return INPUT_CANCEL;
	if (!strcasecmp(str, "UP"))
		return INPUT_UP;
	if (!strcasecmp(str, "DOWN"))
		return INPUT_DOWN;
	if (!strcasecmp(str, "LEFT"))
		return INPUT_LEFT;
	if (!strcasecmp(str, "RIGHT"))
		return INPUT_RIGHT;
	if (!strcasecmp(str, "SHIFT"))
		return INPUT_SHIFT;
	if (!strcasecmp(str, "CTRL"))
		return INPUT_CTRL;
	if (!strcasecmp(str, "SPACE"))
		return INPUT_SPACE;
	if (!strcasecmp(str, "BACKSPACE"))
		return INPUT_BACKSPACE;
	if (!strcasecmp(str, "PAGEUP"))
		return INPUT_PAGE_UP;
	if (!strcasecmp(str, "PAGEDOWN"))
		return INPUT_PAGE_DOWN;
	if (!strcasecmp(str, "L"))
		return INPUT_L;
	if (!strcasecmp(str, "S"))
		return INPUT_S;
	if (!strcasecmp(str, "TAB"))
		return INPUT_TAB;
	return INPUT_NONE;
}

void map_controller_button(int btn, enum input_event_type e)
{
	if (btn == INPUT_LTRIGGER_BUTTON) {
		controller_ltrigger_mapping = e;
		controller_ltrigger_mapped_explicitly = true;
	} else if (btn == INPUT_RTRIGGER_BUTTON) {
		controller_rtrigger_mapping = e;
		controller_rtrigger_mapped_explicitly = true;
	} else {
#ifdef AI5_EMBEDDED
		if (btn < 0 || btn >= SDL_CONTROLLER_BUTTON_MAX) {
			WARNING("Invalid controller button: %d", btn);
			return;
		}
#else
		assert(btn >= 0 && btn < SDL_CONTROLLER_BUTTON_MAX);
#endif
		controller_mappings[btn] = e;
		controller_mapped_explicitly[btn] = true;
	}
}

static bool controller_button_mapped_explicitly(SDL_GameControllerButton btn)
{
	if (btn == INPUT_LTRIGGER_BUTTON)
		return controller_ltrigger_mapped_explicitly;
	if (btn == INPUT_RTRIGGER_BUTTON)
		return controller_rtrigger_mapped_explicitly;
#ifdef AI5_EMBEDDED
	if (btn < 0 || btn >= SDL_CONTROLLER_BUTTON_MAX)
		return false;
#else
	assert(btn >= 0 && btn < SDL_CONTROLLER_BUTTON_MAX);
#endif
	return controller_mapped_explicitly[btn];
}

void map_controller_button_implicitly(int btn, enum input_event_type e)
{
	if (controller_button_mapped_explicitly(btn))
		return;
	if (btn == INPUT_LTRIGGER_BUTTON) {
		controller_ltrigger_mapping = e;
	} else if (btn == INPUT_RTRIGGER_BUTTON) {
		controller_rtrigger_mapping = e;
	} else {
#ifdef AI5_EMBEDDED
		if (btn < 0 || btn >= SDL_CONTROLLER_BUTTON_MAX) {
			WARNING("Invalid controller button: %d", btn);
			return;
		}
#else
		assert(btn >= 0 && btn < SDL_CONTROLLER_BUTTON_MAX);
#endif
		controller_mappings[btn] = e;
	}
}

void input_init(void)
{
	cursor_swap_event = SDL_RegisterEvents(1);
	if (cursor_swap_event == (uint32_t)-1)
		WARNING("Failed to register custom event type");
#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
	if (config.controller.enabled && !controller
			&& (SDL_WasInit(SDL_INIT_GAMECONTROLLER) & SDL_INIT_GAMECONTROLLER))
		controller = find_controller();
#endif
}

static enum input_event_type input_event_from_keycode(SDL_Keycode k)
{
	switch (k) {
	case SDLK_KP_ENTER:
	case SDLK_RETURN:    return INPUT_ACTIVATE;
	case SDLK_ESCAPE:    return INPUT_CANCEL;
	case SDLK_UP:        return INPUT_UP;
	case SDLK_DOWN:      return INPUT_DOWN;
	case SDLK_LEFT:      return INPUT_LEFT;
	case SDLK_RIGHT:     return INPUT_RIGHT;
	case SDLK_LSHIFT:
	case SDLK_RSHIFT:    return INPUT_SHIFT;
	case SDLK_RCTRL:
	case SDLK_LCTRL:     return INPUT_CTRL;
	case SDLK_SPACE:     return INPUT_SPACE;
	case SDLK_BACKSPACE: return INPUT_BACKSPACE;
	case SDLK_PAGEUP:    return INPUT_PAGE_UP;
	case SDLK_PAGEDOWN:  return INPUT_PAGE_DOWN;
	case SDLK_l:         return INPUT_L;
	case SDLK_s:         return INPUT_S;
	case SDLK_TAB:       return INPUT_TAB;
	default:             return INPUT_NONE;
	}
}

#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
static enum input_event_type input_event_from_controller_button(SDL_GameControllerButton b)
{
	if (b < 0 || b >= SDL_CONTROLLER_BUTTON_MAX)
		return INPUT_NONE;
	return controller_mappings[b];
}
#endif

static void input_set_key_state(enum input_event_type type, bool down)
{
	key_down[type] = down;
	if (down) {
		uint32_t ts = SDL_GetTicks();
		key_down_timestamp[type] = ts ? ts : 1;
		key_press_pending[type] = true;
	}
}

void input_key_event(enum input_event_type type, bool down)
{
	if (type == INPUT_NONE)
		return;
#ifdef AI5_EMBEDDED
	if (type < 0 || type >= INPUT_NR_INPUTS)
		return;
#else
	assert(type >= 0 && type < INPUT_NR_INPUTS);
#endif
	input_set_key_state(type, down);
}

static void key_event(SDL_KeyboardEvent *ev, bool down)
{
	enum input_event_type type = input_event_from_keycode(ev->keysym.sym);
	// auto-repeat is not a new press; only the held state matters
	if (ev->repeat && type != INPUT_NONE) {
		key_down[type] = down;
		return;
	}
	input_key_event(type, down);
}

static enum input_event_type input_event_from_button(int button)
{
	if (button == SDL_BUTTON_LEFT)
		return INPUT_ACTIVATE;
	if (button == SDL_BUTTON_RIGHT)
		return INPUT_CANCEL;
	return INPUT_NONE;
}

static void mouse_event(SDL_MouseButtonEvent *ev, bool down)
{
	enum input_event_type type = input_event_from_button(ev->button);
	if (type == INPUT_NONE)
		return;
	input_set_key_state(type, down);
}

#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
static void controller_button_event(SDL_ControllerButtonEvent *ev)
{
	bool down = ev->type == SDL_CONTROLLERBUTTONDOWN;
	enum input_event_type type = input_event_from_controller_button(ev->button);
	if (type == INPUT_NONE)
		return;
	input_set_key_state(type, down);
}

static float controller_get_stick_axis(SDL_GameControllerAxis axis)
{
	int i = SDL_GameControllerGetAxis(controller, axis);
	float f = clamp(-1.0f, 1.0f, i / 32700.0f);
	if (f > -config.controller.dead_zone && f < config.controller.dead_zone)
		f = 0.0f;
	return f;
}

static bool controller_get_trigger_down(SDL_GameControllerAxis axis)
{
	int i = SDL_GameControllerGetAxis(controller, axis);
	return i > 32767 / 2;
}

static void controller_update_analog(void)
{
	if (!config.controller.enabled || !controller || !gfx.renderer || !gfx.window)
		return;
	if (!vm_timer_tick_async(&controller_poll_timer, 33))
		return;
	if (config.controller.left_stick != CONFIG_STICK_CURSOR
			&& config.controller.right_stick != CONFIG_STICK_CURSOR)
		return;

	// get stick position
	float stick_x = 0.0f;
	float stick_y = 0.0f;
	if (config.controller.left_stick == CONFIG_STICK_CURSOR) {
		stick_x = controller_get_stick_axis(SDL_CONTROLLER_AXIS_LEFTX);
		stick_y = controller_get_stick_axis(SDL_CONTROLLER_AXIS_LEFTY);
	}
	if (config.controller.right_stick == CONFIG_STICK_CURSOR) {
		float this_x = controller_get_stick_axis(SDL_CONTROLLER_AXIS_RIGHTX);
		float this_y = controller_get_stick_axis(SDL_CONTROLLER_AXIS_RIGHTY);
		stick_x = clamp(-1.0f, 1.0f, stick_x + this_x);
		stick_y = clamp(-1.0f, 1.0f, stick_y + this_y);
	}

	// get current cursor position
#ifdef AI5_EMBEDDED
	if (stick_x == 0.0f && stick_y == 0.0f)
		return;
	unsigned cur_ux = 0, cur_uy = 0;
	if (!ai5_touch_get_pos(&cur_ux, &cur_uy)) {
		cur_ux = gfx_view.w / 2;
		cur_uy = gfx_view.h / 2;
	}
	float max_x = gfx_view.w > 0 ? (float)(gfx_view.w - 1) : 0.0f;
	float max_y = gfx_view.h > 0 ? (float)(gfx_view.h - 1) : 0.0f;
	float move_fx = clamp(0.0f, max_x,
			(float)cur_ux + stick_x * config.controller.cursor_speed);
	float move_fy = clamp(0.0f, max_y,
			(float)cur_uy + stick_y * config.controller.cursor_speed);
	unsigned next_ux = (unsigned)(move_fx + 0.5f);
	unsigned next_uy = (unsigned)(move_fy + 0.5f);
	if (next_ux != cur_ux || next_uy != cur_uy) {
		ai5_touch_set_pos(next_ux, next_uy);
		cursor_mark_dirty();
	}
#else
	int mouse_ix, mouse_iy;
	float mouse_fx, mouse_fy;
	SDL_GetMouseState(&mouse_ix, &mouse_iy);
	SDL_RenderWindowToLogical(gfx.renderer, mouse_ix, mouse_iy, &mouse_fx, &mouse_fy);
	mouse_fx = clamp(0.0f, (float)(gfx_view.w-1), mouse_fx);
	mouse_fy = clamp(0.0f, (float)(gfx_view.h-1), mouse_fy);

	// get next cursor position
	float move_fx = clamp(0.0f, (float)(gfx_view.w-1),
			mouse_fx + stick_x * config.controller.cursor_speed);
	float move_fy = clamp(0.0f, (float)(gfx_view.h-1),
			mouse_fy + stick_y * config.controller.cursor_speed);
	int move_ix, move_iy;
	SDL_RenderLogicalToWindow(gfx.renderer, move_fx, move_fy, &move_ix, &move_iy);

	if (mouse_ix != move_ix || mouse_iy != move_iy) {
		cursor_record_pos((unsigned)move_fx, (unsigned)move_fy);
		SDL_WarpMouseInWindow(gfx.window, move_ix, move_iy);
	}
#endif
}
#else
static inline void controller_update_analog(void) {}
#endif

void handle_window_event(struct SDL_WindowEvent *e)
{
	if (e->windowID != gfx.window_id)
		return;
	switch (e->event) {
	case SDL_WINDOWEVENT_RESIZED:
	case SDL_WINDOWEVENT_SIZE_CHANGED:
		gfx_reset_logical_size();
		gfx_screen_dirty();
		break;
	case SDL_WINDOWEVENT_SHOWN:
	case SDL_WINDOWEVENT_EXPOSED:
	case SDL_WINDOWEVENT_MAXIMIZED:
	case SDL_WINDOWEVENT_RESTORED:
		gfx_screen_dirty();
		break;
	case SDL_WINDOWEVENT_FOCUS_LOST:
	case SDL_WINDOWEVENT_HIDDEN:
	case SDL_WINDOWEVENT_MINIMIZED:
		input_clear_state();
		break;
	case SDL_WINDOWEVENT_CLOSE:
		if (gfx_confirm_quit())
			sys_exit(0);
		break;
	}
}

#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
static bool active_controller(int which)
{
	return controller && which == SDL_JoystickInstanceID(
			SDL_GameControllerGetJoystick(controller));
}
#endif

static bool touch_map_logical(float nx, float ny, unsigned *lx_out, unsigned *ly_out)
{
	int rlw = 0, rlh = 0;
	if (gfx.renderer)
		SDL_RenderGetLogicalSize(gfx.renderer, &rlw, &rlh);
	if (rlw > 0 && rlh > 0) {
		/* SDL_RendererEventWatch already remaps tfinger.x/y to [0..1] of the logical viewport. */
		float fx = nx * (float)gfx_view.w;
		float fy = ny * (float)gfx_view.h;
		if (fx < 0.0f) fx = 0.0f;
		if (fy < 0.0f) fy = 0.0f;
		if (fx >= (float)gfx_view.w) fx = (float)(gfx_view.w - 1);
		if (fy >= (float)gfx_view.h) fy = (float)(gfx_view.h - 1);
		*lx_out = (unsigned)fx;
		*ly_out = (unsigned)fy;
		return true;
	}
	int win_w = (int)gfx_view.w, win_h = (int)gfx_view.h;
	if (gfx.window)
		SDL_GetWindowSize(gfx.window, &win_w, &win_h);
	int px = (int)(nx * (float)win_w);
	int py = (int)(ny * (float)win_h);
	float fx = (float)px, fy = (float)py;
	if (gfx.renderer)
		SDL_RenderWindowToLogical(gfx.renderer, px, py, &fx, &fy);
	if (fx < 0.0f || fx >= (float)gfx_view.w || fy < 0.0f || fy >= (float)gfx_view.h)
		return false;
	*lx_out = (unsigned)fx;
	*ly_out = (unsigned)fy;
	return true;
}

void handle_events(void)
{
	last_events_ms = input_get_ticks64();
	last_events_inited = true;

	gfx_process_pending_screenshot();
#ifdef ELFHUB_IOS
	{
		int skip_now = atomic_load(&g_ai5_skip_active) ? 1 : 0;
		if (skip_now != ios_last_skip_state) {
			ios_last_skip_state = skip_now;
			elfhub_ios_set_runtime_state(skip_now, 0, 1, 0);
		}
		uint64_t now_ms = input_get_ticks64();
		if (!ios_tick_inited || (now_ms - ios_last_tick_ms) >= 8u) {
			ios_last_tick_ms = now_ms;
			ios_tick_inited = true;
			elfhub_ios_tick();
		}
	}
#endif
	if (atomic_load(&g_ai5_quit_requested))
		sys_exit(0);

	bool notified_bg = false;
	bool bg_needs_resize = false;
	bool bg_needs_recreate = false;
	while (gfx_is_backgrounded()) {
		input_clear_state();
		if (!notified_bg && game && game->handle_event) {
			SDL_Event bg_notify = {0};
			bg_notify.type = SDL_APP_WILLENTERBACKGROUND;
			game->handle_event(&bg_notify);
			notified_bg = true;
		}
#ifdef ELFHUB_IOS
		{
			uint64_t now_ms = input_get_ticks64();
			if (!ios_tick_inited || (now_ms - ios_last_tick_ms) >= 8u) {
				ios_last_tick_ms = now_ms;
				ios_tick_inited = true;
				elfhub_ios_tick();
			}
		}
#endif
		if (atomic_load(&g_ai5_quit_requested))
			sys_exit(0);
		SDL_Event bg_ev;
		if (SDL_WaitEventTimeout(&bg_ev, 100)) {
			if (bg_ev.type == SDL_QUIT || bg_ev.type == SDL_APP_TERMINATING) {
				atomic_store(&g_ai5_quit_requested, true);
				sys_exit(0);
			}
			if (bg_ev.type == SDL_APP_DIDENTERFOREGROUND) {
				mixer_pause(false);
				gfx_reset_logical_size();
				gfx_recreate_texture();
				gfx_screen_dirty();
				bg_needs_resize = false;
				bg_needs_recreate = false;
				break;
			}
			if (bg_ev.type == SDL_APP_WILLENTERBACKGROUND
					|| bg_ev.type == SDL_APP_DIDENTERBACKGROUND) {
				mixer_pause(true);
				input_clear_state();
				if (game && game->handle_event)
					game->handle_event(&bg_ev);
			} else if (bg_ev.type == SDL_FINGERUP && bg_ev.tfinger.pressure < 0.0f) {
				if (game && game->handle_event)
					game->handle_event(&bg_ev);
#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
			} else if (bg_ev.type == SDL_CONTROLLERDEVICEADDED) {
				if (!controller)
					controller = SDL_GameControllerOpen(bg_ev.cdevice.which);
			} else if (bg_ev.type == SDL_CONTROLLERDEVICEREMOVED) {
				if (active_controller(bg_ev.cdevice.which)) {
					SDL_GameControllerClose(controller);
					controller = find_controller();
				}
#endif
			} else if (bg_ev.type == SDL_WINDOWEVENT) {
				if (bg_ev.window.windowID == gfx.window_id) {
					if (bg_ev.window.event == SDL_WINDOWEVENT_RESIZED
							|| bg_ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
						bg_needs_resize = true;
					} else if (bg_ev.window.event == SDL_WINDOWEVENT_CLOSE) {
						if (gfx_confirm_quit())
							sys_exit(0);
					}
				}
			} else if (bg_ev.type == SDL_RENDER_DEVICE_RESET
					|| bg_ev.type == SDL_RENDER_TARGETS_RESET) {
				bg_needs_recreate = true;
			}
		}
	}
	if (bg_needs_resize || bg_needs_recreate) {
		gfx_reset_logical_size();
		if (bg_needs_recreate)
			gfx_recreate_texture();
		gfx_screen_dirty();
	}
#ifdef ELFHUB_IOS
	if (!gfx_is_backgrounded())
		mixer_process_pending_retry();
#endif

	SDL_Event e;
	while (SDL_PollEvent(&e)) {
		tight_poll_count = 0;
		if (e.type == SDL_QUIT || e.type == SDL_APP_TERMINATING) {
			atomic_store(&g_ai5_quit_requested, true);
			sys_exit(0);
		}
#ifdef ELFHUB_SWITCH
		if (elfhub_switch_runtime_handle_event(&e))
			continue;
#endif
		if (e.type == SDL_APP_WILLENTERBACKGROUND
				|| e.type == SDL_APP_DIDENTERBACKGROUND) {
			mixer_pause(true);
			input_clear_state();
			if (game && game->handle_event)
				game->handle_event(&e);
			continue;
		}
		if (e.type == SDL_APP_DIDENTERFOREGROUND) {
			mixer_pause(false);
			gfx_recreate_texture();
			gfx_screen_dirty();
			continue;
		}
		if (e.type == SDL_FINGERUP && e.tfinger.pressure < 0.0f) {
			/* Cancelled touch (Android ACTION_CANCEL): clear touch state without firing click */
			key_down[INPUT_ACTIVATE] = false;
			key_down_timestamp[INPUT_ACTIVATE] = 0;
			key_press_pending[INPUT_ACTIVATE] = false;
			key_pulse_until[INPUT_ACTIVATE] = 0;
			touch_press_deferred = false;
			key_down[INPUT_CANCEL] = false;
			key_down_timestamp[INPUT_CANCEL] = 0;
			key_press_pending[INPUT_CANCEL] = false;
			key_pulse_until[INPUT_CANCEL] = 0;
			touch_two_finger = false;
			touch_hover_active = false;
			if (game && game->handle_event)
				game->handle_event(&e);
			continue;
		}
		if (game->handle_event && game->handle_event(&e))
			continue;
		switch (e.type) {
		case SDL_WINDOWEVENT:
			handle_window_event(&e.window);
			break;
		case SDL_KEYDOWN:
			if (e.key.windowID != 0 && e.key.windowID != gfx.window_id)
				break;
			key_event(&e.key, true);
			switch (e.key.keysym.sym) {
			case SDLK_F10:    gfx_screenshot(); break;
			case SDLK_F11:    gfx_window_toggle_fullscreen(); break;
			case SDLK_F12:    if (debug_on_F12) dbg_repl(); break;
			case SDLK_MINUS:  gfx_window_decrease_integer_size(); break;
			case SDLK_EQUALS: gfx_window_increase_integer_size(); break;
			}
			break;
		case SDL_KEYUP:
			if (e.key.windowID != 0 && e.key.windowID != gfx.window_id)
				break;
			key_event(&e.key, false);
			break;
		case SDL_MOUSEMOTION:
			if (e.motion.which == AI5_INJECTED_MOUSE_ID) {
				int max_x = gfx_view.w > 0 ? (int)gfx_view.w - 1 : 0;
				int max_y = gfx_view.h > 0 ? (int)gfx_view.h - 1 : 0;
				ai5_touch_set_pos((unsigned)clamp(0, max_x, e.motion.x),
						(unsigned)clamp(0, max_y, e.motion.y));
			} else {
				unsigned cx, cy;
				ai5_touch_clear_active();
				cursor_get_pos(&cx, &cy);
			}
			cursor_mark_dirty();
			break;
		case SDL_MOUSEBUTTONDOWN:
			if (e.button.windowID != 0 && e.button.windowID != gfx.window_id)
				break;
			if (e.button.which == AI5_INJECTED_MOUSE_ID) {
				int max_x = gfx_view.w > 0 ? (int)gfx_view.w - 1 : 0;
				int max_y = gfx_view.h > 0 ? (int)gfx_view.h - 1 : 0;
				ai5_touch_set_pos((unsigned)clamp(0, max_x, e.button.x),
						(unsigned)clamp(0, max_y, e.button.y));
			} else {
				unsigned cx, cy;
				ai5_touch_clear_active();
				cursor_get_pos(&cx, &cy);
			}
			cursor_mark_dirty();
			mouse_event(&e.button, true);
			break;
		case SDL_MOUSEBUTTONUP:
			if (e.button.windowID != 0 && e.button.windowID != gfx.window_id)
				break;
			if (e.button.which == AI5_INJECTED_MOUSE_ID) {
				int max_x = gfx_view.w > 0 ? (int)gfx_view.w - 1 : 0;
				int max_y = gfx_view.h > 0 ? (int)gfx_view.h - 1 : 0;
				ai5_touch_set_pos((unsigned)clamp(0, max_x, e.button.x),
						(unsigned)clamp(0, max_y, e.button.y));
			}
			mouse_event(&e.button, false);
			break;
		case SDL_FINGERDOWN: {
			unsigned lx, ly;
			if (!touch_map_logical(e.tfinger.x, e.tfinger.y, &lx, &ly))
				break;
			ai5_touch_set_pos(lx, ly);
			cursor_mark_dirty();
			if (SDL_GetNumTouchFingers(e.tfinger.touchId) >= 2) {
				touch_two_finger = true;
				touch_hover_active = false;
				input_key_event(INPUT_ACTIVATE, false);
				key_down_timestamp[INPUT_ACTIVATE] = 0;
				key_press_pending[INPUT_ACTIVATE] = false;
				key_pulse_until[INPUT_ACTIVATE] = 0;
				touch_press_deferred = false;
				input_key_event(INPUT_CANCEL, true);
			} else if (touch_uses_hover_click()) {
				/* Point-and-click cursor scenes (Isaku): touch & drag previews hotspots
				 * and cursor icons live; lifting the finger triggers the click. */
				touch_two_finger = false;
				touch_hover_active = true;
			} else {
				touch_two_finger = false;
				touch_hover_active = false;
				ai5_touch_mark_tap();
				input_key_event(INPUT_ACTIVATE, true);
				touch_press_deferred = true;
			}
			break;
		}
		case SDL_FINGERMOTION: {
			unsigned lx, ly;
			if (!touch_map_logical(e.tfinger.x, e.tfinger.y, &lx, &ly))
				break;
			ai5_touch_set_pos(lx, ly);
			cursor_mark_dirty();
			break;
		}
		case SDL_FINGERUP: {
			unsigned lx, ly;
			if (touch_map_logical(e.tfinger.x, e.tfinger.y, &lx, &ly)) {
				ai5_touch_set_pos(lx, ly);
				cursor_mark_dirty();
			}
			if (touch_two_finger) {
				input_key_event(INPUT_CANCEL, false);
				touch_hover_active = false;
				if (SDL_GetNumTouchFingers(e.tfinger.touchId) == 0)
					touch_two_finger = false;
			} else if (touch_hover_active) {
				touch_hover_active = false;
				ai5_touch_mark_tap();
				input_pulse_key(INPUT_ACTIVATE, 80);
			} else {
				input_key_event(INPUT_ACTIVATE, false);
			}
			break;
		}
		case SDL_MOUSEWHEEL:
			if (e.wheel.windowID != 0 && e.wheel.windowID != gfx.window_id)
				break;
			wheel_delta += e.wheel.y * 120;
			if (e.wheel.y > 0)
				cursor_set_direction(CURSOR_DIR_UP);
			else if (e.wheel.y < 0)
				cursor_set_direction(CURSOR_DIR_DOWN);
			break;
#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
		case SDL_CONTROLLERDEVICEADDED:
			if (!controller)
				controller = SDL_GameControllerOpen(e.cdevice.which);
			break;
		case SDL_CONTROLLERDEVICEREMOVED:
			if (active_controller(e.cdevice.which)) {
				SDL_GameControllerClose(controller);
				controller = find_controller();
			}
			break;
		case SDL_CONTROLLERBUTTONDOWN:
		case SDL_CONTROLLERBUTTONUP:
			if (active_controller(e.cdevice.which))
				controller_button_event(&e.cbutton);
			break;
#endif
		case SDL_RENDER_DEVICE_RESET:
		case SDL_RENDER_TARGETS_RESET:
			gfx_recreate_texture();
			break;
		default:
			if (e.type == cursor_swap_event)
				cursor_swap();
			break;
		}
	}
	controller_update_analog();
#ifdef ELFHUB_SWITCH
	{
		int sw_paused = 0;
		if (elfhub_switch_runtime_tick(&sw_paused)) {
			ai5_cmd_quit();
			sys_exit(0);
		}
		if (sw_paused) {
			if (!sw_was_paused) {
				sw_was_paused = true;
				ai5_audio_set_paused(1);
				input_clear_state();
			}
			bool first_sw_pause_frame = true;
			while (sw_paused) {
				SDL_Event sw_ev;
				while (SDL_PollEvent(&sw_ev)) {
					if (sw_ev.type == SDL_QUIT || sw_ev.type == SDL_APP_TERMINATING) {
						ai5_cmd_quit();
						sys_exit(0);
					}
					if (elfhub_switch_runtime_handle_event(&sw_ev))
						continue;
					if (sw_ev.type == SDL_WINDOWEVENT) {
						handle_window_event(&sw_ev.window);
					}
				}
				gfx_process_pending_screenshot();
				if (atomic_load(&g_ai5_quit_requested))
					sys_exit(0);
				if (first_sw_pause_frame || elfhub_switch_runtime_overlay_dirty()) {
					gfx_present_overlay_frame();
					first_sw_pause_frame = false;
				}
				SDL_Delay(16);
				if (elfhub_switch_runtime_tick(&sw_paused)) {
					ai5_cmd_quit();
					sys_exit(0);
				}
			}
			sw_was_paused = false;
			ai5_audio_set_paused(0);
			input_clear_state();
			gfx_screen_dirty();
		} else if (sw_was_paused) {
			sw_was_paused = false;
			ai5_audio_set_paused(0);
		}
	}
#endif
	last_events_ms = input_get_ticks64();
	last_events_inited = true;
}

void vm_delay(int ms)
{
	SDL_Delay(ms);
}

uint32_t vm_get_ticks(void)
{
	return SDL_GetTicks();
}

#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
static bool event_is_dir(enum input_event_type type)
{
	switch (type) {
	case INPUT_UP:
	case INPUT_DOWN:
	case INPUT_LEFT:
	case INPUT_RIGHT:
		return true;
	default:
		return false;
	}
}

static bool have_analog_dpad(void)
{
	return config.controller.enabled &&
		(config.controller.left_stick == CONFIG_STICK_DPAD
		 || config.controller.right_stick == CONFIG_STICK_DPAD);
}

#ifndef M_PI
#define M_PI (3.14159265358979323846)
#endif

/*
 * An analog D-pad direction is considered to be down if:
 *   * the magnitude of its vector is > 0.5
 *   * the angle of its vector is within 60 degrees of the cardinal direction
 * This creates a 30 degree zone along the diagonals where two directions can
 * be down simultaneously.
 */
static bool analog_dpad_down(float x, float y, enum input_event_type type)
{
	if (sqrtf(x*x + y*y) < 0.5f)
		return false;
	float ang = atan2f(-y, x);
	if (ang < 0)
		ang += 2.f*M_PI;
	switch (type) {
	case INPUT_UP:
		return ang >= M_PI/6.f && ang <= (5.f*M_PI)/6.f;
	case INPUT_DOWN:
		return ang >= (7.f*M_PI)/6.f && ang <= (11.f*M_PI)/6.f;
	case INPUT_RIGHT:
		return ang >= (5.f*M_PI)/3.f || ang <= M_PI/3.f;
	case INPUT_LEFT:
		return ang >= (2.f*M_PI)/3.f && ang <= (4.f*M_PI)/3.f;
	default:
		return false;
	}
}

static bool input_analog_down(enum input_event_type type);
#else
static inline bool input_analog_down(enum input_event_type type)
{
	(void)type;
	return false;
}
#endif

static void input_poll_events_throttled(void)
{
	uint64_t now_ms = input_get_ticks64();
	if (!last_events_inited || (now_ms - last_events_ms) >= 4u) {
		handle_events();
		if (gfx_is_dirty(gfx.screen) || cursor_is_dirty())
			tight_poll_count = 0;
		return;
	}
	if (gfx_is_dirty(gfx.screen) || cursor_is_dirty()) {
		tight_poll_count = 0;
		return;
	}
	if (++tight_poll_count >= 64u) {
		tight_poll_count = 0;
		SDL_Delay(1);
	}
}

bool input_down(enum input_event_type type)
{
#ifdef AI5_EMBEDDED
	if (type < 0 || type >= INPUT_NR_INPUTS)
		return false;
#else
	assert(type >= 0 && type < INPUT_NR_INPUTS);
#endif
	input_poll_events_throttled();
	if (type == INPUT_CTRL && atomic_load(&g_ai5_skip_active)) {
		tight_poll_count = 0;
		return true;
	}
	if (type == INPUT_ACTIVATE && touch_press_deferred) {
		touch_press_deferred = false;
		return false;
	}
	if (key_down[type]) {
		key_press_pending[type] = false;
		tight_poll_count = 0;
		return true;
	}
	if (key_press_pending[type]) {
		key_press_pending[type] = false;
		if (key_down_timestamp[type] != 0
				&& SDL_GetTicks() - key_down_timestamp[type] < 500) {
			tight_poll_count = 0;
			return true;
		}
	}
	if (key_pulse_until[type] != 0) {
		uint32_t until = key_pulse_until[type];
		key_pulse_until[type] = 0;
		if ((int32_t)(until - SDL_GetTicks()) > 0) {
			tight_poll_count = 0;
			return true;
		}
	}
	if (input_analog_down(type)) {
		tight_poll_count = 0;
		return true;
	}
	return false;
}

bool input_is_physically_down(enum input_event_type type)
{
#ifdef AI5_EMBEDDED
	if (type < 0 || type >= INPUT_NR_INPUTS)
		return false;
#else
	assert(type >= 0 && type < INPUT_NR_INPUTS);
#endif
	input_poll_events_throttled();
	if (type == INPUT_CTRL && atomic_load(&g_ai5_skip_active)) {
		tight_poll_count = 0;
		return true;
	}
	if (key_down[type] || input_analog_down(type)) {
		tight_poll_count = 0;
		return true;
	}
	return false;
}

void input_flush_pointer_events(void)
{
	SDL_PumpEvents();
	SDL_FlushEvents(SDL_MOUSEBUTTONDOWN, SDL_MOUSEBUTTONUP);
	SDL_FlushEvents(SDL_FINGERDOWN, SDL_FINGERUP);
	/* Flushing UP events can drop a release matching an earlier DOWN; clear
	 * pointer button state so wait-for-release loops never deadlock. */
	key_down[INPUT_ACTIVATE] = false;
	key_down_timestamp[INPUT_ACTIVATE] = 0;
	key_press_pending[INPUT_ACTIVATE] = false;
	key_pulse_until[INPUT_ACTIVATE] = 0;
	key_down[INPUT_CANCEL] = false;
	key_down_timestamp[INPUT_CANCEL] = 0;
	key_press_pending[INPUT_CANCEL] = false;
	key_pulse_until[INPUT_CANCEL] = 0;
	touch_press_deferred = false;
	touch_two_finger = false;
	touch_hover_active = false;
}

#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
static bool input_analog_down(enum input_event_type type)
{
	if (!controller)
		return false;
	if (have_analog_dpad() && event_is_dir(type)) {
		if (config.controller.left_stick == CONFIG_STICK_DPAD) {
			float x = controller_get_stick_axis(SDL_CONTROLLER_AXIS_LEFTX);
			float y = controller_get_stick_axis(SDL_CONTROLLER_AXIS_LEFTY);
			if (analog_dpad_down(x, y, type))
				return true;
		}
		if (config.controller.right_stick == CONFIG_STICK_DPAD) {
			float x = controller_get_stick_axis(SDL_CONTROLLER_AXIS_RIGHTX);
			float y = controller_get_stick_axis(SDL_CONTROLLER_AXIS_RIGHTY);
			if (analog_dpad_down(x, y, type))
				return true;
		}
	}
	if (config.controller.enabled) {
		if (controller_ltrigger_mapping == type) {
			return controller_get_trigger_down(SDL_CONTROLLER_AXIS_TRIGGERLEFT);
		}
		if (controller_rtrigger_mapping == type) {
			return controller_get_trigger_down(SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
		}
	}
	return false;
}
#endif

// waits on the physical state only, so a new tap arriving meanwhile stays
// pending for the next input_down()
void _input_wait_until_up(enum input_event_type type)
{
	while (true) {
		handle_events();
		if (!key_down[type] && !input_analog_down(type))
			break;
		vm_peek();
		vm_delay(16);
	}
}
void input_wait_until_up(enum input_event_type type)
{
	if (!vm_flag_is_on(FLAG_WAIT_KEYUP))
		return;
	_input_wait_until_up(type);
}
