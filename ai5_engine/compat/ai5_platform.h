#ifndef AI5_COMPAT_PLATFORM_H
#define AI5_COMPAT_PLATFORM_H

#if defined(__ANDROID__) || defined(ELFHUB_IOS) || defined(__SWITCH__) || defined(ELFHUB_SWITCH)
#ifndef AI5_EMBEDDED
#define AI5_EMBEDDED 1
#endif
#endif

#endif /* AI5_COMPAT_PLATFORM_H */
