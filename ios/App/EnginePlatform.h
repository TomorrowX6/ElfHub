#ifndef ELFHUB_IOS_ENGINE_PLATFORM_H
#define ELFHUB_IOS_ENGINE_PLATFORM_H

#ifndef ELFHUB_IOS
#define ELFHUB_IOS 1
#endif

#include <stdbool.h>
#include "elfhub_platform.h"

#ifdef __OBJC__
#import <Foundation/Foundation.h>
@class UIWindow;

NS_ASSUME_NONNULL_BEGIN

typedef void (^ElfHubRuntimeAttachBlock)(UIWindow *window);
typedef void (^ElfHubRuntimeTickBlock)(void);
typedef void (^ElfHubRuntimeStateBlock)(int skipActive, int autoActive, int speed, int moviePlaying);
typedef void (^ElfHubRuntimeDetachBlock)(void);

void elfhub_ios_set_runtime_callbacks(
    ElfHubRuntimeAttachBlock _Nullable attach,
    ElfHubRuntimeTickBlock _Nullable tick,
    ElfHubRuntimeStateBlock _Nullable state,
    ElfHubRuntimeDetachBlock _Nullable detach);

int elfhub_ios_run_ai5(NSArray<NSString *> *args);
int elfhub_ios_run_ai6(NSArray<NSString *> *args);

NS_ASSUME_NONNULL_END
#endif

#ifdef __cplusplus
extern "C" {
#endif

void elfhub_ios_begin_game(void);
void elfhub_ios_end_game(void);

int elfhub_ios_redirect_stdio(const char * _Nullable log_path, int * _Nullable saved_stdout_fd, int * _Nullable saved_stderr_fd);
void elfhub_ios_restore_stdio(int saved_stdout_fd, int saved_stderr_fd);

void ai6_audio_set_user_bus(int bus, float linear_gain, int muted);
void ai6_audio_get_user_bus(int bus, float * _Nullable gain_out, int * _Nullable muted_out);
void mixer_set_user_bus(int bus, float linear_gain, int muted);
void mixer_get_user_bus(int bus, float * _Nullable gain_out, int * _Nullable muted_out);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_IOS_ENGINE_PLATFORM_H */
