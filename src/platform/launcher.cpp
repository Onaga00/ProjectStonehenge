#include "platform/launcher.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <system_error>
#include <thread>
#include <vector>

#include "platform/log.h"
#include "platform/paths.h"
#include "platform/render/renderer.h"
#include "platform/window.h"

namespace ac04::platform {

LauncherWhen DecideLauncher(const LauncherStartup& startup) {
    if (startup.validation_run || startup.iso_on_command_line) return LauncherWhen::Never;
    if (startup.show_at_startup || startup.shift_held) return LauncherWhen::Always;
    return LauncherWhen::OnFailure;
}

bool ShiftKeyHeld() {
#ifdef _WIN32
    return (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
#else
    return (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
#endif
}

namespace {

// The quick check and the SHA-1 of one image on a worker thread (the same checks as the port did
// before the launcher, main.cpp PrepareDisc).
class DiscCheck {
public:
    enum class Phase { Idle, Quick, Full, Done };

    ~DiscCheck() { Stop(); }

    void Start(const std::filesystem::path& image, const std::filesystem::path& cache_file, bool force,
               bool allow_unverified) {
        Stop();
        cancel_ = false;
        percent_ = 0;
        phase_ = Phase::Quick;
        result_ = IsoCheck{};
        image_.reset();
        unverified_ = false;
        worker_ = std::thread([this, image, cache_file, force, allow_unverified] {
            auto disc = std::make_unique<IsoImage>();
            IsoCheck check = disc->OpenAndQuickCheck(image);
            bool unverified = false;
            if (check.result == IsoCheckResult::WrongImage && allow_unverified) {
                AC04_LOG_WARN("iso", "not the supported image (%s); continuing (--allow-unverified-iso)",
                              check.detail.c_str());
                unverified = true;
            } else if (check.result == IsoCheckResult::Ok) {
                AC04_LOG_INFO("iso", "image: %s (volume '%s')", PathToUtf8(image).c_str(),
                              disc->Iso().Volume().volume_id.c_str());
                phase_ = Phase::Full;
                check = disc->FullCheck(cache_file, force, [this](double p) { percent_ = static_cast<int>(p * 100.0); },
                                        cancel_);
                if (check.result == IsoCheckResult::HashMismatch && allow_unverified) {
                    AC04_LOG_WARN("iso", "checksum mismatch (%s); continuing (--allow-unverified-iso)",
                                  check.detail.c_str());
                    unverified = true;
                } else if (check.result == IsoCheckResult::Ok) {
                    AC04_LOG_INFO("iso", "verified: SHA-1 %s (%s)", check.found_sha1.c_str(),
                                  check.from_cache ? "cached result" : "computed now");
                } else if (check.result == IsoCheckResult::Cancelled) {
                    AC04_LOG_INFO("iso", "verification cancelled by the user");
                }
            }
            if (check.result != IsoCheckResult::Ok && check.result != IsoCheckResult::Cancelled && !unverified)
                AC04_LOG_WARN("iso", "%s", FormatMessageText(DescribeIsoProblem(check, image, {}, "Browse")).c_str());
            result_ = check;
            unverified_ = unverified;
            image_ = std::move(disc);
            phase_ = Phase::Done;
        });
    }

    // Cancels a running check and waits for it.
    void Stop() {
        cancel_ = true;
        if (worker_.joinable()) worker_.join();
    }
    void Cancel() { cancel_ = true; }

    Phase CurrentPhase() const { return phase_; }
    int Percent() const { return percent_; }
    // Valid once the phase is Done.
    const IsoCheck& Result() const { return result_; }
    bool Unverified() const { return unverified_; }
    bool Passed() const { return phase_ == Phase::Done && (result_.result == IsoCheckResult::Ok || unverified_); }
    std::unique_ptr<IsoImage> TakeImage() {
        Stop();
        return std::move(image_);
    }

    // OnFailure: a check that already ran (and failed) before the launcher opened.
    void SetFinished(const IsoCheck& check) {
        Stop();
        result_ = check;
        unverified_ = false;
        image_.reset();
        phase_ = Phase::Done;
    }

private:
    std::thread worker_;
    std::atomic<bool> cancel_{false};
    std::atomic<int> percent_{0};
    std::atomic<Phase> phase_{Phase::Idle};
    IsoCheck result_;  // written by the worker before phase_ becomes Done
    bool unverified_ = false;
    std::unique_ptr<IsoImage> image_;
};

// Opens a folder or a file in the system's file browser / default program.
void OpenInSystem(const std::filesystem::path& path) {
    std::string url = "file://";
    std::string p = path.generic_u8string();
    if (p.empty() || p[0] != '/') url += '/';
    static const char* kHex = "0123456789ABCDEF";
    for (unsigned char c : p) {
        if (std::isalnum(c) || c == '/' || c == ':' || c == '-' || c == '_' || c == '.' || c == '~') {
            url += static_cast<char>(c);
        } else {
            url += '%';
            url += kHex[c >> 4];
            url += kHex[c & 15];
        }
    }
    if (!SDL_OpenURL(url.c_str()))
        AC04_LOG_WARN("launcher", "cannot open %s: %s", PathToUtf8(path).c_str(), SDL_GetError());
}

void CheckVk(VkResult r) {
    if (r != VK_SUCCESS) log::WriteOnce("launcher:vk", log::Level::Error, "launcher", "ImGui Vulkan error %d", r);
}

// UI scale from the window height: 1 up to 900 pixels, then in quarter steps (1440p: 1.5, 4K: 2.25).
float UiScale(SDL_Window* window) {
    int w = 0, h = 0;
    if (window == nullptr || !SDL_GetWindowSizeInPixels(window, &w, &h) || h <= 0) return 1.0f;
    return std::max(1.0f, std::floor(static_cast<float>(h) / 960.0f * 4.0f) / 4.0f);
}

// The square look of the debug overlay (port-features.md §8.2), opaque, with a larger font.
void ApplyStyle(float scale) {
    ImGui::GetStyle() = ImGuiStyle();
    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0.0f;
    s.ChildRounding = 0.0f;
    s.FrameRounding = 0.0f;
    s.PopupRounding = 0.0f;
    s.ScrollbarRounding = 0.0f;
    s.GrabRounding = 0.0f;
    s.TabRounding = 0.0f;
    s.WindowBorderSize = 1.0f;
    s.FrameBorderSize = 1.0f;
    s.Colors[ImGuiCol_WindowBg].w = 1.0f;
    s.WindowPadding = ImVec2(20.0f, 18.0f);
    s.FramePadding = ImVec2(10.0f, 6.0f);
    s.ItemSpacing = ImVec2(10.0f, 8.0f);
    s.FontSizeBase = 17.0f;
    s.ScaleAllSizes(scale);
    s.FontScaleDpi = scale;
}

const ImVec4 kOk(0.45f, 0.82f, 0.45f, 1.0f);
const ImVec4 kWarn(0.95f, 0.75f, 0.30f, 1.0f);
const ImVec4 kError(1.0f, 0.45f, 0.40f, 1.0f);

void SectionLabel(const char* text) {
    ImGui::Spacing();
    ImGui::TextDisabled("%s", text);
}

class Launcher {
public:
    Launcher(Window& window, render::Renderer& renderer, const Paths& paths, const Settings& start,
             LauncherOptions options)
        : window_(window), renderer_(renderer), paths_(paths), values_(start), options_(std::move(options)) {}

    LauncherResult Run();

private:
    bool InitImGui(std::string& error);
    void ShutdownImGui();
    void StartCheck();
    void BuildFrame();
    void DrawDisc();
    void DrawDisplay();
    void DrawFolders();
    void DrawButtons();
    void Browse();
    void Play();

    Window& window_;
    render::Renderer& renderer_;
    const Paths& paths_;
    Settings values_;
    LauncherOptions options_;

    DiscCheck check_;
    std::vector<DisplayEntry> displays_;
    bool imgui_ = false;
    void* last_render_pass_ = nullptr;
    float scale_ = 1.0f;
    bool quit_ = false;
    bool play_ = false;
    bool play_when_ready_ = false;  // Play pressed while the check was still running
    int attention_frames_ = 0;      // Play pressed with an image that failed: highlight the status
};

bool Launcher::InitImGui(std::string& error) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // nothing written next to the executable or the working directory
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.Fonts->AddFontDefaultVector();  // scalable, stays sharp at the UI scale
    scale_ = UiScale(window_.Handle());
    ApplyStyle(scale_);
    if (!ImGui_ImplSDL3_InitForVulkan(window_.Handle())) {
        error = "ImGui SDL3 backend failed";
        ImGui::DestroyContext();
        return false;
    }
    render::VkContext& vk = renderer_.Context();
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = VK_API_VERSION_1_2;
    info.Instance = vk.instance;
    info.PhysicalDevice = vk.physical_device;
    info.Device = vk.device;
    info.QueueFamily = vk.queue_family;
    info.Queue = vk.queue;
    info.DescriptorPoolSize = 16;
    info.MinImageCount = 2;
    info.ImageCount = std::max<uint32_t>(2, renderer_.SwapchainImageCount());
    info.PipelineInfoMain.RenderPass = renderer_.OutputRenderPass();
    info.PipelineInfoMain.Subpass = 0;
    info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    info.CheckVkResultFn = CheckVk;
    if (!ImGui_ImplVulkan_Init(&info)) {
        error = "ImGui Vulkan backend failed";
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        return false;
    }
    last_render_pass_ = renderer_.OutputRenderPass();
    renderer_.SetOverlayHook([](VkCommandBuffer cmd) {
        if (ImDrawData* d = ImGui::GetDrawData()) ImGui_ImplVulkan_RenderDrawData(d, cmd);
    });
    imgui_ = true;
    return true;
}

void Launcher::ShutdownImGui() {
    if (!imgui_) return;
    vkDeviceWaitIdle(renderer_.Context().device);
    renderer_.SetOverlayHook(nullptr);
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    imgui_ = false;
}

void Launcher::StartCheck() {
    play_when_ready_ = false;
    check_.Start(PathFromUtf8(values_.paths.iso), paths_.user_data / "iso_cache.json", options_.force_verify,
                 options_.allow_unverified);
}

void Launcher::Browse() {
    const std::string chosen = ChooseFile(&window_, "PlayStation 2 disc image (*.iso)", "iso");
    if (chosen.empty()) return;
    AC04_LOG_INFO("iso", "disc image chosen: %s", chosen.c_str());
    values_.paths.iso = chosen;
    if (options_.save_iso_path) options_.save_iso_path(chosen);
    StartCheck();
}

void Launcher::Play() {
    if (check_.Passed()) {
        play_ = true;
        return;
    }
    if (check_.CurrentPhase() != DiscCheck::Phase::Done) {
        play_when_ready_ = true;  // starts as soon as the check passes
        return;
    }
    attention_frames_ = 90;  // the status says what is wrong
}

void Launcher::DrawDisc() {
    SectionLabel("Disc image");
    ImGui::BeginChild("disc", ImVec2(0, 0),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
    const float browse_w = ImGui::CalcTextSize("Browse").x + ImGui::GetStyle().FramePadding.x * 2.0f;
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;  // right edge, window coordinates
    const float text_w = ImGui::GetContentRegionAvail().x - browse_w - ImGui::GetStyle().ItemSpacing.x;
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + text_w);
    ImGui::TextUnformatted(values_.paths.iso.empty() ? "No disc image selected" : values_.paths.iso.c_str());
    ImGui::PopTextWrapPos();
    ImGui::TextDisabled("Ace Combat 04: Shattered Skies (NTSC-U, SLUS-20152)");
    ImGui::EndGroup();
    ImGui::SameLine(right - browse_w);
    if (ImGui::Button("Browse")) Browse();

    ImGui::Separator();
    const DiscCheck::Phase phase = check_.CurrentPhase();
    if (phase == DiscCheck::Phase::Quick || phase == DiscCheck::Phase::Idle) {
        ImGui::TextUnformatted("Reading the disc image...");
    } else if (phase == DiscCheck::Phase::Full) {
        const int percent = check_.Percent();
        ImGui::Text("Verifying the disc image: %d%%", percent);
        const float cancel_w = ImGui::CalcTextSize("Cancel").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::ProgressBar(static_cast<float>(percent) / 100.0f,
                           ImVec2(ImGui::GetContentRegionAvail().x - cancel_w - ImGui::GetStyle().ItemSpacing.x, 0.0f),
                           "");
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) check_.Cancel();
        if (play_when_ready_) ImGui::TextDisabled("The game starts when the check is done.");
    } else {
        const IsoCheck& r = check_.Result();
        if (check_.Unverified()) {
            ImGui::TextColored(kWarn, "Not verified");
            ImGui::SameLine();
            ImGui::TextDisabled("(--allow-unverified-iso: %s)", r.detail.c_str());
        } else if (r.result == IsoCheckResult::Ok) {
            ImGui::TextColored(kOk, "Verified");
            ImGui::SameLine();
            ImGui::TextDisabled("%s", r.from_cache ? "SHA-1 matches the original disc (cached result)"
                                                   : "SHA-1 matches the original disc");
        } else if (r.result == IsoCheckResult::Cancelled) {
            ImGui::TextColored(kWarn, "Check cancelled");
            ImGui::SameLine();
            if (ImGui::SmallButton("Check again")) StartCheck();
        } else {
            const bool flash = attention_frames_ > 0 && (attention_frames_ / 15) % 2 == 0;
            const MessageText m =
                DescribeIsoProblem(r, PathFromUtf8(values_.paths.iso), paths_.settings_file, "Browse");
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(flash ? ImVec4(1, 1, 1, 1) : kError, "%s", m.headline.c_str());
            if (!m.explanation.empty()) ImGui::TextUnformatted(m.explanation.c_str());
            int n = 1;
            for (const std::string& step : m.steps) {
                // The launcher has no command line to point at: those steps are for the message box.
                if (step.rfind("Or start the port with", 0) == 0) continue;
                ImGui::Text("%d. %s", n++, step.c_str());
            }
            for (const auto& d : m.details)
                if (d.first == "Found" || d.first == "Checksum") ImGui::TextDisabled("%s: %s", d.first.c_str(), d.second.c_str());
            ImGui::PopTextWrapPos();
        }
    }
    ImGui::EndChild();
}

void Launcher::DrawDisplay() {
    SectionLabel("Display");
    // Three columns (labels, then lists) so the labels and the lists line up.
    if (!ImGui::BeginTable("display", 3, ImGuiTableFlags_SizingStretchSame)) return;
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted("Monitor");
    ImGui::TableNextColumn();
    ImGui::TextUnformatted("Window");
    ImGui::TableNextColumn();
    ImGui::TextUnformatted("Internal resolution");
    ImGui::TableNextRow();

    // Monitor: "Primary display" (empty value) or a connected monitor by name; a saved monitor that
    // is not connected stays listed, so the value is kept (§11.4).
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
    const std::string& current = values_.presentation.monitor;
    bool connected = current.empty();
    for (const DisplayEntry& d : displays_) connected = connected || d.name == current;
    const std::string preview = current.empty() ? "Primary display" : connected ? current : current + " (not connected)";
    if (ImGui::BeginCombo("##monitor", preview.c_str())) {
        if (ImGui::Selectable("Primary display", current.empty())) {
            values_.presentation.monitor.clear();
            window_.MoveToDisplay(PrimaryDisplay());
        }
        for (const DisplayEntry& d : displays_) {
            const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(d.id);
            char label[256];
            std::snprintf(label, sizeof(label), "%s  %dx%d, %d Hz##%u", d.name.c_str(), mode ? mode->w : 0,
                          mode ? mode->h : 0, mode ? static_cast<int>(std::lround(mode->refresh_rate)) : 0, d.id);
            if (ImGui::Selectable(label, d.name == current)) {
                values_.presentation.monitor = d.name;
                window_.MoveToDisplay(d.id);
            }
        }
        ImGui::EndCombo();
    }

    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
    int mode = values_.presentation.window_mode == WindowMode::Fullscreen ? 0 : 1;
    if (ImGui::Combo("##window", &mode, "Fullscreen\0Windowed\0")) {
        values_.presentation.window_mode = mode == 0 ? WindowMode::Fullscreen : WindowMode::Windowed;
        window_.ApplyMode(values_.presentation);
    }

    // Internal scale: applied when the game starts (the launcher has no game image to scale).
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
    const SDL_DisplayMode* desk = SDL_GetDesktopDisplayMode(window_.Display());
    const int suggested = DefaultInternalScale(desk ? desk->h : 0);
    char preview_scale[64];
    std::snprintf(preview_scale, sizeof(preview_scale), "%dx (%d lines)", values_.presentation.internal_scale,
                  448 * values_.presentation.internal_scale);
    if (ImGui::BeginCombo("##scale", preview_scale)) {
        for (int n = 1; n <= kMaxInternalScale; ++n) {
            char label[64];
            std::snprintf(label, sizeof(label), "%dx (%d lines)%s", n, 448 * n, n == suggested ? "  suggested" : "");
            if (ImGui::Selectable(label, n == values_.presentation.internal_scale))
                values_.presentation.internal_scale = n;
        }
        ImGui::EndCombo();
    }
    ImGui::EndTable();
    ImGui::TextDisabled("More options are on SCREEN SETTINGS > GRAPHICS in the game.");
}

void Launcher::DrawFolders() {
    SectionLabel("Folders");
    if (ImGui::Button("Saves")) OpenInSystem(paths_.saves);
    ImGui::SameLine();
    std::error_code ec;
    if (ImGui::Button("controls.ini")) {
        // Written with the defaults when the game starts for the first time; until then the folder.
        OpenInSystem(std::filesystem::exists(paths_.controls_file, ec) ? paths_.controls_file : paths_.user_data);
    }
    ImGui::SameLine();
    if (ImGui::Button("Last log")) OpenInSystem(log::FilePath());
}

void Launcher::DrawButtons() {
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;  // right edge, window coordinates
    bool skip = !values_.launcher.show_at_startup;
    if (ImGui::Checkbox("Skip this window next time", &skip)) values_.launcher.show_at_startup = !skip;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Hold Shift while the port starts to see it again.\nIt also opens when the disc image check fails.");
    const ImGuiStyle& s = ImGui::GetStyle();
    const float quit_w = ImGui::CalcTextSize("Quit").x + s.FramePadding.x * 2.0f;
    const float play_w = std::max(ImGui::CalcTextSize("Play").x + s.FramePadding.x * 2.0f, 110.0f * scale_);
    ImGui::SameLine(right - quit_w - play_w - s.ItemSpacing.x);
    if (ImGui::Button("Quit")) quit_ = true;
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.45f, 0.80f, 1.0f));
    if (ImGui::Button("Play", ImVec2(play_w, 0.0f))) Play();
    ImGui::PopStyleColor();
    ImGui::SetItemDefaultFocus();  // Enter, Space or the pad's A button plays
}

