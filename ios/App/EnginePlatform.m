#import <AVFoundation/AVFoundation.h>
#import <OpenGLES/ES3/gl.h>
#import <UIKit/UIKit.h>

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <SDL_syswm.h>
#include <SDL_system.h>

#include "EnginePlatform.h"
#include "ai5_bridge.h"
#include "ai6_bridge.h"

static __weak UIWindow *g_launcher_window = nil;
static __weak UIWindow *g_game_window = nil;
static __weak UIWindow *g_closing_window = nil;
static UIInterfaceOrientationMask g_restore_orientation_mask = UIInterfaceOrientationMaskAllButUpsideDown;

static void (*g_background_hook)(int background) = NULL;
static void (*g_audio_retry_hook)(void) = NULL;

static ElfHubRuntimeAttachBlock g_runtime_attach = nil;
static ElfHubRuntimeTickBlock g_runtime_tick = nil;
static ElfHubRuntimeStateBlock g_runtime_state = nil;
static ElfHubRuntimeDetachBlock g_runtime_detach = nil;

static id g_inactive_observer = nil;
static id g_background_observer = nil;
static id g_foreground_observer = nil;
static id g_active_observer = nil;
static id g_audio_interrupt_observer = nil;
static id g_audio_route_observer = nil;
static id g_audio_reset_observer = nil;

static UIWindow *find_active_key_window(void)
{
    UIWindow *fallback = nil;
    for (UIScene *scene in UIApplication.sharedApplication.connectedScenes) {
        if (![scene isKindOfClass:UIWindowScene.class]) {
            continue;
        }
        UIWindowScene *windowScene = (UIWindowScene *)scene;
        UIWindow *candidate = nil;
        if (@available(iOS 15.0, *)) {
            candidate = windowScene.keyWindow;
        }
        if (!candidate) {
            for (UIWindow *w in windowScene.windows) {
                if (w.isKeyWindow && !w.hidden) {
                    candidate = w;
                    break;
                }
            }
        }
        if (!candidate) {
            candidate = windowScene.windows.firstObject;
        }
        if (scene.activationState == UISceneActivationStateForegroundActive && candidate) {
            return candidate;
        }
        if (!fallback && candidate) {
            fallback = candidate;
        }
    }
    return fallback;
}

static UIInterfaceOrientationMask orientation_mask_for(UIInterfaceOrientation orientation)
{
    switch (orientation) {
        case UIInterfaceOrientationLandscapeLeft:
            return UIInterfaceOrientationMaskLandscapeLeft;
        case UIInterfaceOrientationLandscapeRight:
            return UIInterfaceOrientationMaskLandscapeRight;
        case UIInterfaceOrientationPortraitUpsideDown:
            return UIInterfaceOrientationMaskPortraitUpsideDown;
        default:
            return UIInterfaceOrientationMaskPortrait;
    }
}

static void pause_active_sdl_audio(void)
{
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        return;
    }
    for (SDL_AudioDeviceID dev = 1; dev <= 16; dev++) {
        if (SDL_GetAudioDeviceStatus(dev) == SDL_AUDIO_PLAYING) {
            SDL_PauseAudioDevice(dev, 1);
        }
    }
}

static void remove_scene_observers(void)
{
    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    if (g_inactive_observer) {
        [center removeObserver:g_inactive_observer];
        g_inactive_observer = nil;
    }
    if (g_background_observer) {
        [center removeObserver:g_background_observer];
        g_background_observer = nil;
    }
    if (g_foreground_observer) {
        [center removeObserver:g_foreground_observer];
        g_foreground_observer = nil;
    }
    if (g_active_observer) {
        [center removeObserver:g_active_observer];
        g_active_observer = nil;
    }
    if (g_audio_interrupt_observer) {
        [center removeObserver:g_audio_interrupt_observer];
        g_audio_interrupt_observer = nil;
    }
    if (g_audio_route_observer) {
        [center removeObserver:g_audio_route_observer];
        g_audio_route_observer = nil;
    }
    if (g_audio_reset_observer) {
        [center removeObserver:g_audio_reset_observer];
        g_audio_reset_observer = nil;
    }
}

