#include <doctest/doctest.h>

#include "platform/launcher.h"

using namespace ac04::platform;

// When the launcher appears (docs/port/port-features.md §11.3).
TEST_CASE("launcher: when it appears") {
    const auto when = [](bool show, bool shift, bool iso, bool validation) {
        LauncherStartup s;
        s.show_at_startup = show;
        s.shift_held = shift;
        s.iso_on_command_line = iso;
        s.validation_run = validation;
        return DecideLauncher(s);
    };
    // launcher.show_at_startup true (default): at every start.
    CHECK(when(true, false, false, false) == LauncherWhen::Always);
    // Skipped: only when the disc image check fails...
    CHECK(when(false, false, false, false) == LauncherWhen::OnFailure);
    // ...unless Shift is held while the port starts.
    CHECK(when(false, true, false, false) == LauncherWhen::Always);
    // --iso and validation runs never show it, whatever the setting or Shift.
    for (bool show : {false, true})
        for (bool shift : {false, true}) {
            CHECK(when(show, shift, true, false) == LauncherWhen::Never);
            CHECK(when(show, shift, false, true) == LauncherWhen::Never);
            CHECK(when(show, shift, true, true) == LauncherWhen::Never);
        }
}
