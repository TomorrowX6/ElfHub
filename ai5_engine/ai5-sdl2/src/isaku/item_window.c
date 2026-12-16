/* Copyright (C) 2026 Nunuhara Cabbage <nunuhara@haniwa.technology>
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
#include "cursor.h"
#include "gfx_private.h"
#include "input.h"

#include "isaku.h"

#define ITEM_WINDOW_W 320
#define ITEM_WINDOW_H 32
#define OVERLAY_X 160
#define OVERLAY_Y 224
struct {
	SDL_Window *window;
	SDL_Renderer *renderer;
	SDL_Texture *texture;
	uint32_t window_id;
	bool enabled;
	bool opened;
	bool created;
	bool lmb_down;
	bool rmb_down;
	uint32_t lmb_latch_until;
	uint32_t rmb_latch_until;
	bool touch_hover_active;
	bool touch_started_outside;
	bool use_overlay;
	int selected;
} item_window = {0};

static void item_overlay_create(void);

static void item_window_clear_buttons(void)
{
	item_window.lmb_down = false;
	item_window.rmb_down = false;
	item_window.lmb_latch_until = 0;
	item_window.rmb_latch_until = 0;
	item_window.touch_hover_active = false;
	item_window.touch_started_outside = false;
}

static void item_window_destroy_handles(void)
{
	if (item_window.texture) {
		SDL_DestroyTexture(item_window.texture);
		item_window.texture = NULL;
	}
	if (item_window.renderer) {
		SDL_DestroyRenderer(item_window.renderer);
		item_window.renderer = NULL;
	}
	if (item_window.window) {
		SDL_DestroyWindow(item_window.window);
		item_window.window = NULL;
	}
	item_window.window_id = 0;
}

void isaku_item_window_reset(void)
{
	item_window_destroy_handles();
	memset(&item_window, 0, sizeof(item_window));
	item_window.selected = -1;
}

static void item_window_create(void)
{
#ifdef AI5_EMBEDDED
	/* Embedded SDL2 platforms only support a single window; force overlay mode. */
	item_window.use_overlay = true;
	item_overlay_create();
	return;
#else
	item_window_destroy_handles();
	int x, y;
	SDL_GetWindowPosition(gfx.window, &x, &y);
	SDL_CTOR(SDL_CreateWindow, item_window.window, "Items",
			x + config.itemwin.x, y + config.itemwin.y,
			ITEM_WINDOW_W, ITEM_WINDOW_H,
			SDL_WINDOW_HIDDEN);
	item_window.window_id = SDL_GetWindowID(item_window.window);
	SDL_CTOR(SDL_CreateRenderer, item_window.renderer, item_window.window, -1, 0);
	SDL_CALL(SDL_SetRenderDrawColor, item_window.renderer, 0, 0, 0, SDL_ALPHA_OPAQUE);
	SDL_CALL(SDL_RenderSetLogicalSize, item_window.renderer, ITEM_WINDOW_W, ITEM_WINDOW_H);
	SDL_CTOR(SDL_CreateTexture, item_window.texture, item_window.renderer,
			gfx.display->format->format, SDL_TEXTUREACCESS_STATIC,
			ITEM_WINDOW_W, ITEM_WINDOW_H);
#endif
}

static void item_overlay_create(void)
{
	SDL_Surface *s = gfx_get_overlay(1);
	if (!s)
		return;
	SDL_Rect r = { 0, 0, 640, 480 };
	SDL_CALL(SDL_FillRect, s, &r, SDL_MapRGBA(s->format, 0, 0, 0, 200));
}

void isaku_item_window_create(void)
{
#ifdef AI5_EMBEDDED
	item_window.use_overlay = true;
#endif
	if (item_window.use_overlay)
		item_overlay_create();
	else
		item_window_create();
	item_window.created = true;
	item_window.enabled = true;
	item_window.opened = false;
	item_window.lmb_down = false;
	item_window.rmb_down = false;
	item_window.lmb_latch_until = 0;
	item_window.rmb_latch_until = 0;
	item_window.selected = -1;
}

static void item_window_update(void)
{
	if (!item_window.renderer || !item_window.texture)
		return;
	SDL_Surface *s7 = gfx_get_surface(7);
	if (!s7 || !s7->pixels)
		return;
	if (SDL_MUSTLOCK(s7))
		SDL_CALL(SDL_LockSurface, s7);
	int rc = SDL_UpdateTexture(item_window.texture, NULL, s7->pixels, s7->pitch);
	if (SDL_MUSTLOCK(s7))
		SDL_UnlockSurface(s7);
	if (rc < 0) {
		WARNING("SDL_UpdateTexture: %s", SDL_GetError());
		return;
	}
	if (SDL_RenderClear(item_window.renderer) < 0 ||
			SDL_RenderCopy(item_window.renderer, item_window.texture, NULL, NULL) < 0) {
		WARNING("SDL_RenderCopy: %s", SDL_GetError());
		return;
	}
	SDL_RenderPresent(item_window.renderer);
}

