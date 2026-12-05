// Launcher (port baseline, docs/port/port-features.md §11): a small window before the game starts.
// Disc image path with Browse, the check status (quick check, then the SHA-1 with a progress bar and
// Cancel), three display options (monitor, window mode, internal scale: the same values as the
// GRAPHICS page), buttons that open the saves folder, controls.ini and the last log, and Quit / Play.
//
// Runs before the game thread, the render thread and the guest exist, with its own Dear ImGui
// context (destroyed before the game starts; the debug overlay keeps its own). No game logic.
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "platform/iso_image.h"
#include "platform/settings.h"

namespace ac04::render {
class Renderer;
}

namespace ac04::platform {

class Window;
struct Paths;

// When the launcher appears (§11.3).
enum class LauncherWhen {
    Never,      // validation runs and --iso: today's message box on a failed check
    Always,     // launcher.show_at_startup, or Shift held while the port starts
    OnFailure,  // only when the disc image check fails
};

struct LauncherStartup {
    bool show_at_startup = true;       // launcher.show_at_startup
    bool shift_held = false;           // Shift held while the port starts
    bool iso_on_command_line = false;  // --iso
    bool validation_run = false;       // pad script, input log, PCSX2 recording, --memcard, --no-memcard
};

LauncherWhen DecideLauncher(const LauncherStartup& startup);

// Shift is held now (read from the OS: SDL knows the keyboard state only from window events).
bool ShiftKeyHeld();

struct LauncherOptions {
    std::string title;              // the launcher window's title (name and version)
    bool force_verify = false;      // --verify-iso: ignore the SHA-1 cache
    bool allow_unverified = false;  // --allow-unverified-iso
    // OnFailure: the check that failed, shown at once instead of checking again.
    std::optional<IsoCheck> failed_check;
    // Saves a newly chosen disc image path to settings.json at once (as the message box did).
    std::function<void(const std::string&)> save_iso_path;
};

struct LauncherResult {
    bool unavailable = false;         // the launcher could not start (logged): use the message box
    bool play = false;                // false: Quit or the window was closed
    std::unique_ptr<IsoImage> image;  // the checked image (play)
    bool unverified = false;          // accepted under --allow-unverified-iso
    // `start` with the launcher's changes: paths.iso, presentation.monitor, window_mode,
    // internal_scale and launcher.show_at_startup.
    Settings values;
};

// Shows the launcher until the player presses Play (with an image that passed the checks) or quits.
// `start` holds the settings in effect; the window and the renderer exist, the render thread not yet.
LauncherResult RunLauncher(Window& window, render::Renderer& renderer, const Paths& paths, const Settings& start,
                           LauncherOptions options);

}  // namespace ac04::platform
