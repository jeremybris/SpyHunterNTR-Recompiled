// Linux host: the SDL window and its event loop, messages, the command line, crash logging. Stands in for main.cpp,
// splash.cpp, handover.cpp and system_info.cpp; the game is described by app::kGame.
#include <signal.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <future>
#include <string_view>
#include <thread>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <imgui.h>
#include <backends/imgui_impl_sdl3.h>

#include "app/app.h"
#include "app/panel.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "gpu/capture.h"
#include "image_symbols.h"
#include "kernel/kernel.h"
#include "xdk/sound_capture.h"

namespace app {

namespace {

SDL_Window* g_window = nullptr;
std::vector<std::string> g_args;
uint32_t g_apply_event = 0;  // user events: apply the display settings, show the window
uint32_t g_open_event = 0;
uint32_t g_cursor_event = 0;
// read by the renderer's and the game's threads, written by the window thread
std::atomic<uint32_t> g_pixels_w{0}, g_pixels_h{0};
std::atomic<uint32_t> g_desktop_w{1280}, g_desktop_h{720};
std::atomic<uint32_t> g_refresh{0};
std::atomic<uintptr_t> g_display{0};
std::atomic<bool> g_focus{false}, g_focus_seen{false};

struct Display {
    SDL_DisplayID id;
    Monitor monitor;
    std::vector<Mode> modes;  // smallest first
};
std::mutex g_displays_lock;
std::vector<Display> g_displays;  // under g_displays_lock
std::string g_placed;             // the monitor setting the window was last placed by. Window thread

std::string Utf8(const wchar_t* text) { return std::filesystem::path(text).string(); }

Mode Pixels(const SDL_DisplayMode& m) {
    float density = m.pixel_density > 0 ? m.pixel_density : 1.0f;
    return {uint32_t(float(m.w) * density + 0.5f), uint32_t(float(m.h) * density + 0.5f)};
}

// every connected display, for the MONITOR and RESOLUTION settings. Window thread
void ReadDisplays() {
    std::vector<Display> list;
    int count = 0;
    SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    SDL_DisplayID* ids = SDL_GetDisplays(&count);
    for (int i = 0; ids && i < count; i++) {
        Display d{ids[i], {}, {}};
        const char* name = SDL_GetDisplayName(ids[i]);
        d.monitor.device = name && *name ? name : "display";
        // two displays of one model
        auto taken = [&](const Display& o) { return o.monitor.device == d.monitor.device; };
        if (std::any_of(list.begin(), list.end(), taken)) d.monitor.device += " #" + std::to_string(i + 1);
        d.monitor.number = i + 1;
        d.monitor.primary = ids[i] == primary;
        const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(ids[i]);
        d.monitor.desktop = desktop ? Pixels(*desktop) : Mode{1280, 720};
        int modes = 0;
        SDL_DisplayMode** all = SDL_GetFullscreenDisplayModes(ids[i], &modes);
        auto add = [&](const Mode& m) {
            auto same = [&](const Mode& o) { return o.width == m.width && o.height == m.height; };
            if (m.width >= 640 && std::none_of(d.modes.begin(), d.modes.end(), same)) d.modes.push_back(m);
        };
        for (int k = 0; all && k < modes; k++) add(Pixels(*all[k]));
        SDL_free(all);
        add(d.monitor.desktop);
        std::sort(d.modes.begin(), d.modes.end(), [](const Mode& a, const Mode& b) {
            return a.width != b.width ? a.width < b.width : a.height < b.height;
        });
        list.push_back(std::move(d));
    }
    SDL_free(ids);
    std::lock_guard lock(g_displays_lock);
    g_displays = std::move(list);
}

// the window's display: its desktop size in pixels and refresh rate. Window thread
void ReadDisplay() {
    ReadDisplays();
    SDL_DisplayID display = g_window ? SDL_GetDisplayForWindow(g_window) : SDL_GetPrimaryDisplay();
    if (!display) display = SDL_GetPrimaryDisplay();
    g_display = display;
    if (const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(display)) {
        g_desktop_w = Pixels(*mode).width;
        g_desktop_h = Pixels(*mode).height;
    }
    const SDL_DisplayMode* current = SDL_GetCurrentDisplayMode(display);
    g_refresh = current && current->refresh_rate > 1 ? uint32_t(current->refresh_rate + 0.5f) : 0;
}

void ReadWindow() {
    int w = 0, h = 0;
    bool hidden = (SDL_GetWindowFlags(g_window) & SDL_WINDOW_MINIMIZED) != 0;
    if (!hidden) SDL_GetWindowSizeInPixels(g_window, &w, &h);
    g_pixels_w = uint32_t(std::max(w, 0));
    g_pixels_h = uint32_t(std::max(h, 0));
    g_focus = !hidden && (SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS) != 0;
    if (g_focus) g_focus_seen = true;
}

// only when the setting changed, so a window moved to another display stays there. Window thread
void FollowMonitorSetting() {
    std::string monitor;
    {
        std::lock_guard lock(UiLock());
        monitor = Get().monitor;
    }
    if (monitor == g_placed) return;
    g_placed = monitor;
    SDL_DisplayID display = SDL_DisplayID(reinterpret_cast<uintptr_t>(FindMonitor(monitor)));
    SDL_SetWindowFullscreen(g_window, false);
    SDL_SyncWindow(g_window);
    SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED_DISPLAY(display), SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    SDL_SyncWindow(g_window);
    ReadDisplay();
}

void ShowRightCursor();

// window thread only
void ApplyNow() {
    const Settings& s = Get();
    ReadDisplay();
    FollowMonitorSetting();
    SDL_DisplayID display = SDL_DisplayID(g_display.load());
    if (s.display_mode == DisplayMode::Windowed) {
        SDL_SetWindowFullscreen(g_window, false);
        SDL_SetWindowBordered(g_window, true);
        Mode out = Output();
        float density = SDL_GetWindowPixelDensity(g_window);
        if (density <= 0) density = 1.0f;
        SDL_SetWindowSize(g_window, int(float(out.width) / density), int(float(out.height) / density));
        SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED_DISPLAY(display), SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    } else {
        // borderless is the desktop's mode; fullscreen with a resolution asks the display for that mode
        SDL_DisplayMode mode{};
        bool exclusive = s.display_mode == DisplayMode::Fullscreen && s.width && s.height &&
                         (s.width != g_desktop_w || s.height != g_desktop_h) &&
                         SDL_GetClosestFullscreenDisplayMode(display, int(s.width), int(s.height), 0.0f, true, &mode);
        SDL_SetWindowFullscreenMode(g_window, exclusive ? &mode : nullptr);
        SDL_SetWindowFullscreen(g_window, true);
    }
    SDL_SyncWindow(g_window);
    ReadWindow();
    ShowRightCursor();
}

// local change (SpyHunter port), as in main.cpp: no mouse cursor over the game in either fullscreen mode, except for the
// settings panel. Window thread only
void ShowRightCursor() {
    if (Get().display_mode != DisplayMode::Windowed && !panel::IsOpen() && g_focus) SDL_HideCursor();
    else SDL_ShowCursor();
}

void DumpThreads() {
    // still set from the last F3: the title presents nothing, so no frame will take its state
    if (gpu::g_capture.exchange(true)) kernel::WriteState(gpu::CaptureFolder("hang_"));
    for (auto& t : kernel::Threads()) {
        if (!t->ctx) continue;
        LOGR("thread %X", t->id);
        kernel::LogGuestStack(*t->ctx, 32);
    }
}

// a fault: the guest's registers and return addresses go to the log, then the system's own handling runs (a core
// dump where the system keeps them)
void OnCrash(int sig, siginfo_t* info, void*) {
    static std::atomic<bool> entered{false};
    if (!entered.exchange(true)) {
        kernel::Thread* t = kernel::Current();
        LOGE("signal %d (%s) at address %p", sig, strsignal(sig), info ? info->si_addr : nullptr);
        if (t && t->ctx) {
            uint64_t va = info ? uint64_t(reinterpret_cast<uintptr_t>(info->si_addr)) : 0;
            uint64_t g = uint64_t(reinterpret_cast<uintptr_t>(kernel::g_base));
            LOGE("  on guest thread %X, guest address %08llX", t->id, (unsigned long long)(va - g));
            kernel::LogGuestStack(*t->ctx, 256);
        }
        logx::Flush();
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

void PushEvent(uint32_t type, int code, void* data = nullptr) {
    SDL_Event e{};
    e.type = type;
    e.user.code = code;
    e.user.data1 = data;
    SDL_PushEvent(&e);
}

}  // namespace

std::filesystem::path ExeDir() {
    static const std::filesystem::path dir = [] {
        std::error_code ec;
        std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
        return ec ? std::filesystem::current_path() : exe.parent_path();
    }();
    return dir;
}

std::vector<std::string> Arguments() { return g_args; }

std::wstring Arg(const wchar_t* name) {
    std::string flag = Utf8(name);
    for (size_t i = 0; i < g_args.size(); i++) {
        const std::string& arg = g_args[i];
        if (!arg.starts_with(flag)) continue;
        if (arg.size() > flag.size() && arg[flag.size()] == '=') return std::filesystem::path(arg.substr(flag.size() + 1)).wstring();
        if (arg.size() == flag.size() && i + 1 < g_args.size()) return std::filesystem::path(g_args[i + 1]).wstring();
    }
    return {};
}

bool Flag(const wchar_t* name) { return std::find(g_args.begin(), g_args.end(), Utf8(name)) != g_args.end(); }

std::filesystem::path ArgPath(const std::wstring& given) {
    std::error_code ec;
    return given.empty() ? std::filesystem::path() : std::filesystem::absolute(given, ec);
}

namespace {

// empty when the game writes beside the executable
const std::filesystem::path& MovedData() {
    static const std::filesystem::path dir = [] {
        std::filesystem::path p = Arg(L"--data");
        if (p.empty())
            if (const char* env = std::getenv("RECOMPLAUNCHER_DATA"); env && *env) p = env;
        if (p.empty()) return p;
        std::error_code ec;
        p = std::filesystem::absolute(p, ec);
        std::filesystem::create_directories(p, ec);
        return p;
    }();
    return dir;
}

}  // namespace

bool DataMoved() { return !MovedData().empty(); }
std::filesystem::path DataDir() { return DataMoved() ? MovedData() : ExeDir(); }
std::filesystem::path CacheDir() { return DataMoved() ? MovedData() / "cache" : ExeDir(); }

void Print(const std::wstring& line) {
    std::fputs((Utf8(line.c_str()) + "\n").c_str(), stdout);
    std::fflush(stdout);
}

void Tell(const wchar_t* text) {
    std::string utf8 = Utf8(text);
    if (Flag(L"--prepare")) {
        Print(text);
        return;
    }
    std::fprintf(stderr, "%s\n", utf8.c_str());
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, Utf8(kGame.short_title).c_str(), utf8.c_str(), nullptr);
}

bool Ask(const wchar_t* text) {
    std::string utf8 = Utf8(text), title = Utf8(kGame.short_title);
    const SDL_MessageBoxButtonData buttons[] = {{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "No"},
                                                {0, 1, "Yes"}};
    SDL_MessageBoxData box{SDL_MESSAGEBOX_WARNING, nullptr, title.c_str(), utf8.c_str(), 2, buttons, nullptr};
    int chosen = 0;
    if (!SDL_ShowMessageBox(&box, &chosen)) {
        std::fprintf(stderr, "%s\n(No way to ask: taken as No.)\n", utf8.c_str());
        return false;
    }
    return chosen == 1;
}

int Instance() {
    static const int n = std::clamp(std::atoi(Utf8(Arg(L"--instance").c_str()).c_str()), 0, 8);
    return n;
}

void* Window() { return g_window; }

std::recursive_mutex& UiLock() {
    static std::recursive_mutex m;
    return m;
}

void ApplyDisplay() { PushEvent(g_apply_event, 0); }

void RefreshCursor() { PushEvent(g_cursor_event, 0); }

void Quit() {
    SDL_Event e{};
    e.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&e);
}

void OpenGameWindow(bool apply) {
    std::promise<void> done;
    PushEvent(g_open_event, apply, &done);
    done.get_future().wait();
}

// no splash and no handover window here: a relaunch replaces the process, window and all
bool OpenSplash() { return false; }
void SplashFirstFrame() {}
void CloseSplash() {}
bool StartHandover() { return false; }
bool HandingOver() { return false; }
void FinishHandover() {}

Mode Desktop() { return {g_desktop_w, g_desktop_h}; }
uintptr_t MonitorId() { return g_display; }

std::vector<Monitor> Monitors() {
    std::vector<Monitor> list;
    std::lock_guard lock(g_displays_lock);
    for (const Display& d : g_displays) list.push_back(d.monitor);
    if (list.empty()) list.push_back({"", 1, Desktop(), true});
    return list;
}

void* FindMonitor(const std::string& device) {
    std::lock_guard lock(g_displays_lock);
    SDL_DisplayID found = 0;
    for (const Display& d : g_displays)
        if (d.monitor.primary || !found) found = d.id;
    for (const Display& d : g_displays)
        if (!device.empty() && d.monitor.device == device) found = d.id;
    return reinterpret_cast<void*>(uintptr_t(found));
}

std::vector<Mode> DisplayModes(const std::string& monitor) {
    std::lock_guard lock(g_displays_lock);
    for (const Display& d : g_displays)
        if (d.monitor.device == monitor) return d.modes;
    return {};
}

// a window manager that gives no focus at all must not hold the game for ever
bool WindowInFront() { return g_focus || !g_focus_seen; }

bool KeyHeld(int vk) {
    if (!g_focus) return false;
    static const bool* const keys = SDL_GetKeyboardState(nullptr);
    int code = 0;
    if (vk >= 'A' && vk <= 'Z') code = SDL_SCANCODE_A + (vk - 'A');
    else if (vk >= '1' && vk <= '9') code = SDL_SCANCODE_1 + (vk - '1');
    switch (vk) {
        case '0': code = SDL_SCANCODE_0; break;
        case 0x08: code = SDL_SCANCODE_BACKSPACE; break;
        case 0x0D: code = SDL_SCANCODE_RETURN; break;
        case 0x20: code = SDL_SCANCODE_SPACE; break;
        case 0x25: code = SDL_SCANCODE_LEFT; break;
        case 0x26: code = SDL_SCANCODE_UP; break;
        case 0x27: code = SDL_SCANCODE_RIGHT; break;
        case 0x28: code = SDL_SCANCODE_DOWN; break;
    }
    return code && keys && keys[code];
}

Mode WindowPixels() { return {g_pixels_w, g_pixels_h}; }

std::vector<const char*> VulkanInstanceExtensions() {
    uint32_t count = 0;
    const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count);
    return names ? std::vector<const char*>(names, names + count) : std::vector<const char*>{};
}

