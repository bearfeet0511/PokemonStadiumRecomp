// android_launcher_stub.cpp — Android stand-in for recompui_launcher.cpp.
//
// The Android activity writes launcher.cfg before starting the game.

#include "recompui_launcher.h"

#include <cctype>
#include <cstdio>
#include <fstream>

#include <SDL.h>

#include "app_paths.h"

namespace pkmnstadium::recompui {
namespace {

std::string cfg_value(const std::string& key) {
    std::ifstream cfg(exe_dir() / "launcher.cfg");
    std::string line;
    while (std::getline(cfg, line)) {
        if (line.rfind(key + "=", 0) == 0) {
            std::string value = line.substr(key.size() + 1);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.pop_back();
            return value;
        }
    }
    return "";
}

} // namespace

bool run(const char* rom_path_in, char* out_rom, std::size_t out_len) {
    std::snprintf(out_rom, out_len, "%s", rom_path_in != nullptr ? rom_path_in : "");
    return true;
}

// Player 1 is always on. Players 2-4 are plugged in when the launcher gave them
// a Game Boy cart (pN_rom): the game only finds a Transfer Pak on a connected
// controller. They get the next connected gamepad if there is one; otherwise the
// port answers with idle input, as on PC.
PortAssignment port_assignment(int port) {
    PortAssignment assignment;
    if (port < 0 || port > 3) {
        return assignment;
    }
    const bool has_cart = !cfg_value("p" + std::to_string(port + 1) + "_rom").empty();
    if (port != 0 && !has_cart) {
        return assignment;
    }
    assignment.enabled = true;
    SDL_GameControllerUpdate();
    int seen = 0;
    for (int i = 0; i < SDL_NumJoysticks(); ++i) {
        if (!SDL_IsGameController(i)) continue;
        if (seen++ == port) {
            assignment.kind = DeviceKind::Gamepad;
            assignment.gamepad_instance = static_cast<int>(SDL_JoystickGetDeviceInstanceID(i));
            break;
        }
    }
    if (port == 0) {
        assignment.kind = DeviceKind::Gamepad; // even before a pad shows up
    }
    return assignment;
}

bool startup_fullscreen() { return true; }
std::string startup_graphics_api() { return "vulkan"; }

static bool enhanced_graphics() {
    return cfg_value("graphics_profile") == "enhanced";
}

int startup_resolution_multiplier() { return enhanced_graphics() ? 4 : 3; }
int startup_ds_option() { return 1; }
int startup_msaa() { return enhanced_graphics() ? 2 : 0; }
// Off by default, as on PC: launcher.cfg aspect_ratio=widescreen turns it on.
bool startup_widescreen() { return cfg_value("aspect_ratio") == "widescreen"; }
// Experimental, off by default: launcher.cfg framerate=60 adds in-between frames.
int startup_framerate() { return cfg_value("framerate") == "60" ? 60 : 30; }
std::string startup_audio_device() { return ""; }

} // namespace pkmnstadium::recompui
