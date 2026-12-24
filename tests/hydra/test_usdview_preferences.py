"""usdview's saved preferences and the usdview extension, headless.

usdview saves its colour correction mode and default dome light toggle between
sessions. The extension (prismUsdview) changes them at start-up only when
PRISM_USDVIEW_COLOR_CORRECTION or PRISM_USDVIEW_DEFAULT_DOME_LIGHT names a
state; a usdview started without them keeps its saved state. The usdview
launchers of the source tree and of the packages set both, so they start in
openColorIO with the default dome light on.

Runs the extension's start-up and environment dialog tests from
test_usdview_selection_plugin.py (the default dome is off under an environment
and is not saved that way) and checks that every usdview launcher sets the two
variables. No renderer or GPU device opens.

Exit code 77: Qt or usdview's Python modules are unavailable (skipped).
"""

import os
import re
import sys
import unittest
from pathlib import Path

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")

ROOT = Path(__file__).resolve().parents[2]
sys.path.append(str(ROOT / "tools" / "usdview_plugins"))
sys.path.append(str(Path(__file__).resolve().parent))

try:
    from pxr import Tf  # noqa: F401  pxr before PySide6: PySide6's runtime breaks USD's DLLs otherwise.
    from pxr.Usdviewq.qt import QtWidgets  # noqa: F401
except ImportError as error:
    print("skipped: %s" % error)
    sys.exit(77)

import test_usdview_selection_plugin as plugin_tests  # noqa: E402

PREFERENCE_TESTS = (
    "test_startup_color_correction",
    "test_startup_default_dome_light",
    "test_startup_ocio_view",
    "test_register_plugins_sets_the_launcher_startup_mode",
    "test_launcher_start_avoids_views_openusd_cannot_display",
    "test_replacement_view_is_neither_data_nor_log",
    "test_saved_mode_stays_when_no_view_can_be_shown",
    "test_register_plugins_keeps_saved_preferences",
)

# Each launcher sets the variable unless it is already set (a user's choice wins).
LAUNCHERS = {
    "run_usdview.ps1": (r'if \(-not \$env:{name}\) \{{ \$env:{name} = "{value}" \}}',),
    "run_usdview.sh": (r'export {name}="\$\{{{name}:-{value}\}}"',),
    "tools/package/usdview.bat": (r'if not defined {name} set "{name}={value}"',),
    "tools/package/linux/usdview.sh": (r'export {name}="\$\{{{name}:-{value}\}}"',),
    "tools/package/macos/usdview.sh": (r'export {name}="\$\{{{name}:-{value}\}}"',),
}
LAUNCHER_VALUES = (("PRISM_USDVIEW_COLOR_CORRECTION", "openColorIO"),
                   ("PRISM_USDVIEW_DEFAULT_DOME_LIGHT", "on"))


class LauncherTest(unittest.TestCase):
    def test_launchers_choose_the_startup_state(self):
        for launcher, patterns in LAUNCHERS.items():
            text = (ROOT / launcher).read_text(encoding="utf-8")
            for name, value in LAUNCHER_VALUES:
                for pattern in patterns:
                    with self.subTest(launcher=launcher, variable=name):
                        self.assertRegex(text, re.compile(pattern.format(name=name, value=value)))

    def test_shared_environments_leave_usdview_alone(self):
        # A usdview started after loading the environment scripts (not through
        # a launcher) keeps its saved state: they never give the two variables
        # a value of their own (env_setup.bat restores a user's value).
        for script in ("prism_env.ps1", "prism_env.sh", "tools/package/env_setup.bat",
                       "tools/package/linux/env_setup.sh", "tools/package/macos/env_setup.sh"):
            text = (ROOT / script).read_text(encoding="utf-8")
            for name, _ in LAUNCHER_VALUES:
                with self.subTest(script=script, variable=name):
                    self.assertNotRegex(text, re.compile(
                        r'(\$env:{0}\s*=|set "{0}=[^%]|export {0}=|\$\{{{0}:[-=])'.format(name)))


def suite():
    tests = unittest.TestSuite()
    for name in PREFERENCE_TESTS:
        tests.addTest(plugin_tests.UsdviewSelectionPluginTest(name))
    for case in (plugin_tests.UsdviewEnvironmentTest, LauncherTest):
        tests.addTests(unittest.defaultTestLoader.loadTestsFromTestCase(case))
    return tests


if __name__ == "__main__":
    result = unittest.TextTestRunner(verbosity=2).run(suite())
    sys.exit(0 if result.wasSuccessful() else 1)
