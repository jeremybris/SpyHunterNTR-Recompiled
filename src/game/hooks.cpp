// Hooks for default.xbe. A strong definition replaces the recompiled function at that address; [[hook]] entries of
// config/game.toml call functions defined here from the middle of one.
#include "xdk/hle.h"

// ---- Intro movie ---------------------------------------------------------------------------------------------------
// 0x1AA8A0 runs once, before the front end: it plays video\logo.xmv (the publisher and studio logos), shows the legal
// screen for two seconds and tries a second movie that is not on the disc. 0x273620 plays a movie (path; cdecl) and
// returns 0 at once when it cannot be opened, which is what skipping does. The menu, attract and mission movies go
// through the same function with other paths and still play.
bool g_spy_skip_intro = true;  // settings.toml: skip_intro

X86_EXTERN_FUNC(__imp__sub_00273620);
X86_FUNC(sub_00273620) {
    constexpr uint32_t kLogoPath = 0x33CB0C;  // "video\logo", used by 0x1AA8A0 only
    if (g_spy_skip_intro && kernel::R32(ctx.esp + 4) == kLogoPath) {
        LOGR("intro movie skipped (skip_intro in settings.toml)");
        kernel::Return(ctx, 0, 0);
        return;
    }
    __imp__sub_00273620(ctx, base);
}

// ---- Widescreen ----------------------------------------------------------------------------------------------------
// The game has a 16:9 mode of its own, read from the console's video flags when the device is made (0x546418): a wider
// view in the same 640x480 frame, as every Xbox game does it, and movies filling the width. 0x1D1CC0 (no arguments, a
// float on the x87 stack) gives the display's shape to every projection, so the flag set here is good at once.
// Without it the game counts on a shape of 1.2121, what 640 pixels cover of a tube TV. Here they cover the 4:3 picture.
bool g_spy_widescreen = true;  // settings.toml: widescreen

void SpyImageLoaded() {
    constexpr uint32_t kNormalShape = 0x342548, kNormalMovieHeight = 0x34A070;
    constexpr float kShape = 4.0f / 3.0f;
    constexpr float kFull = 1.0f;  // was 0.9091, 1.2121 of 4:3
    std::memcpy(kernel::HostPtr(kNormalShape), &kShape, 4);
    std::memcpy(kernel::HostPtr(kNormalMovieHeight), &kFull, 4);
}

// The part of a movie that is shown, left, top, right and bottom, is set when it opens: an eighth is cut off at the top
// and the bottom in widescreen. The one playing when the setting changes, behind the menu, is given the new one here.
static void FitMovie(bool wide) {
    constexpr uint32_t kTop = 0xA5C5C4, kBottom = 0xA5C5CC;
    uint32_t height = kernel::R32(kTop) + kernel::R32(kBottom);
    uint32_t cut = wide ? height / 8 : 0;
    kernel::W32(kTop, cut);
    kernel::W32(kBottom, height - cut);
}

X86_EXTERN_FUNC(__imp__sub_001D1CC0);
X86_FUNC(sub_001D1CC0) {
    constexpr uint32_t kWidescreenFlag = 0x546418;
    bool wide = g_spy_widescreen;
    if (kernel::R32(kWidescreenFlag) != uint32_t(wide)) {
        kernel::W32(kWidescreenFlag, wide);
        FitMovie(wide);
    }
    __imp__sub_001D1CC0(ctx, base);
}
