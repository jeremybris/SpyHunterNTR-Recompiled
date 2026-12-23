// The port's settings in the game's own menus: "Recomp" in Options, from the main menu and from the pause menu. And
// "Quit to Desktop" in both menus: the pause menu's own "Quit Game" goes to the main menu.
//
// The game's menus are built by code. A page is a function that names itself (0x1AAC70: title, function B goes back to)
// and then adds its rows: a button (0x1A76B0: text, function, its argument, ...) or a choice (0x1A77B0: text, set, get,
// two labels) or a slider (0x1A7A10: text, set, get, lowest, highest). A page holds six rows at most. The Recomp pages are built the same way. A function the menu can call
// must be one of the game's, so Recomp's pages go through the Graphics Options page's (0x1AD290), told apart by the
// button's argument, which the game's own button leaves at -1.
//
// A row's label and value are those of the F10 panel, which is also what steps them, so both always agree.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "app/app.h"
#include "app/panel.h"
#include "xdk/hle.h"

namespace {

using kernel::CallGuest;
using kernel::R32;

constexpr uint32_t kMenuPtr = 0x35C428, kInputPtr = 0x35ABE4;
constexpr uint32_t kAddButton = 0x1A76B0, kAddChoice = 0x1A77B0, kAddSlider = 0x1A7A10, kSetPage = 0x1AAC70, kPlaySound = 0x1A9D10;
constexpr uint32_t kOptionsPage = 0x1AD440, kGraphicsPage = 0x1AD290;
constexpr uint32_t kMenuBack = 0x44, kMenuRows = 0x1490, kMaxRows = 6;  // of the menu object
constexpr uint32_t kSetLetterbox = 0x1A9FA0, kGetLetterbox = 0x1A9FC0;  // never called for a Recomp row
constexpr uint32_t kStepSound = 0x33CB40;                               // what the game plays for its own choices
constexpr uint32_t kInputLeft = 0x4B, kInputRight = 0x4D;
constexpr uint32_t kChoiceLabel1 = 0x49, kChoiceLabel2 = 0x89, kLabelSize = 64;  // of a choice, unused when drawn
constexpr uint32_t kSetBrightness = 0x1A9F70, kGetBrightness = 0x1A9F90;  // nor these for a Recomp slider
constexpr uint32_t kSliderSetting = 0x48, kSliderMark = 0x4C;  // its lowest and highest, unused by a Recomp slider
constexpr uint32_t kSliderMarked = 0x52430000;
constexpr uint32_t kTextOff = 0x33C874, kTextOn = 0x33C878, kTextSlash = 0x33C9F4;
constexpr char kMark[] = "recomp";  // the second label of a Recomp choice; the first is the panel row's label

struct Row {
    const char* text;
    const char* setting;  // the panel's label, null for a button
    uint32_t page;        // the page a button opens
    bool slider = false;
};
struct Page {
    const char* title;
    std::vector<Row> rows;
};
constexpr uint32_t kPageArg = 0x52430000;  // a button's argument: this and the page
const Page kPages[] = {
    {"Recomp",
     {{"Widescreen", "WIDESCREEN", 0},
      {"Resolution", "RESOLUTION", 0},
      {"Display Mode", "DISPLAY MODE", 0},
      {"HDR", nullptr, 3},
      {"More Graphics", nullptr, 1},
      {"General", nullptr, 2}}},
    {"More Graphics",
     {{"Vertical Sync", "VERTICAL SYNC", 0},
      {"Anti-Aliasing", "MSAA", 0},
      {"Anisotropic Filtering", "ANISOTROPIC FILTERING", 0},
      {"Renderer", "RENDERER", 0},
      {"Monitor", "MONITOR", 0},
      {"Render Resolution", "RENDER RESOLUTION", 0}}},
    {"General",
     {{"Skip Intro Video", "SKIP INTRO VIDEO", 0},
      {"Pause On Focus Loss", "PAUSE ON FOCUS LOSS", 0},
      {"Audio Mode", "AUDIO MODE", 0},
      {"Texture Replacement", "TEXTURE REPLACEMENT", 0},
      {"Color Blind Mode", "COLOUR BLIND MODE", 0}}},
    {"HDR",
     {{"HDR Output", "HDR OUTPUT", 0},
      {"Brightness", "HDR BRIGHTNESS", 0},
      {"Paper White", "PAPER WHITE", 0, true},
      {"Peak Brightness", "PEAK BRIGHTNESS", 0, true}}},
};

// a string the game can read, for the duration of a call: every function above copies or draws it at once
uint32_t Text(int slot, const std::string& s) {
    static const uint32_t block = mem::AllocSystem(4 * kLabelSize);
    uint32_t at = block + uint32_t(slot) * kLabelSize;
    size_t n = std::min<size_t>(s.size(), kLabelSize - 1);
    char* to = static_cast<char*>(kernel::HostPtr(at));
    std::memcpy(to, s.data(), n);
    to[n] = 0;
    return at;
}

uint32_t CallMenu(X86Context& ctx, uint32_t fn, std::initializer_list<uint32_t> args) {
    ctx.ecx = R32(kMenuPtr);
    return CallGuest(ctx, fn, args);
}

void AddButton(X86Context& ctx, const char* text, uint32_t page) {
    CallMenu(ctx, kAddButton, {Text(0, text), kGraphicsPage, kPageArg | page, 1, 0, 1, 0});
}

// Quitting asks first with the game's own question box (0x1A6E70: text, first answer, second, selected one), as the
// pause menu's Quit Game does. What it calls with the answer (0x1A6F80 sets it) must be the game's too: Quit Game's own,
// told apart by g_quitting
constexpr uint32_t kBoxPtr = 0x35C3D8, kAskBox = 0x1A6E70, kSetAnswered = 0x1A6F80, kTakeInput = 0x145850;
constexpr uint32_t kQuitAnswered = 0x1C98A0, kTextNo = 0x33CA74, kTextYes = 0x33CA78;
constexpr uint32_t kAcceptPressed = 0x145810, kInputEvents = 0x3B2A30, kInputEventsSize = 0x258;
constexpr uint32_t kQuitArg = kPageArg | 0xFFFF;
constexpr char kQuitQuestion[] = "Any unsaved progress will be lost.  Are you sure you want to quit to the desktop?";
bool g_quitting = false;  // the question asked last is the port's; on the game's thread

void AddQuitButton(X86Context& ctx) {
    if (R32(R32(kMenuPtr) + kMenuRows) >= kMaxRows) return;
    // 0 where a page's button has 1: the menu stays as it is
    CallMenu(ctx, kAddButton, {Text(0, "Quit to Desktop"), kGraphicsPage, kQuitArg, 0, 0, 1, 0});
}

void AskToQuit(X86Context& ctx) {
    static const uint32_t question = [] {
        uint32_t at = mem::AllocSystem(sizeof(kQuitQuestion));
        std::memcpy(kernel::HostPtr(at), kQuitQuestion, sizeof(kQuitQuestion));
        return at;
    }();
    uint32_t no = CallGuest(ctx, 0xF8CA0, {kTextNo}), yes = CallGuest(ctx, 0xF8CA0, {kTextYes});
    ctx.ecx = R32(kBoxPtr);
    CallGuest(ctx, kAskBox, {question, no, yes, 0});
    ctx.ecx = R32(kBoxPtr);
    CallGuest(ctx, kSetAnswered, {kQuitAnswered});
    CallGuest(ctx, kTakeInput, {});
    g_quitting = true;
}

void BuildPage(X86Context& ctx, uint32_t index) {
    const Page& page = kPages[index];
    CallMenu(ctx, kSetPage, {Text(0, page.title), index ? kGraphicsPage : kOptionsPage});
    for (const Row& row : page.rows) {
        if (!row.setting) AddButton(ctx, row.text, row.page);
        else if (row.slider) CallMenu(ctx, kAddSlider, {Text(0, row.text), kSetBrightness, kGetBrightness,
                                                        index << 8 | uint32_t(&row - page.rows.data()), kSliderMarked});
        else CallMenu(ctx, kAddChoice, {Text(0, row.text), kSetLetterbox, kGetLetterbox, Text(1, row.setting), Text(2, kMark)});
    }
}

bool IsRecomp(uint32_t choice) {
    return !std::memcmp(kernel::HostPtr(choice + kChoiceLabel2), kMark, sizeof(kMark));
}
const Row* RecompSlider(uint32_t slider) {
    if (R32(slider + kSliderMark) != kSliderMarked) return nullptr;
    uint32_t at = R32(slider + kSliderSetting);
    return &kPages[at >> 8].rows[at & 0xFF];
}
std::string Setting(uint32_t choice) { return kernel::ReadCString(choice + kChoiceLabel1, kLabelSize); }

// the panel's capitals as the game writes its menus: "BORDERLESS" as "Borderless", "DIRECTX 12" as "DirectX 12"
std::string Cased(const std::string& s) {
    if (s.starts_with("DIRECTX")) return "DirectX" + s.substr(7);
    std::string out = s;
    for (size_t i = 1; i < out.size(); i++)
        if (std::isalpha(uint8_t(out[i - 1]))) out[i] = char(std::tolower(uint8_t(out[i])));
    return out;
}

// drawn every frame, and reading the rows asks Windows for its monitors: read again twice a second, or when stepped
std::string Value(const std::string& setting, bool fresh = false) {
    using Clock = std::chrono::steady_clock;
    static std::vector<app::panel::MenuRow> rows;
    static Clock::time_point read;
    if (fresh || rows.empty() || Clock::now() - read > std::chrono::milliseconds(500)) {
        rows = app::panel::SettingsRows();
        read = Clock::now();
    }
    for (const app::panel::MenuRow& row : rows)
        if (row.label == setting) return Cased(row.value);
    return "";
}

bool Pressed(X86Context& ctx, uint32_t button) {
    uint32_t input = R32(kInputPtr);
    ctx.ecx = input;
    return CallGuest(ctx, R32(R32(input) + 4), {button}) != 0;
}

std::string g_drawn_value;  // of the Recomp choice being drawn, on the game's thread; empty for any other

}  // namespace

