#pragma once

#if defined(__linux__)
#include <pthread.h>
#endif

namespace starlet::os {

// Linux ignores a name longer than 15 characters.
inline void name_thread(const char* name) {
#if defined(__linux__)
    pthread_setname_np(pthread_self(), name);
#else
    (void)name;
#endif
}

}