static void item_overlay_update(void)
{
	SDL_Surface *s7 = gfx_get_surface(7);
	SDL_Surface *ov = gfx_get_overlay(1);
	if (!s7 || !ov)
		return;
	SDL_Rect src = { 0, 0, ITEM_WINDOW_W, ITEM_WINDOW_H };
	SDL_Rect dst = { OVERLAY_X, OVERLAY_Y, ITEM_WINDOW_W, ITEM_WINDOW_H };
	SDL_CALL(SDL_BlitSurface, s7, &src, ov, &dst);
	gfx_screen_dirty();
}

void isaku_item_window_update(void)
{
	if (!item_window.opened)
		return;
	if (item_window.use_overlay)
		item_overlay_update();
	else
		item_window_update();
}

void isaku_item_window_toggle(void)
{
	if (!item_window.enabled)
		return;
	if (item_window.opened) {
		if (item_window.use_overlay)
			gfx_overlay_disable(1);
		else if (item_window.window)
			SDL_HideWindow(item_window.window);
		isaku_builtin_se_play("wincls.wav");
		item_window.opened = false;
		item_window_clear_buttons();
	} else {
		if (item_window.use_overlay)
			gfx_overlay_enable(1);
		else if (item_window.window)
			SDL_ShowWindow(item_window.window);
		isaku_builtin_se_play("winopn.wav");
		item_window.opened = true;
		isaku_item_window_update();
	}
}

static void overlay_select_item(int i)
{
	cursor_set_pos(OVERLAY_X + 16 + i * 32, OVERLAY_Y + 16);
	item_window.selected = i;
}

void isaku_item_window_tick(void)
{
	if (!item_window.opened)
		return;

	if (input_down(INPUT_SPACE)) {
		_input_wait_until_up(INPUT_SPACE);
		isaku_item_window_toggle();
		return;
	}

	if (input_down(INPUT_CANCEL)) {
		_input_wait_until_up(INPUT_CANCEL);
		isaku_item_window_toggle();
		return;
	}

	if (!item_window.use_overlay)
		return;

	if (input_down(INPUT_LEFT)) {
		_input_wait_until_up(INPUT_LEFT);
		if (item_window.selected < 0)
			overlay_select_item(0);
		else if (item_window.selected == 0)
			overlay_select_item(9);
		else
			overlay_select_item(item_window.selected - 1);
	} else if (input_down(INPUT_RIGHT)) {
		_input_wait_until_up(INPUT_RIGHT);
		if (item_window.selected < 0)
			overlay_select_item(0);
		else if (item_window.selected >= 9)
			overlay_select_item(0);
		else
			overlay_select_item(item_window.selected + 1);
	}
}

static void handle_button_event(SDL_MouseButtonEvent *e)
{
	if (e->button == SDL_BUTTON_LEFT) {
		item_window.lmb_down = e->state == SDL_PRESSED;
		if (!item_window.lmb_down)
			item_window.lmb_latch_until = 0;
	} else if (e->button == SDL_BUTTON_RIGHT) {
		item_window.rmb_down = e->state == SDL_PRESSED;
		if (!item_window.rmb_down)
			item_window.rmb_latch_until = 0;
	}
}

static bool item_window_event(SDL_Event *e)
{
	switch (e->type) {
	case SDL_APP_WILLENTERBACKGROUND:
	case SDL_APP_DIDENTERBACKGROUND:
		item_window_clear_buttons();
		return false;
	case SDL_WINDOWEVENT:
		if (e->window.windowID != item_window.window_id) {
			if (e->window.event == SDL_WINDOWEVENT_FOCUS_LOST
					|| e->window.event == SDL_WINDOWEVENT_HIDDEN
					|| e->window.event == SDL_WINDOWEVENT_MINIMIZED)
				item_window_clear_buttons();
			return false;
		}
		switch (e->window.event) {
		case SDL_WINDOWEVENT_SHOWN:
		case SDL_WINDOWEVENT_EXPOSED:
		case SDL_WINDOWEVENT_RESIZED:
		case SDL_WINDOWEVENT_SIZE_CHANGED:
		case SDL_WINDOWEVENT_MAXIMIZED:
		case SDL_WINDOWEVENT_RESTORED:
			isaku_item_window_update();
			break;
		case SDL_WINDOWEVENT_FOCUS_LOST:
		case SDL_WINDOWEVENT_HIDDEN:
		case SDL_WINDOWEVENT_MINIMIZED:
			item_window_clear_buttons();
			break;
		case SDL_WINDOWEVENT_CLOSE:
			if (item_window.opened)
				isaku_item_window_toggle();
			break;
		}
		return true;
	case SDL_MOUSEBUTTONDOWN:
	case SDL_MOUSEBUTTONUP:
		if (e->button.windowID != item_window.window_id)
			return false;
		handle_button_event(&e->button);
		return true;
	case SDL_KEYUP:
	case SDL_KEYDOWN:
		if (e->key.windowID != item_window.window_id)
			return false;
		// handle space / cancel so that window can be closed when focused
		if (e->key.keysym.sym == SDLK_SPACE)
			input_key_event(INPUT_SPACE, e->type == SDL_KEYDOWN);
		else if (e->key.keysym.sym == SDLK_ESCAPE || e->key.keysym.sym == SDLK_AC_BACK)
			input_key_event(INPUT_CANCEL, e->type == SDL_KEYDOWN);
		break;
	}
	return false;
}