// Options
X86_EXTERN_FUNC(__imp__sub_001AD440);
X86_FUNC(sub_001AD440) {
    __imp__sub_001AD440(ctx, base);
    X86Context after = ctx;
    if (R32(R32(kMenuPtr) + kMenuRows) < kMaxRows) AddButton(ctx, "Recomp", 0);
    ctx = after;
}

// Main Menu
X86_EXTERN_FUNC(__imp__sub_001AE3E0);
X86_FUNC(sub_001AE3E0) {
    __imp__sub_001AE3E0(ctx, base);
    X86Context after = ctx;
    AddQuitButton(ctx);
    ctx = after;
}

// Paused
X86_EXTERN_FUNC(__imp__sub_001C9A90);
X86_FUNC(sub_001C9A90) {
    __imp__sub_001C9A90(ctx, base);
    X86Context after = ctx;
    AddQuitButton(ctx);
    ctx = after;
}

// the pause menu's Quit Game
X86_EXTERN_FUNC(__imp__sub_001C9910);
X86_FUNC(sub_001C9910) {
    g_quitting = false;
    __imp__sub_001C9910(ctx, base);
}

// its question, every frame (the selected answer; cdecl): looks for A itself, true closes the box. Yes to the port's
// closes the window, as its X does
X86_EXTERN_FUNC(__imp__sub_001C98A0);
X86_FUNC(sub_001C98A0) {
    if (!g_quitting) {
        __imp__sub_001C98A0(ctx, base);
        return;
    }
    uint32_t answer = R32(ctx.esp + 4);
    X86Context before = ctx;
    bool answered = (CallGuest(ctx, kAcceptPressed, {0}) & 0xFF) != 0;
    if (answered) {
        g_quitting = false;
        CallGuest(ctx, kTakeInput, {});  // so the same press does nothing in the menu behind
        std::memset(kernel::HostPtr(kInputEvents), 0, kInputEventsSize);
        if (answer == 1) {
            LOGR("recomp: quit to desktop");
            PostMessageW(static_cast<HWND>(app::Window()), WM_CLOSE, 0, 0);
        }
    }
    ctx = before;
    kernel::Return(ctx, answered, 0);
}

