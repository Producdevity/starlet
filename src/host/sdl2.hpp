#pragma once

#include <SDL.h>

#include <string>

namespace starlet::host {

#ifdef STARLET_HOST_LOAD_SDL2

// False, with a reason, when libSDL2 or one of the functions is missing. Later calls repeat the first answer.
bool load_sdl2(std::string& error);

#define STARLET_SDL2_FUNCTIONS(X)                                                                                      \
    X(InitSubSystem)                                                                                                   \
    X(QuitSubSystem) X(GetError) X(OpenAudioDevice) X(CloseAudioDevice) X(PauseAudioDevice) X(GetCurrentAudioDriver)

namespace sdl2 {
#define STARLET_SDL2_DECLARE(name) extern decltype(&::SDL_##name) name;
STARLET_SDL2_FUNCTIONS(STARLET_SDL2_DECLARE)
#undef STARLET_SDL2_DECLARE
}

#ifndef STARLET_SDL2_LOADER
#define SDL_InitSubSystem ::starlet::host::sdl2::InitSubSystem
#define SDL_QuitSubSystem ::starlet::host::sdl2::QuitSubSystem
#define SDL_GetError ::starlet::host::sdl2::GetError
#define SDL_OpenAudioDevice ::starlet::host::sdl2::OpenAudioDevice
#define SDL_CloseAudioDevice ::starlet::host::sdl2::CloseAudioDevice
#define SDL_PauseAudioDevice ::starlet::host::sdl2::PauseAudioDevice
#define SDL_GetCurrentAudioDriver ::starlet::host::sdl2::GetCurrentAudioDriver
#endif

#else

inline bool load_sdl2(std::string&) { return true; }

#endif

}