void Launcher::BuildFrame() {
    if (renderer_.OutputRenderPass() != last_render_pass_) {
        ImGui_ImplVulkan_PipelineInfo pi{};
        pi.RenderPass = renderer_.OutputRenderPass();
        pi.Subpass = 0;
        pi.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
        ImGui_ImplVulkan_CreateMainPipeline(&pi);
        last_render_pass_ = renderer_.OutputRenderPass();
    }
    const float scale = UiScale(window_.Handle());
    if (scale != scale_) {
        scale_ = scale;
        ApplyStyle(scale_);
    }
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    // A plain background over the whole window: the renderer's idle picture (the test pattern)
    // stays hidden until the game draws.
    ImGui::GetBackgroundDrawList()->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
                                                  IM_COL32(14, 16, 20, 255));
    const float width = std::min(vp->WorkSize.x - 24.0f * scale_, 680.0f * scale_);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, vp->WorkSize.y - 24.0f * scale_));
    ImGui::Begin(options_.title.c_str(), nullptr,
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
    DrawDisc();
    DrawDisplay();
    DrawFolders();
    DrawButtons();
    ImGui::End();

    // Escape quits, unless a combo box is open (Escape closes it).
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
        quit_ = true;
    ImGui::Render();
}

LauncherResult Launcher::Run() {
    LauncherResult result;
    std::string error;
    if (!InitImGui(error)) {
        AC04_LOG_ERROR("launcher", "launcher unavailable: %s", error.c_str());
        result.unavailable = true;
        result.values = values_;
        return result;  // the caller falls back to the message box
    }
    AC04_LOG_INFO("launcher", "shown%s", options_.failed_check ? " (disc image check failed)" : "");
    displays_ = ListDisplays();
    if (options_.failed_check) check_.SetFinished(*options_.failed_check);
    else StartCheck();

    while (!quit_ && !play_) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL3_ProcessEvent(&event);
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) quit_ = true;
            if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) renderer_.OnWindowResized();
            if (event.type == SDL_EVENT_DISPLAY_ADDED || event.type == SDL_EVENT_DISPLAY_REMOVED) displays_ = ListDisplays();
        }
        if (play_when_ready_ && check_.CurrentPhase() == DiscCheck::Phase::Done) {
            play_when_ready_ = false;
            Play();
        }
        if (attention_frames_ > 0) --attention_frames_;
        BuildFrame();
        renderer_.DrawFrame();
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    ShutdownImGui();
    AC04_LOG_INFO("launcher", "%s", play_ ? "play" : "quit");
    result.play = play_;
    result.unverified = check_.Unverified();
    if (play_) result.image = check_.TakeImage();
    else check_.Stop();
    result.values = values_;
    return result;
}

}  // namespace

LauncherResult RunLauncher(Window& window, render::Renderer& renderer, const Paths& paths, const Settings& start,
                           LauncherOptions options) {
    Launcher launcher(window, renderer, paths, start, std::move(options));
    return launcher.Run();
}

}  // namespace ac04::platform