// Graphics Options, or a Recomp page: opened by its button, or gone back to from a page that names this function for it
X86_EXTERN_FUNC(__imp__sub_001AD290);
X86_FUNC(sub_001AD290) {
    uint32_t arg = R32(ctx.esp + 4);
    if (arg == kQuitArg) {
        X86Context before = ctx;
        AskToQuit(ctx);
        ctx = before;
        kernel::Return(ctx, 0, 0);
        return;
    }
    bool recomp = (arg & 0xFFFF0000) == kPageArg && (arg & 0xFFFF) < std::size(kPages);
    bool back = R32(R32(kMenuPtr) + kMenuBack) == kGraphicsPage;
    if (!recomp && !back) {
        __imp__sub_001AD290(ctx, base);
        return;
    }
    X86Context before = ctx;
    BuildPage(ctx, recomp ? arg & 0xFFFF : 0);
    ctx = before;
    kernel::Return(ctx, 0, 0);
}

// 0x1AABD0 (this: a choice): left and right on the selected row
X86_EXTERN_FUNC(__imp__sub_001AABD0);
X86_FUNC(sub_001AABD0) {
    uint32_t choice = ctx.ecx;
    if (!IsRecomp(choice)) {
        __imp__sub_001AABD0(ctx, base);
        return;
    }
    X86Context before = ctx;
    int step = Pressed(ctx, kInputRight) ? 1 : Pressed(ctx, kInputLeft) ? -1 : 0;
    if (step) {
        std::string setting = Setting(choice);
        app::panel::StepSettingsRow(setting, step);
        LOGR("recomp: %s is now %s", setting.c_str(), Value(setting, true).c_str());
        CallMenu(ctx, kPlaySound, {kStepSound});
    }
    ctx = before;
    kernel::Return(ctx, 0, 0);
}