bool CreateVulkanSurface(void* instance, void* surface_out) {
    if (SDL_Vulkan_CreateSurface(g_window, static_cast<VkInstance>(instance), nullptr, static_cast<VkSurfaceKHR*>(surface_out)))
        return true;
    LOGE("vulkan: no surface for the window: %s", SDL_GetError());
    return false;
}

void UiNewFrame() { ImGui_ImplSDL3_NewFrame(); }

void Pace(uint32_t blanks) {
    using clock = std::chrono::steady_clock;
    static clock::time_point next = clock::now();
    uint32_t cap = Get().fps_cap;
    if (cap == kFpsCapRefresh) cap = g_refresh;
    auto now = clock::now();
    // as in main.cpp: a title that asks for 30 or 20 frames a second steps its world by that
    if (blanks > 1 && (!cap || cap > 60 / blanks)) cap = 60 / blanks;
    if (!cap) {
        next = now;
        return;
    }
    auto period = std::chrono::nanoseconds(1000000000ull / cap);
    next += period;
    if (next < now - period) next = now;
    while (clock::now() + std::chrono::milliseconds(2) < next) std::this_thread::sleep_for(std::chrono::microseconds(500));
    while (clock::now() < next) std::this_thread::yield();
}

void LogSystem() {
    std::string os = "Linux", cpu = "unknown";
    std::ifstream release("/etc/os-release");
    for (std::string line; std::getline(release, line);)
        if (line.starts_with("PRETTY_NAME=")) {
            os = line.substr(12);
            std::erase(os, '"');
        }
    std::ifstream info("/proc/cpuinfo");
    for (std::string line; std::getline(info, line);)
        if (line.starts_with("model name")) {
            cpu = line.substr(line.find(':') + 2);
            break;
        }
    utsname kernel_info{};
    uname(&kernel_info);
    uint64_t memory = uint64_t(sysconf(_SC_PHYS_PAGES)) * uint64_t(sysconf(_SC_PAGESIZE));
    LOGR("System: %s, kernel %s", os.c_str(), kernel_info.release);
    LOGR("CPU: %s, %u threads; memory %.1f GB", cpu.c_str(), std::thread::hardware_concurrency(),
         double(memory) / double(1ull << 30));
    LogSettings();
}

}  // namespace app

