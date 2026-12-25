// STARLET_TSAN and STARLET_ASAN are defined when ThreadSanitizer or AddressSanitizer instruments this build.
#pragma once

#if defined(__SANITIZE_THREAD__)
#define STARLET_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define STARLET_TSAN 1
#endif
#endif

#if defined(__SANITIZE_ADDRESS__)
#define STARLET_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define STARLET_ASAN 1
#endif
#endif
