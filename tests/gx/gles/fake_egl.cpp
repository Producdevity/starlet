#include <cstdint>

extern "C" {
void* eglGetCurrentDisplay() {
    static int display;
    return &display;
}
void* eglGetCurrentContext() {
    static int context;
    return &context;
}
unsigned eglQueryContext(void*, void*, std::int32_t, std::int32_t* value) {
    *value = 1;
    return 1;
}
unsigned eglChooseConfig(void*, const std::int32_t*, void** configs, std::int32_t, std::int32_t* count) {
    configs[0] = nullptr;
    *count = 1;
    return 1;
}
void* eglCreateContext(void*, void*, void*, const std::int32_t*) {
    static int context;
    return &context;
}
void* eglCreatePbufferSurface(void*, void*, const std::int32_t*) {
    static int surface;
    return &surface;
}
unsigned eglMakeCurrent(void*, void*, void*, void*) { return 1; }
unsigned eglDestroyContext(void*, void*) { return 1; }
unsigned eglDestroySurface(void*, void*) { return 1; }
const char* eglQueryString(void*, std::int32_t) { return "EGL_KHR_surfaceless_context"; }
}
