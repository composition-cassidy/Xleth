#pragma once

// Linux only. D3D11 is DXVK native here, which wants a window-system library before it
// hands out a DXGI factory, even for a program that never opens a window like this one.
// It gets SDL3 on SDL's "offscreen" driver: no display connection, works headless too.

#include <cstdlib>
#include <dlfcn.h>

namespace xleth
{

// Call before CreateDXGIFactory1 / D3D11CreateDevice. Anything the user set wins.
inline void prepareDxvk()
{
    static const bool done = []
    {
        if (std::getenv("DXVK_WSI_DRIVER") == nullptr)
        {
            // Loaded from here because dlopen() searches the library path of the
            // calling binary, and DXVK's own does not contain SDL. DXVK then finds
            // the copy that is already loaded.
            if (void* sdl = ::dlopen("libSDL3.so.0", RTLD_NOW | RTLD_GLOBAL))
            {
                using SetHint = bool (*)(const char*, const char*);
                if (auto setHint = reinterpret_cast<SetHint>(::dlsym(sdl, "SDL_SetHint")))
                    setHint("SDL_VIDEO_DRIVER", "offscreen");
                ::setenv("DXVK_WSI_DRIVER", "SDL3", 0);
            }
        }
        // DXVK shows NVIDIA cards to games as AMD ones. The encoder choice and the
        // hardware tier need the real vendor.
        ::setenv("DXVK_CONFIG", "dxgi.hideNvidiaGpu = False", 0);
        return true;
    }();
    (void)done;
}

} // namespace xleth
