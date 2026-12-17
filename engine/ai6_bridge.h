#ifndef AI6_BRIDGE_H
#define AI6_BRIDGE_H

#ifdef __cplusplus
extern "C" {
#endif

int  ai6_engine_main(int argc, char **argv);

void ai6_cmd_toggle_skip(void);
void ai6_cmd_toggle_auto(void);
void ai6_cmd_set_skip(int on);
void ai6_cmd_set_auto(int on);
int  ai6_cmd_get_skip_auto_state(void);
void ai6_cmd_open_backlog(void);
void ai6_cmd_open_save(void);
void ai6_cmd_open_load(void);
void ai6_cmd_open_config(void);
void ai6_cmd_quick_save(void);
void ai6_cmd_quick_load(void);
void ai6_cmd_set_speed(int mult);
void ai6_cmd_return_title(void);
void ai6_cmd_save_screenshot(const char *path);
void ai6_cmd_send_key(int sdl_keycode);
void ai6_cmd_quit(void);

void ai6_inject_pointer_move(int logical_x, int logical_y);
void ai6_inject_mouse_button(int button, int pressed, int logical_x, int logical_y);
void ai6_inject_mouse_wheel(int delta_y);
void ai6_inject_key(int sdl_keycode, int pressed);
int  ai6_get_canvas_size(int *out_w, int *out_h);

#ifdef __cplusplus
}
#endif

#endif /* AI6_BRIDGE_H */