static void request_landscape(UIWindow *window)
{
    if (!window) {
        return;
    }
    if (@available(iOS 16.0, *)) {
        [window.rootViewController setNeedsUpdateOfSupportedInterfaceOrientations];
        if (window.windowScene) {
            UIWindowSceneGeometryPreferencesIOS *prefs = [[UIWindowSceneGeometryPreferencesIOS alloc]
                initWithInterfaceOrientations:UIInterfaceOrientationMaskLandscape];
            [window.windowScene requestGeometryUpdateWithPreferences:prefs errorHandler:^(NSError *error) {
                if (error) {
                    SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO, "Landscape geometry request failed: %s",
                                error.localizedDescription.UTF8String);
                }
            }];
        }
    } else {
        [UIViewController attemptRotationToDeviceOrientation];
    }
}

static void restore_launcher_orientation(UIWindow *window)
{
    if (!window) {
        return;
    }
    if (@available(iOS 16.0, *)) {
        [window.rootViewController setNeedsUpdateOfSupportedInterfaceOrientations];
        if (window.windowScene) {
            UIWindowSceneGeometryPreferencesIOS *prefs = [[UIWindowSceneGeometryPreferencesIOS alloc]
                initWithInterfaceOrientations:g_restore_orientation_mask];
            [window.windowScene requestGeometryUpdateWithPreferences:prefs errorHandler:nil];
        }
    } else {
        [UIViewController attemptRotationToDeviceOrientation];
    }
}

void elfhub_ios_set_runtime_callbacks(
    ElfHubRuntimeAttachBlock attach,
    ElfHubRuntimeTickBlock tick,
    ElfHubRuntimeStateBlock state,
    ElfHubRuntimeDetachBlock detach)
{
    g_runtime_attach = [attach copy];
    g_runtime_tick = [tick copy];
    g_runtime_state = [state copy];
    g_runtime_detach = [detach copy];
}

void elfhub_ios_set_background_hook(void (*hook)(int background))
{
    g_background_hook = hook;
}

void elfhub_ios_set_audio_retry_hook(void (*hook)(void))
{
    g_audio_retry_hook = hook;
}

void elfhub_ios_tick(void)
{
    if (g_runtime_tick) {
        g_runtime_tick();
    }
}

void elfhub_ios_set_runtime_state(int skip_active, int auto_active, int speed, int movie_playing)
{
    if (g_runtime_state) {
        g_runtime_state(skip_active, auto_active, speed, movie_playing);
    }
}

void elfhub_ios_begin_game(void)
{
    UIWindow *active = find_active_key_window();
    g_launcher_window = active;
    if (active.windowScene) {
        g_restore_orientation_mask = orientation_mask_for(active.windowScene.interfaceOrientation);
    } else {
        g_restore_orientation_mask = UIInterfaceOrientationMaskPortrait;
    }
    SDL_SetMainReady();
    SDL_iPhoneSetEventPump(SDL_TRUE);
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#ifdef SDL_HINT_IOS_HIDE_HOME_INDICATOR
    SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
#else
    SDL_SetHint("SDL_IOS_HIDE_HOME_INDICATOR", "2");
#endif
}

