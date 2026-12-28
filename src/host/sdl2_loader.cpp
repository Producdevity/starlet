#define STARLET_SDL2_LOADER
#include "sdl2.hpp"

#include <dlfcn.h>

namespace starlet::host {

namespace sdl2 {
#define STARLET_SDL2_DEFINE(name) decltype(&::SDL_##name) name = nullptr;
STARLET_SDL2_FUNCTIONS(STARLET_SDL2_DEFINE)
#undef STARLET_SDL2_DEFINE
}

namespace {

std::string resolve() {
    void* library = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        const char* reason = dlerror();
        return reason ? reason : "libSDL2-2.0.so.0 does not load";
    }
#define STARLET_SDL2_RESOLVE(name)                                                                                     \
    sdl2::name = reinterpret_cast<decltype(sdl2::name)>(dlsym(library, "SDL_" #name));                                 \
    if (!sdl2::name) return "libSDL2-2.0.so.0 has no SDL_" #name;
    STARLET_SDL2_FUNCTIONS(STARLET_SDL2_RESOLVE)
#undef STARLET_SDL2_RESOLVE
    return {};
}

}

bool load_sdl2(std::string& error) {
    static const std::string reason = resolve();
    error = reason;
    return reason.empty();
}

}