// 0x1AAB80 (this: a slider): left and right on the selected row
X86_EXTERN_FUNC(__imp__sub_001AAB80);
X86_FUNC(sub_001AAB80) {
    const Row* row = RecompSlider(ctx.ecx);
    if (!row) {
        __imp__sub_001AAB80(ctx, base);
        return;
    }
    X86Context before = ctx;
    int step = Pressed(ctx, kInputRight) ? 1 : Pressed(ctx, kInputLeft) ? -1 : 0;
    if (step) {
        app::panel::StepSettingsRow(row->setting, step);
        LOGR("recomp: %s is now %s", row->setting, Value(row->setting, true).c_str());
    }
    ctx = before;
    kernel::Return(ctx, 0, 0);
}

// 0x1A73A0 (this: a slider): how full it is, 0 to 1, asked right before it is drawn. The bar has no number, so the
// row's own text gets it
X86_EXTERN_FUNC(__imp__sub_001A73A0);
X86_FUNC(sub_001A73A0) {
    const Row* row = RecompSlider(ctx.ecx);
    if (!row) {
        __imp__sub_001A73A0(ctx, base);
        return;
    }
    std::string text = std::string(row->text) + ": " + Value(row->setting);
    text.resize(std::min<size_t>(text.size(), kLabelSize - 1));
    std::memcpy(kernel::HostPtr(ctx.ecx), text.c_str(), text.size() + 1);
    x87_push(ctx, app::panel::SettingsRowFill(row->setting));
    ctx.esp += 4;
}