void elfhub_ios_begin_window(struct SDL_Window *window)
{
    if (!window) {
        return;
    }
    if (!g_launcher_window) {
        g_launcher_window = find_active_key_window();
        if (g_launcher_window.windowScene) {
            g_restore_orientation_mask = orientation_mask_for(g_launcher_window.windowScene.interfaceOrientation);
        }
    }

    SDL_SysWMinfo info;
    memset(&info, 0, sizeof(info));
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_UIKIT) {
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO, "elfhub_ios_begin_window: SDL_GetWindowWMInfo failed: %s", SDL_GetError());
        return;
    }

    UIWindow *native = info.info.uikit.window;
    if (!native) {
        return;
    }
    if (g_launcher_window.windowScene) {
        native.windowScene = g_launcher_window.windowScene;
    }
    if (native.windowScene) {
        native.frame = native.windowScene.coordinateSpace.bounds;
    }
    g_game_window = native;
    g_closing_window = native;
    native.windowLevel = UIWindowLevelNormal + 1;
    [native makeKeyAndVisible];
    [native setNeedsLayout];
    [native layoutIfNeeded];
    request_landscape(native);

    remove_scene_observers();
    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    UIWindowScene *targetScene = native.windowScene;

    g_inactive_observer = [center addObserverForName:UISceneWillDeactivateNotification
                                              object:targetScene
                                               queue:nil
                                          usingBlock:^(NSNotification *notification) {
        (void)notification;
        SDL_OnApplicationWillResignActive();
        if (SDL_GL_GetCurrentContext()) {
            glFinish();
        }
        if (g_background_hook) {
            g_background_hook(1);
        }
    }];

    g_background_observer = [center addObserverForName:UISceneDidEnterBackgroundNotification
                                                object:targetScene
                                                 queue:nil
                                            usingBlock:^(NSNotification *notification) {
        (void)notification;
        UIApplication.sharedApplication.idleTimerDisabled = NO;
        SDL_OnApplicationDidEnterBackground();
    }];

    g_foreground_observer = [center addObserverForName:UISceneWillEnterForegroundNotification
                                                object:targetScene
                                                 queue:nil
                                            usingBlock:^(NSNotification *notification) {
        (void)notification;
        SDL_OnApplicationWillEnterForeground();
    }];

    g_active_observer = [center addObserverForName:UISceneDidActivateNotification
                                            object:targetScene
                                             queue:nil
                                        usingBlock:^(NSNotification *notification) {
        (void)notification;
        SDL_OnApplicationDidBecomeActive();
        UIWindow *win = g_game_window;
        if (win) {
            NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
            BOOL keepAwake = ([defaults objectForKey:@"hub.keepScreenOn"] == nil) || [defaults boolForKey:@"hub.keepScreenOn"];
            UIApplication.sharedApplication.idleTimerDisabled = keepAwake;
            if (@available(iOS 16.0, *)) {
                [win.rootViewController setNeedsUpdateOfSupportedInterfaceOrientations];
                if (win.bounds.size.width < win.bounds.size.height && win.windowScene) {
                    UIWindowSceneGeometryPreferencesIOS *prefs = [[UIWindowSceneGeometryPreferencesIOS alloc]
                        initWithInterfaceOrientations:UIInterfaceOrientationMaskLandscape];
                    [win.windowScene requestGeometryUpdateWithPreferences:prefs errorHandler:nil];
                }
            }
            [win setNeedsLayout];
            [win layoutIfNeeded];
            [win.rootViewController.view setNeedsLayout];
            [win.rootViewController.view layoutIfNeeded];
        }
        if (g_background_hook) {
            g_background_hook(0);
        }
        if (g_audio_retry_hook) {
            g_audio_retry_hook();
        }
    }];

    g_audio_interrupt_observer = [center addObserverForName:AVAudioSessionInterruptionNotification
                                                     object:AVAudioSession.sharedInstance
                                                      queue:NSOperationQueue.mainQueue
                                                 usingBlock:^(NSNotification *notification) {
        NSNumber *type = notification.userInfo[AVAudioSessionInterruptionTypeKey];
        if (!type) {
            return;
        }
        AVAudioSessionInterruptionType interruptType = (AVAudioSessionInterruptionType)type.unsignedIntegerValue;
        if (interruptType == AVAudioSessionInterruptionTypeBegan) {
            pause_active_sdl_audio();
        } else if (interruptType == AVAudioSessionInterruptionTypeEnded) {
            if (UIApplication.sharedApplication.applicationState == UIApplicationStateActive) {
                NSError *audioErr = nil;
                [AVAudioSession.sharedInstance setActive:YES error:&audioErr];
                if (g_audio_retry_hook) {
                    g_audio_retry_hook();
                }
            }
        }
    }];

    g_audio_route_observer = [center addObserverForName:AVAudioSessionRouteChangeNotification
                                                 object:AVAudioSession.sharedInstance
                                                  queue:NSOperationQueue.mainQueue
                                             usingBlock:^(NSNotification *notification) {
        NSNumber *reasonNum = notification.userInfo[AVAudioSessionRouteChangeReasonKey];
        if (!reasonNum) {
            return;
        }
        AVAudioSessionRouteChangeReason reason = (AVAudioSessionRouteChangeReason)reasonNum.unsignedIntegerValue;
        if (reason == AVAudioSessionRouteChangeReasonNewDeviceAvailable ||
            reason == AVAudioSessionRouteChangeReasonOldDeviceUnavailable ||
            reason == AVAudioSessionRouteChangeReasonRouteConfigurationChange) {
            if (UIApplication.sharedApplication.applicationState == UIApplicationStateActive && g_audio_retry_hook) {
                g_audio_retry_hook();
            }
        }
    }];

    g_audio_reset_observer = [center addObserverForName:AVAudioSessionMediaServicesWereResetNotification
                                                 object:AVAudioSession.sharedInstance
                                                  queue:NSOperationQueue.mainQueue
                                             usingBlock:^(NSNotification *notification) {
        (void)notification;
        if (UIApplication.sharedApplication.applicationState == UIApplicationStateActive) {
            NSError *audioErr = nil;
            [AVAudioSession.sharedInstance setActive:YES error:&audioErr];
            if (g_audio_retry_hook) {
                g_audio_retry_hook();
            }
        }
    }];

    if (g_runtime_attach) {
        g_runtime_attach(native);
    }
}