static bool item_overlay_touch_pos(float nx, float ny, unsigned *lx_out, unsigned *ly_out)
{
	int rlw = 0, rlh = 0;
	if (gfx.renderer)
		SDL_RenderGetLogicalSize(gfx.renderer, &rlw, &rlh);
	float fx, fy;
	if (rlw > 0 && rlh > 0) {
		fx = nx * (float)gfx_view.w;
		fy = ny * (float)gfx_view.h;
	} else {
		int win_w = (int)gfx_view.w, win_h = (int)gfx_view.h;
		if (gfx.window)
			SDL_GetWindowSize(gfx.window, &win_w, &win_h);
		int px = (int)(nx * (float)win_w);
		int py = (int)(ny * (float)win_h);
		fx = (float)px;
		fy = (float)py;
		if (gfx.renderer)
			SDL_RenderWindowToLogical(gfx.renderer, px, py, &fx, &fy);
	}
	unsigned lx = fx < 0.0f ? 0u : (fx >= (float)gfx_view.w ? gfx_view.w - 1 : (unsigned)fx);
	unsigned ly = fy < 0.0f ? 0u : (fy >= (float)gfx_view.h ? gfx_view.h - 1 : (unsigned)fy);
	ai5_touch_set_pos(lx, ly);
	cursor_mark_dirty();
	if (lx_out)
		*lx_out = lx;
	if (ly_out)
		*ly_out = ly;
	return lx >= OVERLAY_X && lx < OVERLAY_X + ITEM_WINDOW_W
		&& ly >= OVERLAY_Y && ly < OVERLAY_Y + ITEM_WINDOW_H;
}

static bool item_overlay_event(SDL_Event *e)
{
	if (!item_window.opened)
		return false;
	switch (e->type) {
	case SDL_APP_WILLENTERBACKGROUND:
	case SDL_APP_DIDENTERBACKGROUND:
		item_window_clear_buttons();
		return false;
	case SDL_WINDOWEVENT:
		if (e->window.event == SDL_WINDOWEVENT_FOCUS_LOST
				|| e->window.event == SDL_WINDOWEVENT_HIDDEN
				|| e->window.event == SDL_WINDOWEVENT_MINIMIZED)
			item_window_clear_buttons();
		return false;
	case SDL_MOUSEBUTTONDOWN:
	case SDL_MOUSEBUTTONUP:
		if (e->button.windowID != 0 && e->button.windowID != gfx.window_id)
			return false;
		if (e->button.which == AI5_INJECTED_MOUSE_ID) {
			int max_x = gfx_view.w > 0 ? (int)gfx_view.w - 1 : 0;
			int max_y = gfx_view.h > 0 ? (int)gfx_view.h - 1 : 0;
			ai5_touch_set_pos((unsigned)clamp(0, max_x, e->button.x),
					(unsigned)clamp(0, max_y, e->button.y));
		} else {
			ai5_touch_clear_active();
		}
		cursor_mark_dirty();
		handle_button_event(&e->button);
		return true;
	case SDL_FINGERDOWN: {
		bool in_bar = item_overlay_touch_pos(e->tfinger.x, e->tfinger.y, NULL, NULL);
		if (SDL_GetNumTouchFingers(e->tfinger.touchId) >= 2) {
			uint32_t until = SDL_GetTicks() + 50;
			if (!until)
				until = 1;
			item_window.touch_hover_active = false;
			item_window.touch_started_outside = false;
			item_window.lmb_down = false;
			item_window.lmb_latch_until = 0;
			item_window.rmb_down = true;
			item_window.rmb_latch_until = until;
		} else {
			/* Hover-preview item name on drag; pick up on release inside bar,
			 * or close overlay when tapping the dimmed backdrop outside the bar. */
			item_window.touch_hover_active = true;
			item_window.touch_started_outside = !in_bar;
		}
		return true;
	}
	case SDL_FINGERMOTION:
		item_overlay_touch_pos(e->tfinger.x, e->tfinger.y, NULL, NULL);
		return true;
	case SDL_FINGERUP: {
		if (e->tfinger.pressure < 0.0f) {
			/* Android ACTION_CANCEL: clear stuck buttons without updating cursor */
			item_window_clear_buttons();
			return false;
		}
		bool in_bar = item_overlay_touch_pos(e->tfinger.x, e->tfinger.y, NULL, NULL);
		if (item_window.rmb_down) {
			item_window.rmb_down = false;
			item_window.touch_hover_active = false;
			item_window.touch_started_outside = false;
		} else if (item_window.touch_hover_active) {
			bool started_outside = item_window.touch_started_outside;
			item_window.touch_hover_active = false;
			item_window.touch_started_outside = false;
			if (in_bar) {
				uint32_t until = SDL_GetTicks() + 50;
				if (!until)
					until = 1;
				item_window.lmb_down = false;
				item_window.lmb_latch_until = until;
			} else if (started_outside) {
				isaku_item_window_toggle();
			}
		} else if (SDL_GetNumTouchFingers(e->tfinger.touchId) == 0) {
			item_window.lmb_down = false;
			item_window.rmb_down = false;
		}
		return true;
	}
	}
	return false;
}

