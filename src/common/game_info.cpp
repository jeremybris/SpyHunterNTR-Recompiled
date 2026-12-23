#include "app/app.h"
#include "app/panel.h"

void SpyPadInput(int port, input::Pad& pad);  // pad_input.cpp

// src/game/hooks.cpp
extern bool g_spy_skip_intro;
extern bool g_spy_widescreen;
void SpyImageLoaded();

// on F10, and in the game's Options under Recomp (src/game/recomp_menu.cpp)
static void Toggle(const char* label, bool& flag) {
    if (!app::panel::OptionRow(label, flag ? "ON" : "OFF")) return;
    flag = !flag;
    app::Save();
}
static void SpyInit() {
    app::panel::AddRows({"DISPLAY MODE", [] { Toggle("WIDESCREEN", g_spy_widescreen); }, [] { g_spy_widescreen = true; }});
    app::panel::AddRows({"PAUSE ON FOCUS LOSS", [] { Toggle("SKIP INTRO VIDEO", g_spy_skip_intro); },
                         [] { g_spy_skip_intro = true; }});
}

// The shape the game draws for (hooks.cpp), on every monitor: bars fill the rest
static float SpyFrameAspect() { return g_spy_widescreen ? 16.0f / 9.0f : 4.0f / 3.0f; }

// what the runtime asks of the game; strings must be set, hooks may stay null
const app::GameInfo app::kGame = {
    .title = L"SpyHunter: Nowhere to Run",               // window and splash
    .short_title = L"SpyHunter: Nowhere to Run",       // message boxes
    .name = L"SpyHunterNTR",                      // window classes, crash dumps, handover event
    .log = "spyhunterntr",                        // log file prefix
    .settings = "settings.toml",          // settings file beside the exe
    .splash = L"splash",                  // optional splash.png or splash.bmp beside the exe
    .missing = L"Put the game in the assets folder: its disc image (.iso), or default.xbe with its folders beside it.",
    .images = {{"default.xbe", "SpyHunterNTR"}},  // each recompiled xbe and its exe, for title launches
    .options = {{"skip_intro", &g_spy_skip_intro, nullptr}, {"widescreen", &g_spy_widescreen, nullptr}},  // game settings kept in the settings file
    .load = nullptr,                      // reads more from the settings file's toml::table
    .save = nullptr,                      // writes more into it
    .init = SpyInit,                      // after the settings load, before the window and boot
    .loaded = SpyImageLoaded,                    // image in memory, before its entry point runs
    .window = nullptr,                    // the game window is up
    .message = app::panel::Message,       // window messages first; true takes one
    .ui = app::panel::Draw,               // ImGui drawing each frame, the settings panel on F10
    .pad = SpyPadInput,                    // keyboard as port 0, scripted pad (pad_input.cpp)
    .frame_aspect = SpyFrameAspect,       // see above
    .rumble = nullptr,                    // changes a rumble before it is set
};
