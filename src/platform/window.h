// Main window (SDL3): windowed or borderless (ADR-006 / approved baseline).
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "platform/message_text.h"
#include "platform/settings.h"

struct SDL_Window;

namespace ac04::platform {

class Window {
public:
    ~Window();

    // Opens the window on `display` (an SDL_DisplayID; 0 = where the system puts it).
    bool Create(const std::string& title, const PresentationSettings& presentation, std::uint32_t display,
                std::string& error);
    void Destroy();

    void ApplyMode(const PresentationSettings& presentation);
    void SetTitle(const std::string& title);
    // Moves the window to `display` (an SDL_DisplayID), keeping its mode: a fullscreen window
    // leaves fullscreen, moves and fills the new display.
    void MoveToDisplay(std::uint32_t display);
    // The SDL_DisplayID the window is on (0 when unknown).
    std::uint32_t Display() const;

    // Drawable size in pixels (may differ from the window size on high-DPI screens).
    void PixelSize(int& width, int& height) const;
    // Current windowed client size (for saving it in settings).
    void WindowedSize(int& width, int& height) const;

    SDL_Window* Handle() const { return window_; }

private:
    SDL_Window* window_ = nullptr;
    WindowMode mode_ = WindowMode::Windowed;
    bool applied_ = false;
    int applied_width_ = 0, applied_height_ = 0;
};

// A connected monitor: its SDL_DisplayID and the name SDL reports (the value of presentation.monitor).
struct DisplayEntry {
    std::uint32_t id = 0;
    std::string name;
};
std::vector<DisplayEntry> ListDisplays();
// The connected monitor named `name` (presentation.monitor), or 0 when `name` is empty or no
// connected monitor has that name.
std::uint32_t FindDisplay(const std::string& name);
std::uint32_t PrimaryDisplay();

// Modal message box with an OK button. `window` may be null. Used for startup errors.
void ShowErrorBox(const std::string& title, const std::string& text, const Window* window = nullptr);
void ShowErrorBox(const std::string& title, const MessageText& text, const Window* window = nullptr);
void ShowInfoBox(const std::string& title, const std::string& text, const Window* window = nullptr);
// Modal message box with the given buttons, left to right (the first one is the Enter default, the
// last one the Escape default). Returns the index of the button pressed, or -1.
int ShowChoiceBox(const std::string& title, const MessageText& text, const std::vector<std::string>& buttons,
                  bool error, const Window* window = nullptr);
// The system's file picker for one existing file whose extension is `extension` (e.g. "iso").
// Returns the UTF-8 path, or an empty string when cancelled. Blocks while the dialog is open.
std::string ChooseFile(const Window* window, const std::string& filter_name, const std::string& extension);

}  // namespace ac04::platform