// 0x1A7410 (this: a choice): whether it is on, asked to draw it. The "Off" place, where the value goes, is lit when not
X86_EXTERN_FUNC(__imp__sub_001A7410);
X86_FUNC(sub_001A7410) {
    if (IsRecomp(ctx.ecx)) kernel::Return(ctx, 0, 0);
    else __imp__sub_001A7410(ctx, base);
}

// 0x1A92F0 (this: the menu; index, the choice, ...) draws the row and "Off / On" behind it: here the value in the place
// of "Off", and nothing in the other two
X86_EXTERN_FUNC(__imp__sub_001A92F0);
X86_FUNC(sub_001A92F0) {
    uint32_t choice = R32(ctx.esp + 8);
    if (!IsRecomp(choice)) {
        __imp__sub_001A92F0(ctx, base);
        return;
    }
    g_drawn_value = Value(Setting(choice));
    uint8_t* slash = static_cast<uint8_t*>(kernel::HostPtr(kTextSlash));
    uint8_t was = *slash;
    *slash = 0;
    __imp__sub_001A92F0(ctx, base);
    *slash = was;
    g_drawn_value.clear();
}

// 0xF8CA0 (text; cdecl): the text in the game's language
X86_EXTERN_FUNC(__imp__sub_000F8CA0);
X86_FUNC(sub_000F8CA0) {
    uint32_t text = R32(ctx.esp + 4);
    if (g_drawn_value.empty() || (text != kTextOff && text != kTextOn)) {
        __imp__sub_000F8CA0(ctx, base);
        return;
    }
    kernel::Return(ctx, Text(3, text == kTextOff ? g_drawn_value : ""), 0);
}

// 0x1ABD80 (this: the menu) draws the page. Rows are spread around a point part of the way down the screen, which puts
// the first of six into the title; the game's own pages here end at five. Six are drawn a little lower
X86_EXTERN_FUNC(__imp__sub_001ABD80);
X86_FUNC(sub_001ABD80) {
    constexpr uint32_t kRowsCentre = 0x33C9E0;
    constexpr float kCentre = 6.0f / 11.0f, kCentreOfSix = kCentre + 0.032f;
    float centre = R32(ctx.ecx + kMenuRows) == kMaxRows ? kCentreOfSix : kCentre;
    std::memcpy(kernel::HostPtr(kRowsCentre), &centre, 4);
    __imp__sub_001ABD80(ctx, base);
}

// 0x1A9570 (this: the menu) draws the button hints under the rows, lower too when there are six. How far above the
// bottom comes from a number that also sizes the buttons' pictures, so it is put back before the text (0x1B1F50) is drawn
namespace {
constexpr uint32_t kHintsAbove = 0x33C9F8;
constexpr float kAbove = 23.0f, kAboveOfSix = 14.0f;
bool g_hints_lowered = false;  // on the game's thread

void PutHintsBack() {
    if (!g_hints_lowered) return;
    std::memcpy(kernel::HostPtr(kHintsAbove), &kAbove, 4);
    g_hints_lowered = false;
}
}  // namespace

X86_EXTERN_FUNC(__imp__sub_001A9570);
X86_FUNC(sub_001A9570) {
    if (R32(ctx.ecx + kMenuRows) == kMaxRows) {
        std::memcpy(kernel::HostPtr(kHintsAbove), &kAboveOfSix, 4);
        g_hints_lowered = true;
    }
    __imp__sub_001A9570(ctx, base);
    PutHintsBack();
}

X86_EXTERN_FUNC(__imp__sub_001B1F50);
X86_FUNC(sub_001B1F50) {
    PutHintsBack();
    __imp__sub_001B1F50(ctx, base);
}
