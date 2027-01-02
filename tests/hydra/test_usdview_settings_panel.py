"""The usdview extension's Prism > Render Settings... window, headless.

The settings come from the delegate's prism:device:settingDescriptors JSON:
with the path of prism_hydra_scene_bridge_test as the first argument (or in
PRISM_SETTINGS_DUMP) the test reads the real list ("contract-dump
setting-descriptors"), checks it against the frozen settings contract
(tests/contract/settings.json: every key, type and default) and builds the
window from it. Without it, a list made from the contract stands in. No
renderer or GPU device opens; the stage view is a stand-in.

Exit code 77: Qt or usdview's Python modules are unavailable (skipped).
"""

import json
import os
import subprocess
import sys
import unittest
from pathlib import Path

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")

ROOT = Path(__file__).resolve().parents[2]
# An installed extension on PYTHONPATH comes first; else the source tree's.
sys.path.append(str(ROOT / "tools" / "usdview_plugins"))

try:
    from pxr import Tf  # pxr before PySide6: PySide6's runtime breaks USD's DLLs otherwise.
    from pxr.Usdviewq.qt import QtWidgets
except ImportError as error:
    print("skipped: %s" % error)
    sys.exit(77)

from prismUsdview import render_settings  # noqa: E402

DUMP = None
# key -> {type, default, ...}
CONTRACT = json.loads((ROOT / "tests" / "contract" / "settings.json").read_text(encoding="utf-8"))["entries"]


def _contract_descriptors():
    """A stand-in list: the contract's keys, types and defaults."""
    groups = {"prism:sampling:": "Sampling", "prism:paths:": "Paths", "prism:geometry:": "Geometry",
              "prism:materials:": "Materials", "prism:device:": "Device", "prism:denoise:": "Denoise",
              "prism:preview:": "Preview", "prism:selection:": "Selection", "prism:color:": "Color"}
    titles = list(groups.values())
    out = []
    for key, entry in CONTRACT.items():
        group = next((g for prefix, g in groups.items() if key.startswith(prefix)), "Paths")
        out.append({"key": key, "group": group, "label": key.rsplit(":", 1)[-1],
                    "type": entry["type"], "default": entry["default"], "everyday": False,
                    "choices": ["auto", "on", "off"] if key == "prism:paths:mnee" else []})
    return sorted(out, key=lambda d: titles.index(d["group"]))


def descriptors():
    if DUMP:
        text = subprocess.run([DUMP, "contract-dump", "setting-descriptors"], check=True,
                              capture_output=True, text=True).stdout
        return json.loads(text)
    return _contract_descriptors()


class _View(object):
    """A stage view: GetRendererSetting/SetRendererSetting on a dict."""

    def __init__(self, items, renderer=render_settings.RENDERER):
        self.json = json.dumps(items)
        self.values = {d["key"]: d["default"] for d in items}
        self.writes = []
        self.renderer = renderer

    def GetCurrentRendererId(self):
        return self.renderer

    def GetRendererSetting(self, key):
        if key == render_settings.DESCRIPTORS_KEY:
            return self.json
        return self.values.get(key)

    def SetRendererSetting(self, key, value):
        self.writes.append((key, value))
        self.values[key] = value


def _type_name(value):
    return {bool: "bool", int: "int", float: "float", str: "string"}[type(value)]


class SettingsPanelTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QtWidgets.QApplication.instance() or QtWidgets.QApplication([])
        cls.items = descriptors()

    def window(self, view):
        return render_settings.window_class()(None, lambda: view)

    def test_descriptor_list_is_the_contract(self):
        # Every setting of the frozen contract, in its order, with its type and
        # default: nothing the descriptors leave out is unreachable here.
        keys = [d["key"] for d in self.items]
        self.assertEqual(len(keys), len(set(keys)))
        self.assertEqual(sorted(keys), sorted(CONTRACT))
        for item in self.items:
            contract = CONTRACT[item["key"]]
            self.assertEqual(item["type"], contract["type"], item["key"])
            if item["type"] == "float":
                self.assertAlmostEqual(item["default"], contract["default"], places=5, msg=item["key"])
            else:
                self.assertEqual(item["default"], contract["default"], item["key"])
            self.assertTrue(item["group"] and item["label"], item["key"])
            for choice in item["choices"]:
                self.assertEqual(item["type"], "string", item["key"])
            if item["choices"]:
                self.assertIn(item["default"], item["choices"], item["key"])

    def test_everyday_list_is_short_and_known(self):
        if not DUMP:
            self.skipTest("needs the delegate's list")
        everyday = [d["key"] for d in self.items if d["everyday"]]
        self.assertTrue(10 <= len(everyday) <= 32, len(everyday))
        for key in ("prism:sampling:samples", "prism:device:type", "prism:denoise:enabled",
                    "prism:materials:materialxRepairs", "prism:color:view"):
            self.assertIn(key, everyday)

    def test_one_tab_per_group_holds_every_setting(self):
        view = _View(self.items)
        window = self.window(view)
        groups = render_settings.grouped(self.items)
        self.assertEqual([window.tabs.tabText(i) for i in range(window.tabs.count())], [g for g, _ in groups])
        for i in range(window.tabs.count()):
            self.assertIsInstance(window.tabs.widget(i), QtWidgets.QScrollArea)
        self.assertEqual(sorted(window.rows), sorted(d["key"] for d in self.items))
        self.assertTrue(window.stack.isEnabled())
        self.assertTrue(window.note.isHidden())
        for item in self.items:
            editor = window.rows[item["key"]].editor
            expected = {"bool": QtWidgets.QCheckBox, "int": QtWidgets.QSpinBox,
                        "float": QtWidgets.QDoubleSpinBox}.get(item["type"])
            if expected is None:
                expected = QtWidgets.QComboBox if item["choices"] else QtWidgets.QLineEdit
            self.assertIsInstance(editor, expected, item["key"])
            # The optional range keys bound the number editors.
            if item["type"] in ("int", "float"):
                if item.get("min") is not None:
                    self.assertEqual(editor.minimum(), item["min"], item["key"])
                if item.get("max") is not None:
                    self.assertEqual(editor.maximum(), item["max"], item["key"])
                if item.get("min") is not None and item.get("max") is not None:
                    self.assertTrue(item["min"] <= item["default"] <= item["max"], item["key"])
        # Opening the window writes nothing.
        self.assertEqual(view.writes, [])
        window.deleteLater()

    def test_edits_apply_live_and_reset_sets_the_default(self):
        view = _View(self.items)
        window = self.window(view)
        ints = [d for d in self.items if d["type"] == "int"]
        row = window.rows[ints[0]["key"]]
        row.editor.setValue(ints[0]["default"] + 3)
        self.assertEqual(view.writes[-1], (ints[0]["key"], ints[0]["default"] + 3))
        self.assertTrue(row.label.font().bold())
        row.reset.click()
        self.assertEqual(view.writes[-1], (ints[0]["key"], ints[0]["default"]))
        self.assertFalse(row.label.font().bold())
        combo = next(d for d in self.items if d["choices"])
        other = next(c for c in combo["choices"] if c != combo["default"])
        window.rows[combo["key"]].editor.setCurrentText(other)
        self.assertEqual(view.writes[-1], (combo["key"], other))
        flag = next(d for d in self.items if d["type"] == "bool")
        window.rows[flag["key"]].editor.setChecked(not flag["default"])
        self.assertEqual(view.writes[-1], (flag["key"], not flag["default"]))
        for key, value in view.writes:
            self.assertEqual(_type_name(value), next(d["type"] for d in self.items if d["key"] == key))
        window.deleteLater()

    def test_values_set_elsewhere_are_shown(self):
        view = _View(self.items)
        window = self.window(view)
        floats = [d for d in self.items if d["type"] == "float"]
        view.values[floats[0]["key"]] = 0.25
        window.refresh()
        self.assertAlmostEqual(window.rows[floats[0]["key"]].editor.value(), 0.25)
        self.assertEqual(view.writes, [])
        window.deleteLater()

    def test_search_shows_matches_across_groups_and_clears(self):
        view = _View(self.items)
        window = self.window(view)
        window.search.setText("denoise")
        self.assertIs(window.stack.currentWidget(), window.results)
        expected = [d["key"] for d in self.items if render_settings.matches(d, "denoise")]
        self.assertTrue(expected)
        self.assertEqual(list(window.search_rows), expected)
        # An edit in the results applies and shows in the tabs.
        flag = next((k for k in expected if window.search_rows[k].descriptor["type"] == "bool"), None)
        if flag:
            row = window.search_rows[flag]
            row.editor.setChecked(not row.editor.isChecked())
            self.assertEqual(view.writes[-1][0], flag)
            self.assertEqual(window.rows[flag].editor.isChecked(), row.editor.isChecked())
        window.search.setText("no such setting at all")
        self.assertEqual(window.search_rows, {})
        window.search.clear()
        self.assertIs(window.stack.currentWidget(), window.tabs)
        window.deleteLater()

    def test_other_renderer_shows_a_note(self):
        window = self.window(None)
        self.assertFalse(window.note.isHidden())
        self.assertFalse(window.stack.isEnabled())
        self.assertEqual(window.tabs.count(), 0)
        window.deleteLater()

    def test_command_opens_only_for_prism(self):
        from pxr.Usdviewq.stageView import StageView  # noqa: F401  (import check)

        class Api(object):
            qMainWindow = QtWidgets.QWidget()

        api = Api()
        original = render_settings.prism_view
        try:
            render_settings.prism_view = lambda _api: None
            self.assertIsNone(render_settings.show_window(api))
            view = _View(self.items)
            render_settings.prism_view = lambda _api: view
            window = render_settings.show_window(api)
            self.assertIsNotNone(window)
            self.assertTrue(window.isVisible())
            self.assertIs(render_settings.show_window(api), window)
            window.close()
        finally:
            render_settings.prism_view = original
            for box in api.qMainWindow.findChildren(QtWidgets.QMessageBox):
                box.close()

    def test_load_descriptors_degrades(self):
        self.assertEqual(render_settings.load_descriptors(None), [])

        class Silent(object):
            def GetRendererSetting(self, key):
                return None

        class Broken(object):
            def GetRendererSetting(self, key):
                return "not json"

        self.assertEqual(render_settings.load_descriptors(Silent()), [])
        self.assertEqual(render_settings.load_descriptors(Broken()), [])


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        DUMP = sys.argv.pop(1)
    DUMP = DUMP or os.environ.get("PRISM_SETTINGS_DUMP") or None
    unittest.main()