int main(int argc, char** argv) {
    for (int i = 1; i < argc; i++) app::g_args.push_back(argv[i]);
    struct sigaction crash {};
    crash.sa_sigaction = app::OnCrash;
    crash.sa_flags = SA_SIGINFO | SA_NODEFER;
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(sig, &crash, nullptr);
    signal(SIGPIPE, SIG_IGN);
    // a library that ends the program, as Xlib does when the display goes away: leave at once, since the static objects
    // the game's threads still use would otherwise be taken down under them
    on_exit([](int status, void*) {
        logx::Flush();
        std::_Exit(status);
    }, nullptr);
    bool prepare = app::Flag(L"--prepare");
    // the log goes to its file alone: a launcher reads what the setup step prints
    if (prepare && !std::freopen("/dev/null", "w", stderr)) return 1;

    // one log a session: a relaunch into another image carries on its predecessor's
    bool relaunched = std::find(app::g_args.begin(), app::g_args.end(), "--relaunched") != app::g_args.end();
    std::string log = app::kGame.log;
    if (app::Instance() > 1) log += "-" + std::to_string(app::Instance());
    logx::Init((app::DataDir() / "logs").string(), log, relaunched);
    app::Load();
    if (app::kGame.init) app::kGame.init();
    if (relaunched && !logx::kVerbose) LOGR("Relaunched: %s", IMAGE_XBE);
    else app::LogSystem();

    app::GameFiles game;
    // 2 tells a launcher that named the copy it was the wrong one
    if (!app::FindGame(game)) return prepare || app::Arg(L"--game").empty() ? 1 : 2;
    if (prepare) {
        bool built = app::PrepareGameCodeQuiet(game);
        logx::Flush();
        return built ? 0 : 1;
    }
    if (!app::PrepareGameCode(game)) return 1;

    SDL_SetAppMetadata(app::Utf8(app::kGame.title).c_str(), nullptr, nullptr);
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        LOGE("SDL could not open the display: %s", SDL_GetError());
        std::fprintf(stderr, "No display to open the game's window on: %s\n", SDL_GetError());
        return 1;
    }
    app::g_apply_event = SDL_RegisterEvents(3);
    app::g_open_event = app::g_apply_event + 1;
    app::g_cursor_event = app::g_apply_event + 2;
    std::string title = app::Utf8(app::kGame.title);
    if (app::Instance()) title += " [" + std::to_string(app::Instance()) + "]";
    SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE;
    app::g_window = SDL_CreateWindow(title.c_str(), 1280, 720, flags);
    if (!app::g_window) {
        LOGE("no window: %s", SDL_GetError());
        app::Tell(L"The game's window could not be opened. It needs a graphics driver with Vulkan.");
        return 1;
    }
    app::ApplyNow();
    SDL_ShowWindow(app::g_window);
    SDL_SyncWindow(app::g_window);
    app::ReadWindow();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    // the frame is started on the renderer's thread, where the cursor must not be touched
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NoMouseCursorChange;
    ImGui_ImplSDL3_InitForVulkan(app::g_window);

    input::Init();
    if (app::kGame.window) app::kGame.window(app::g_window);
    std::string hdd = app::Instance() > 1 ? "hdd" + std::to_string(app::Instance()) : "hdd";
    if (!kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), (app::DataDir() / hdd).string())) {
        app::Tell(L"The game failed to start, see the log in the logs folder.");
        return 1;
    }

    // every event but the controllers', which core/input.cpp takes on the game's threads
    for (bool running = true; running;) {
        SDL_Event e;
        if (!SDL_WaitEventTimeout(nullptr, 100)) continue;
        while (running && (SDL_PeepEvents(&e, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_JOYSTICK_AXIS_MOTION - 1) == 1 ||
                           SDL_PeepEvents(&e, 1, SDL_GETEVENT, SDL_EVENT_FINGER_DOWN, SDL_EVENT_LAST) == 1)) {
            {
                std::lock_guard lock(app::UiLock());
                if (ImGui::GetCurrentContext()) ImGui_ImplSDL3_ProcessEvent(&e);
            }
            if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                running = false;
            } else if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F3 && !e.key.repeat) {
                app::DumpThreads();
            } else if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F4) {
                if (dsound::g_toggle_capture && !e.key.repeat) dsound::g_toggle_capture();
            } else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat &&
                       (e.key.scancode == SDL_SCANCODE_F10 ||
                        (e.key.scancode == SDL_SCANCODE_ESCAPE && app::panel::IsOpen()))) {
                app::panel::Toggle();
            } else if (e.type == app::g_cursor_event) {
                app::ShowRightCursor();
            } else if (e.type == app::g_apply_event) {
                app::ApplyNow();
            } else if (e.type == app::g_open_event) {
                if (e.user.code) app::ApplyNow();
                SDL_ShowWindow(app::g_window);
                SDL_RaiseWindow(app::g_window);
                static_cast<std::promise<void>*>(e.user.data1)->set_value();
            } else if (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST) {
                app::ReadWindow();
                if (e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED) app::ReadDisplay();
                app::ShowRightCursor();
            } else if (e.type >= SDL_EVENT_DISPLAY_FIRST && e.type <= SDL_EVENT_DISPLAY_LAST) {
                app::ReadDisplay();
            }
        }
    }
    if (dsound::g_capture) dsound::g_toggle_capture();
    logx::Flush();
    kernel::Shutdown(0);
}