void elfhub_ios_end_window(struct SDL_Window *window)
{
    (void)window;
    if (g_runtime_detach) {
        g_runtime_detach();
    }
    remove_scene_observers();
    if (g_game_window) {
        g_closing_window = g_game_window;
        g_game_window.hidden = YES;
        g_game_window = nil;
    }
}

void elfhub_ios_end_game(void)
{
    if (g_runtime_detach) {
        g_runtime_detach();
    }
    remove_scene_observers();
    g_background_hook = NULL;
    g_audio_retry_hook = NULL;
    elfhub_ios_set_runtime_callbacks(nil, nil, nil, nil);

    if (g_game_window) {
        g_closing_window = g_game_window;
        g_game_window.hidden = YES;
        g_game_window = nil;
    }
    UIWindow *closing = g_closing_window;
    if (closing) {
        closing.hidden = YES;
        closing.windowScene = nil;
        g_closing_window = nil;
    }

    SDL_iPhoneSetEventPump(SDL_FALSE);
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "Portrait LandscapeLeft LandscapeRight");
    UIApplication.sharedApplication.idleTimerDisabled = NO;

    UIWindow *launcher = g_launcher_window ?: find_active_key_window();
    if (launcher) {
        [launcher makeKeyAndVisible];
        restore_launcher_orientation(launcher);
    }
    g_launcher_window = nil;
}

static int run_engine_with_nsargs(int (*entry)(int, char **), NSArray<NSString *> *args)
{
    char saved_cwd[PATH_MAX];
    BOOL have_cwd = (getcwd(saved_cwd, sizeof(saved_cwd)) != NULL);

    NSUInteger count = args.count;
    char **argv = (char **)calloc(count + 1, sizeof(char *));
    if (!argv) {
        return -1;
    }
    for (NSUInteger i = 0; i < count; i++) {
        const char *utf8 = args[i].UTF8String;
        argv[i] = strdup(utf8 ? utf8 : "");
        if (!argv[i]) {
            for (NSUInteger j = 0; j < i; j++) {
                free(argv[j]);
            }
            free(argv);
            return -1;
        }
    }

    SDL_SetMainReady();
    int rc = entry((int)count, argv);

    for (NSUInteger i = 0; i < count; i++) {
        free(argv[i]);
    }
    free(argv);

    if (have_cwd) {
        (void)chdir(saved_cwd);
    }
    return rc;
}

int elfhub_ios_run_ai5(NSArray<NSString *> *args)
{
    return run_engine_with_nsargs(ai5_engine_main, args);
}

int elfhub_ios_run_ai6(NSArray<NSString *> *args)
{
    return run_engine_with_nsargs(ai6_engine_main, args);
}

int elfhub_ios_redirect_stdio(const char *log_path, int *saved_stdout_fd, int *saved_stderr_fd)
{
    if (!log_path || !saved_stdout_fd || !saved_stderr_fd) {
        return -1;
    }
    *saved_stdout_fd = -1;
    *saved_stderr_fd = -1;

    fflush(stdout);
    fflush(stderr);

    int log_fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (log_fd < 0) {
        return -1;
    }
    int out_copy = dup(STDOUT_FILENO);
    int err_copy = dup(STDERR_FILENO);
    if (out_copy < 0 || err_copy < 0) {
        if (out_copy >= 0) close(out_copy);
        if (err_copy >= 0) close(err_copy);
        close(log_fd);
        return -1;
    }
    if (dup2(log_fd, STDOUT_FILENO) < 0 || dup2(log_fd, STDERR_FILENO) < 0) {
        dup2(out_copy, STDOUT_FILENO);
        dup2(err_copy, STDERR_FILENO);
        close(out_copy);
        close(err_copy);
        close(log_fd);
        return -1;
    }
    close(log_fd);
    *saved_stdout_fd = out_copy;
    *saved_stderr_fd = err_copy;
    return 0;
}

void elfhub_ios_restore_stdio(int saved_stdout_fd, int saved_stderr_fd)
{
    fflush(stdout);
    fflush(stderr);
    if (saved_stdout_fd >= 0) {
        dup2(saved_stdout_fd, STDOUT_FILENO);
        close(saved_stdout_fd);
    }
    if (saved_stderr_fd >= 0) {
        dup2(saved_stderr_fd, STDERR_FILENO);
        close(saved_stderr_fd);
    }
}