bool isaku_item_window_event(SDL_Event *e)
{
	if (item_window.use_overlay)
		return item_overlay_event(e);
	return item_window_event(e);
}

bool isaku_item_window_is_enabled(void)
{
	return item_window.enabled;
}

bool isaku_item_window_is_open(void)
{
	return item_window.enabled && item_window.opened;
}

void isaku_item_window_get_pos(int *x, int *y, int *w, int *h)
{
	if (!item_window.enabled) {
		*x = 0;
		*y = 0;
	} else if (item_window.use_overlay) {
		*x = OVERLAY_X;
		*y = OVERLAY_Y;
	} else if (item_window.window) {
		SDL_GetWindowPosition(item_window.window, x, y);
	} else {
		*x = 0;
		*y = 0;
	}
	*w = *x + ITEM_WINDOW_W - 1;
	*h = *y + ITEM_WINDOW_H - 1;
}

void isaku_item_window_get_cursor_pos(int *x, int *y)
{
	if (!item_window.enabled) {
		*x = ITEM_WINDOW_W;
		*y = ITEM_WINDOW_H;
	} else if (item_window.use_overlay) {
		unsigned ux = 0, uy = 0;
		cursor_get_pos(&ux, &uy);
		int cx = (int)ux;
		int cy = (int)uy;
		if (cx < OVERLAY_X || cy < OVERLAY_Y) {
			*x = ITEM_WINDOW_W;
			*y = ITEM_WINDOW_H;
		} else {
			*x = cx - OVERLAY_X;
			*y = cy - OVERLAY_Y;
		}
	} else if (!item_window.window || SDL_GetMouseFocus() != item_window.window) {
		*x = ITEM_WINDOW_W;
		*y = ITEM_WINDOW_H;
	} else {
		SDL_GetMouseState(x, y);
	}

	if (*x >= 0 && *x < ITEM_WINDOW_W && *y >= 0 && *y < ITEM_WINDOW_H) {
		item_window.selected = *x / 32;
	}
}

void isaku_item_window_enable(void)
{
	if (!item_window.created)
		return;
	item_window.enabled = true;
}

void isaku_item_window_disable(void)
{
	item_window.enabled = false;
	item_window_clear_buttons();
	if (item_window.opened) {
		if (item_window.use_overlay)
			gfx_overlay_disable(1);
		else if (item_window.window)
			SDL_HideWindow(item_window.window);
		item_window.opened = false;
	}
}

void isaku_item_window_get_mouse_state(bool *lmb_down, bool *rmb_down)
{
	if (!item_window.enabled || gfx_is_backgrounded()) {
		item_window_clear_buttons();
		*lmb_down = false;
		*rmb_down = false;
		return;
	}
	bool activate_down = false;
	if (item_window.use_overlay) {
		activate_down = input_down(INPUT_ACTIVATE);
	}
	uint32_t now = SDL_GetTicks();
	bool lmb_latched = item_window.lmb_latch_until
			&& (int32_t)(item_window.lmb_latch_until - now) > 0;
	bool rmb_latched = item_window.rmb_latch_until
			&& (int32_t)(item_window.rmb_latch_until - now) > 0;
	if (!lmb_latched)
		item_window.lmb_latch_until = 0;
	if (!rmb_latched)
		item_window.rmb_latch_until = 0;
	*lmb_down = item_window.lmb_down || lmb_latched || activate_down;
	*rmb_down = item_window.rmb_down || rmb_latched;
}

void isaku_item_window_use_overlay(void)
{
	if (item_window.created)
		return;
	item_window.use_overlay = true;
}
