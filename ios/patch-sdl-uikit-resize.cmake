function(patch_file_checked rel old new label)
  set(path "${SOURCE_DIR}/${rel}")
  file(READ "${path}" source)
  string(FIND "${source}" "${new}" patched)
  if(NOT patched EQUAL -1)
    return()
  endif()
  string(FIND "${source}" "${old}" position)
  if(position EQUAL -1 AND ARGC EQUAL 5)
    set(old "${ARGV4}")
    string(FIND "${source}" "${old}" position)
  endif()
  if(position EQUAL -1)
    message(FATAL_ERROR "Unexpected ${label} source")
  endif()
  string(REPLACE "${old}" "${new}" source "${source}")
  file(WRITE "${path}" "${source}")
endfunction()

# 1. Skip sending stale fullscreen_mode (display->desktop_mode) dimensions on UIKit
#    when restoring a fullscreen window from background; UIKit's authoritative window
#    size comes from the live UIView bounds via UIKit_UpdateWindowBorder / viewDidLayoutSubviews.
set(video_old [=[                /* Generate a mode change event here */
                if (resized) {
                    if (SDL_strcmp(_this->name, "Android") != 0 && SDL_strcmp(_this->name, "windows") != 0) {]=])
set(video_new [=[                /* Generate a mode change event here */
                if (resized) {
                    /* ElfHub: UIKit uses live view bounds, not stale display->desktop_mode. */
                    if (SDL_strcmp(_this->name, "Android") != 0 && SDL_strcmp(_this->name, "windows") != 0 && SDL_strcmp(_this->name, "uikit") != 0) {]=])
patch_file_checked("src/video/SDL_video.c" "${video_old}" "${video_new}" "SDL video fullscreen resize")

# SDL creates a separate UIWindow before ElfHub attaches it to the game scene.
set(layout_old [=[    if (!UIKit_IsSystemVersionAtLeast(9.0)) {
        self.frame = self.screen.bounds;
    }]=])
set(layout_new [=[    if (self.windowScene) {
        CGRect sceneBounds = self.windowScene.coordinateSpace.bounds;
        if (!CGRectIsEmpty(sceneBounds) && !CGRectEqualToRect(self.frame, sceneBounds)) {
            self.frame = sceneBounds;
        }
    } else if (!UIKit_IsSystemVersionAtLeast(9.0)) {
        self.frame = self.screen.bounds;
    }]=])
patch_file_checked("src/video/uikit/SDL_uikitwindow.m" "${layout_old}" "${layout_new}" "SDL scene window frame")

set(view_old [=[    viewcontroller.view.frame = UIKit_ComputeViewFrame(window, data.uiwindow.screen);]=])
set(view_new [=[    viewcontroller.view.frame = data.uiwindow.windowScene ? data.uiwindow.bounds :
        UIKit_ComputeViewFrame(window, data.uiwindow.screen);]=])
patch_file_checked("src/video/uikit/SDL_uikitwindow.m" "${view_old}" "${view_new}" "SDL scene view frame")

# 2. Keep SDL_Window dimensions synchronized with live UIKit view bounds whenever
#    UIKit_UpdateWindowBorder runs (e.g., on fullscreen restore from background).
set(uikit_old [=[#endif

    [viewcontroller.view setNeedsLayout];
    [viewcontroller.view layoutIfNeeded];
}]=])
set(uikit_new [=[#endif

    [viewcontroller.view setNeedsLayout];
    [viewcontroller.view layoutIfNeeded];

    /* ElfHub: sync SDL window dimensions with live UIKit view bounds on fullscreen restore. */
    const CGSize size = viewcontroller.view.bounds.size;
    int w = (int)size.width;
    int h = (int)size.height;
    if (w > 0 && h > 0) {
        SDL_SendWindowEvent(window, SDL_WINDOWEVENT_RESIZED, w, h);
    }
}]=])
patch_file_checked("src/video/uikit/SDL_uikitwindow.m" "${uikit_old}" "${uikit_new}" "SDL UIKit window border")

# UIKit releases the Objective-C display data before the generic SDL cleanup.
set(disconnect_old [=[            CFRelease(SDL_GetDisplayDriverData(i));
            SDL_DelVideoDisplay(i);]=])
set(disconnect_new [=[            CFRelease(SDL_GetDisplayDriverData(i));
            SDL_GetDisplay(i)->driverdata = NULL;
            SDL_DelVideoDisplay(i);]=])
patch_file_checked("src/video/uikit/SDL_uikitmodes.m" "${disconnect_old}" "${disconnect_new}" "UIKit display disconnect")

# UIKit broadcasts keyboard notifications to all observers. Only adjust SDL's
# game view for an editing session explicitly opened by this controller.
set(keyboard_old [=[    BOOL shouldStartTextInput = NO;

    if (!SDL_IsTextInputActive() && !hidingKeyboard && !rotatingOrientation) {
        shouldStartTextInput = YES;
    }]=])
set(keyboard_previous [=[    if (!keyboardVisible || !textField.isFirstResponder) {
        return;
    }]=])
set(keyboard_new [=[    if (!SDL_IsTextInputActive() || !textField.isFirstResponder) {
        return;
    }]=])
set(start_old [=[    if (shouldStartTextInput) {
        SDL_StartTextInput();
    }]=])
set(start_new [=[    /* Text input is started explicitly by the game. */]=])
patch_file_checked("src/video/uikit/SDL_uikitviewcontroller.m" "${keyboard_old}" "${keyboard_new}" "SDL keyboard notification ownership" "${keyboard_previous}")
patch_file_checked("src/video/uikit/SDL_uikitviewcontroller.m" "${start_old}" "${start_new}" "SDL implicit text session")
