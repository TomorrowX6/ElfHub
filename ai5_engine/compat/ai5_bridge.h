#ifndef AI5_COMPAT_BRIDGE_H
#define AI5_COMPAT_BRIDGE_H

#ifdef __cplusplus
extern "C" {
#endif

int  ai5_engine_main(int argc, char **argv);
void ai5_cmd_send_key(int sdl_keycode, int pressed);
void ai5_cmd_toggle_skip(void);
void ai5_cmd_set_skip(int on);
int  ai5_cmd_get_skip_state(void);
void ai5_cmd_quit(void);
void ai5_cmd_set_encoding(const char *enc);
void ai5_cmd_save_screenshot(const char *path);
void ai5_inject_pointer_move(int logical_x, int logical_y);
void ai5_inject_mouse_button(int button, int pressed, int logical_x, int logical_y);
void ai5_inject_mouse_wheel(int delta_y);
int  ai5_get_canvas_size(int *out_w, int *out_h);
void ai5_audio_set_paused(int paused);
void ai5_audio_retry_device(void);

#ifdef __cplusplus
}
#endif

#endif /* AI5_COMPAT_BRIDGE_H */
