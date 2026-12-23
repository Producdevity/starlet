// STARLET_TSAN is defined when ThreadSanitizer instruments this build.
#pragma once

#if defined(__SANITIZE_THREAD__)
#define STARLET_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define STARLET_TSAN 1
#endif
#endif
