"""Focused tests for the stock-usdview Prism instance-selection shim."""

import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from pxr import Gf, Plug, Sdf, Tf, Usd, UsdGeom, UsdLux, Vt
from pxr.Usdviewq.qt import QtWidgets
try:
    import PyOpenColorIO  # After pxr, so that both use one OpenColorIO library.
except ImportError:
    PyOpenColorIO = None

import prismUsdview


class _Selection:
    def __init__(self, paths):
        self.paths = paths
        self.signalPrimSelectionChanged = _Signal()

    def getPrimPathInstances(self):
        return self.paths


class _Signal:
    def connect(self, callback):
        self.callback = callback


class _Registry:
    def __init__(self):
        self.commands = []

    def registerCommandPlugin(self, name, display, callback, description=""):
        self.commands.append((name, display, callback))
        return name


class _Menu:
    def __init__(self, items):
        self.items = items

    def addItem(self, command):
        self.items.append(command)


class _Builder:
    def __init__(self):
        self.menus = {}

    def findOrCreateMenu(self, name):
        return _Menu(self.menus.setdefault(name, []))


class _Api:
    def __init__(self, parent, paths):
        self.qMainWindow = parent
        self.dataModel = type("DataModel", (), {})()
        self.dataModel.selection = _Selection(paths)


class _FakeStageView(QtWidgets.QWidget):
    def __init__(self, parent, renderer_id):
        super().__init__(parent)
        self.renderer_id = renderer_id
        # Native GetRendererSetting returns None until the first setting write.
        self.settings = {}
        self.writes = []

    def GetCurrentRendererId(self):
        return self.renderer_id

    def GetRendererSetting(self, key):
        return self.settings.get(key)

    def SetRendererSetting(self, key, value):
        self.writes.append((key, value))
        self.settings[key] = value


class UsdviewSelectionPluginTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QtWidgets.QApplication.instance() or QtWidgets.QApplication([])

    def test_selection_wire_skips_pseudoroot_and_preserves_source_indices(self):
        records = prismUsdview.selection_records({
            Sdf.Path.absoluteRootPath: -1,
            Sdf.Path("/World/Instancer"): {7, 2},
            Sdf.Path("/World/AllInstances"): -1,
        })
        self.assertEqual(records, Vt.StringArray([
            "/World/AllInstances\t-1",
            "/World/Instancer\t2,7",
        ]))

    def test_empty_selection_becomes_empty_array(self):
        self.assertEqual(
            prismUsdview.selection_records({Sdf.Path.absoluteRootPath: -1}),
            Vt.StringArray(),
        )

    def test_startup_color_correction(self):
        start = prismUsdview.startup_color_correction
        ocio = {"OCIO": "ocio://studio-config-latest"}
        env = prismUsdview.COLOR_CORRECTION_ENV
        # Unset (a plain usdview with the extension on its plug-in path):
        # usdview's saved mode, untouched, whether $OCIO is set or not.
        for saved in ("sRGB", "disabled", "openColorIO"):
            self.assertEqual(start(saved, ocio), saved)
            self.assertEqual(start(saved, {}), saved)
            self.assertEqual(start(saved, dict(ocio, **{env: "  "})), saved)
        # The launchers' openColorIO, whatever usdview saved.
        self.assertEqual(start("sRGB", dict(ocio, **{env: "openColorIO"})), "openColorIO")
        self.assertEqual(start("disabled", dict(ocio, **{env: "openColorIO"})), "openColorIO")
        # Without $OCIO a requested or saved openColorIO becomes sRGB.
        self.assertEqual(start("sRGB", {env: "openColorIO"}), "sRGB")
        self.assertEqual(start("openColorIO", {env: "saved"}), "sRGB")
        # Explicit choices (case-insensitive) and keeping the saved mode.
        self.assertEqual(start("openColorIO", dict(ocio, **{env: "srgb"})), "sRGB")
        self.assertEqual(start("sRGB", dict(ocio, **{env: "saved"})), "sRGB")
        self.assertEqual(start("openColorIO", dict(ocio, **{env: "Saved"})), "openColorIO")
        # An unknown value keeps the saved mode.
        self.assertEqual(start("sRGB", dict(ocio, **{env: "bogus"})), "sRGB")

    def test_startup_default_dome_light(self):
        start = prismUsdview.startup_default_dome_light
        env = prismUsdview.DEFAULT_DOME_ENV
        # Unset or saved: usdview's saved state.
        self.assertFalse(start(False, {}))
        self.assertTrue(start(True, {}))
        self.assertFalse(start(False, {env: "saved"}))
        self.assertTrue(start(True, {env: "Saved"}))
        # The launchers' on, and off.
        for on in ("on", "ON", "1", "true", "yes"):
            self.assertTrue(start(False, {env: on}))
        for off in ("off", "OFF", "0", "false", "no"):
            self.assertFalse(start(True, {env: off}))
        # An unknown value keeps the saved state.
        self.assertFalse(start(False, {env: "bogus"}))
        self.assertTrue(start(True, {env: "bogus"}))

    def test_startup_ocio_view(self):
        view = prismUsdview.startup_ocio_view
        studio = {"OCIO": "ocio://studio-config-latest"}
        # The config's defaults (the studio config's ACES 2.0 SDR view).
        self.assertIsNone(view(studio))
        self.assertIsNone(view({"OCIO": "C:/configs/show.ocio"}))
        self.assertIsNone(view(dict(studio, PRISM_USDVIEW_OCIO_VIEW="default")))
        self.assertIsNone(view(dict(studio, PRISM_USDVIEW_OCIO_DISPLAY="P3")))
        self.assertEqual(view(dict(studio, PRISM_USDVIEW_OCIO_VIEW="Un-tone-mapped")),
                         ("sRGB - Display", "Un-tone-mapped"))
        self.assertEqual(view(dict(studio, PRISM_USDVIEW_OCIO_VIEW="Raw")),
                         ("sRGB - Display", "Raw"))
        self.assertEqual(
            view({"OCIO": "x.ocio", "PRISM_USDVIEW_OCIO_DISPLAY": "P3",
                  "PRISM_USDVIEW_OCIO_VIEW": "Film"}), ("P3", "Film"))

    def _register_with(self, environ, mode="sRGB", dome=False, view=""):
        class ViewSettings:
            colorCorrectionMode = mode
            showHUD = False
            ocioSettings = type("OCIOSettings", (), {"view": view})()
            ocio = None
            domeLightEnabled = dome

            def setOcioSettings(self, colorSpace="", display="", view=""):
                self.ocio = (display, view)

        window = QtWidgets.QWidget()
        api = _Api(window, {})
        api.dataModel.viewSettings = ViewSettings()
        container = prismUsdview.PrismContainer()
        names = (prismUsdview.COLOR_CORRECTION_ENV, prismUsdview.OCIO_VIEW_ENV,
                 prismUsdview.OCIO_DISPLAY_ENV, prismUsdview.DEFAULT_DOME_ENV, "OCIO")
        with mock.patch.dict(prismUsdview.os.environ, {}):
            for name in names:
                prismUsdview.os.environ.pop(name, None)
            prismUsdview.os.environ.update(environ)
            container.registerPlugins(_Registry(), api)
        container._bridge._timer.stop()
        container._hud._timer.stop()
        window.close()
        return api.dataModel.viewSettings

    def test_register_plugins_sets_the_launcher_startup_mode(self):
        # What the PrismRT launchers set (run_usdview, the package's usdview).
        settings = self._register_with({
            "OCIO": "ocio://studio-config-latest",
            prismUsdview.COLOR_CORRECTION_ENV: "openColorIO",
            prismUsdview.DEFAULT_DOME_ENV: "on"})
        self.assertEqual(settings.colorCorrectionMode, "openColorIO")
        # usdview's default dome light starts enabled; the menu entry (the
        # setting) is then the user's for the session.
        self.assertTrue(settings.domeLightEnabled)
        settings.domeLightEnabled = False
        self.assertFalse(settings.domeLightEnabled)
        # The launchers' view fills an unset view only.
        settings = self._register_with({
            "OCIO": "ocio://studio-config-latest",
            prismUsdview.COLOR_CORRECTION_ENV: "openColorIO",
            prismUsdview.OCIO_VIEW_ENV: "Un-tone-mapped"})
        self.assertEqual(settings.ocio, ("sRGB - Display", "Un-tone-mapped"))
        settings = self._register_with({
            "OCIO": "ocio://studio-config-latest",
            prismUsdview.COLOR_CORRECTION_ENV: "openColorIO",
            prismUsdview.OCIO_VIEW_ENV: "Un-tone-mapped"}, view="Raw")
        self.assertIsNone(settings.ocio)

    def _start_with_config(self, uri, choice, bindings=True, mode="sRGB"):
        """The mode and view that a launcher's usdview starts with."""
        module = mock.Mock(wraps=PyOpenColorIO, ROLE_SCENE_LINEAR="scene_linear") if bindings else None
        if bindings:
            module.GetCurrentConfig = lambda: PyOpenColorIO.Config.CreateFromFile(uri)
        with mock.patch.dict(sys.modules, {"PyOpenColorIO": module}):
            settings = self._register_with(
                {"OCIO": uri, prismUsdview.COLOR_CORRECTION_ENV: "openColorIO", **choice}, mode=mode)
        return settings.colorCorrectionMode, settings.ocio

    @staticmethod
    def _write_config(folder, name, **views):
        """A config whose display has these views, each with a colour space of its own."""
        (folder / "film.spi1d").write_text(
            "Version 1\nFrom 0.0 1.0\nLength 3\nComponents 1\n{\n0.0\n0.8\n1.0\n}\n", encoding="ascii")
        path = folder / name
        path.write_text(
            "ocio_profile_version: 2\nsearch_path: .\nroles: {default: linear, scene_linear: linear}\n"
            "displays:\n  Screen:\n" +
            "".join("    - !<View> {name: %s, colorspace: space_%d}\n" % (view, i) for i, view in enumerate(views)) +
            "colorspaces:\n  - !<ColorSpace> {name: linear}\n" +
            "".join("  - !<ColorSpace> {name: space_%d, %s}\n" % (i, space) for i, space in enumerate(views.values())),
            encoding="ascii")
        return str(path)

    TABLE = "from_scene_reference: !<FileTransform> {src: film.spi1d, interpolation: linear}"
    CURVE = "from_scene_reference: !<ExponentTransform> {value: 2.2, direction: inverse}"
    LOG = "from_scene_reference: !<LogTransform> {base: 10}"

    def test_launcher_start_avoids_views_openusd_cannot_display(self):
        plain = ("sRGB - Display", "Un-tone-mapped")
        with tempfile.TemporaryDirectory() as folder:
            table = self._write_config(Path(folder), "table.ocio", Film=self.TABLE)
            curve = self._write_config(Path(folder), "curve.ocio", Film=self.CURVE)
            # The user's config, the variables set beside it, and the mode and view at start.
            cases = (("ocio://studio-config-latest", {}, "openColorIO", plain),
                     ("ocio://studio-config-latest", {prismUsdview.OCIO_VIEW_ENV: "default"}, "openColorIO", None),
                     ("ocio://cg-config-v1.0.0_aces-v1.3_ocio-v2.1", {}, "openColorIO", None),
                     (table, {}, "sRGB", None),
                     (curve, {}, "openColorIO", None))
            for uri, choice, mode, view in cases:
                for bindings in (True, False) if PyOpenColorIO else (False,):
                    with self.subTest(config=uri, choice=choice, bindings=bindings):
                        self.assertEqual(self._start_with_config(uri, choice, bindings), (mode, view))

    def test_saved_mode_stays_when_no_view_can_be_shown(self):
        saved, studio = {prismUsdview.COLOR_CORRECTION_ENV: "saved"}, "ocio://studio-config-latest"
        plain = ("sRGB - Display", "Un-tone-mapped")
        with tempfile.TemporaryDirectory() as folder:
            table = self._write_config(Path(folder), "table.ocio", Film=self.TABLE)
            for bindings in (True, False) if PyOpenColorIO else (False,):
                with self.subTest(bindings=bindings):
                    with mock.patch.object(Tf, "Warn") as warn:
                        self.assertEqual(self._start_with_config(table, saved, bindings, "openColorIO"),
                                         ("openColorIO", None))
                    warn.assert_called_once()
                    self.assertIn("may be black", warn.call_args.args[0])
                    # usdview does not save the view, so that one may change.
                    self.assertEqual(self._start_with_config(studio, saved, bindings, "openColorIO"), ("openColorIO", plain))
                    self.assertEqual(self._start_with_config(table, saved, bindings, "disabled"), ("disabled", None))

    @unittest.skipUnless(PyOpenColorIO, "OpenColorIO's Python bindings are missing")
    def test_replacement_view_is_neither_data_nor_log(self):
        encoded_log, data = "encoding: log, " + self.LOG, "isdata: true"
        cases = (({"Flat": encoded_log}, None),
                 ({"Log": self.LOG}, None),
                 ({"Values": data}, None),
                 ({"Missing": self.TABLE.replace("film", "missing")}, None),
                 ({"Flat": encoded_log, "Values": data, "Plain": self.CURVE}, "Plain"),
                 ({"Plain": self.CURVE, "Un-tone-mapped": self.CURVE}, "Un-tone-mapped"))
        with tempfile.TemporaryDirectory() as folder:
            for i, (others, expected) in enumerate(cases):
                uri = self._write_config(Path(folder), "case%d.ocio" % i, Film=self.TABLE, **others)
                with self.subTest(views=list(others)):
                    self.assertEqual(self._start_with_config(uri, {}),
                                     ("openColorIO", ("Screen", expected)) if expected else ("sRGB", None))

    def test_register_plugins_keeps_saved_preferences(self):
        # A plain usdview with the extension on its plug-in path (no launcher
        # variables), Storm or PrismRT: the saved colour correction mode and
        # default dome light are left alone, with or without $OCIO.
        for environ in ({}, {"OCIO": "ocio://studio-config-latest"}):
            for mode in ("sRGB", "disabled", "openColorIO"):
                for dome in (False, True):
                    settings = self._register_with(environ, mode=mode, dome=dome)
                    self.assertEqual(settings.colorCorrectionMode, mode)
                    self.assertEqual(settings.domeLightEnabled, dome)
                    self.assertIsNone(settings.ocio)

    def test_container_supports_usdview_ui_configuration(self):
        # PluginContainer's default implementation raises NotImplementedError.
        prismUsdview.PrismContainer().configureView(
            _Registry(), _Builder())

    def test_plug_registry_discovers_and_loads_container(self):
        plugin_dir = Path(__file__).resolve().parents[2] / "tools" / "usdview_plugins" / "prismUsdview"
        registry = Plug.Registry()
        registry.RegisterPlugins(str(plugin_dir))

        container_type = Tf.Type.FindByName("prismUsdview.PrismContainer")
        self.assertTrue(container_type)
        self.assertEqual(
            registry.GetPluginForType(container_type).name,
            "prismUsdview",
        )
        registry.GetPluginForType(container_type).Load()
        derived = Tf.Type.FindByName("pxr.Usdviewq.plugin.PluginContainer")
        self.assertIn(container_type, registry.GetAllDerivedTypes(derived))

    def test_sync_only_writes_prism_and_replays_after_renderer_recreation(self):
        window = QtWidgets.QWidget()
        instancer_path = Sdf.Path("/World/Instancer")
        api = _Api(window, {instancer_path: {2, 0}})
        prism_view = _FakeStageView(window, prismUsdview.RENDERER)
        other_view = _FakeStageView(window, "HdStormRendererPlugin")

        with mock.patch.object(prismUsdview, "StageView", _FakeStageView):
            bridge = prismUsdview._SelectionBridge(api)
            bridge._timer.stop()
            bridge.sync()
            expected = Vt.StringArray(["/World/Instancer\t0,2"])
            self.assertEqual(prism_view.GetRendererSetting(prismUsdview.SETTING), expected)
            self.assertEqual(len(prism_view.writes), 1)
            self.assertEqual(other_view.writes, [])

            # Simulate replacing the backend while keeping the StageView and
            # renderer plugin ID. The newly created renderer has default state.
            prism_view.settings[prismUsdview.SETTING] = Vt.StringArray()
            bridge.sync()
            self.assertEqual(prism_view.GetRendererSetting(prismUsdview.SETTING), expected)
            self.assertEqual(len(prism_view.writes), 2)
            self.assertEqual(other_view.writes, [])

            bridge.deleteLater()
            window.close()

    def test_ocio_input_follows_the_reported_aov_space(self):
        update = prismUsdview.ocio_input_update
        self.assertIsNone(update(None, "", ""))
        self.assertEqual(update("Linear Rec.709 (sRGB)", "", ""), "Linear Rec.709 (sRGB)")
        # Already set, or already followed (the user's menu choice stays).
        self.assertIsNone(update("ACEScg", "", "ACEScg"))
        self.assertIsNone(update("ACEScg", "ACEScg", "Raw"))
        self.assertEqual(update("ACEScg", "Linear Rec.709 (sRGB)", "Raw"), "ACEScg")

        class ViewSettings:
            def __init__(self):
                self.ocioSettings = type("OCIOSettings", (), {"colorSpace": ""})()
                self.calls = []

            def setOcioSettings(self, colorSpace="", display="", view=""):
                self.calls.append((colorSpace, display, view))
                self.ocioSettings.colorSpace = colorSpace

        window = QtWidgets.QWidget()
        api = _Api(window, {})
        api.dataModel.viewSettings = ViewSettings()
        prism_view = _FakeStageView(window, prismUsdview.RENDERER)
        prism_view.settings[prismUsdview.AOV_COLOR_SPACE] = "Linear Rec.709 (sRGB)"
        with mock.patch.object(prismUsdview, "StageView", _FakeStageView):
            bridge = prismUsdview._SelectionBridge(api)
            bridge._timer.stop()
            bridge.sync()
            bridge.sync()
            # Only the input colour space: display and view stay usdview's.
            self.assertEqual(api.dataModel.viewSettings.calls, [("Linear Rec.709 (sRGB)", "", "")])
            prism_view.settings[prismUsdview.AOV_COLOR_SPACE] = "ACEScg"
            bridge.sync()
            self.assertEqual(api.dataModel.viewSettings.ocioSettings.colorSpace, "ACEScg")
            bridge.deleteLater()
            window.close()

    def test_meters_per_unit_update_follows_the_stage(self):
        update = prismUsdview.meters_per_unit_update
        # A new renderer (unset) takes the stage's value.
        self.assertEqual(update(0.01, None, None), 0.01)
        self.assertEqual(update(1.0, 0.0, None), 1.0)
        # Already the stage's.
        self.assertIsNone(update(0.01, 0.01, 0.01))
        # A value set by hand stays while the stage keeps its value ...
        self.assertIsNone(update(0.01, 1.0, 0.01))
        # ... and the stage's new value replaces it.
        self.assertEqual(update(0.1, 1.0, 0.01), 0.1)
        self.assertIsNone(update(0.0, 0.0, None))

    def test_backdrop_up_axis_update_follows_the_stage(self):
        update = prismUsdview.backdrop_up_axis_update
        # A new renderer (the delegate's y) takes the stage's axis.
        self.assertEqual(update("Z", "y", None), "z")
        self.assertIsNone(update("Y", "y", None))
        # Set by hand: kept while the stage keeps its axis ...
        self.assertIsNone(update("z", "y", "z"))
        # ... and replaced when it changes.
        self.assertEqual(update("y", "z", "z"), "y")
        self.assertEqual(update("y", "y", "z"), None)
        self.assertIsNone(update("", "y", None))

    def test_sync_sets_the_stage_up_axis(self):
        window = QtWidgets.QWidget()
        api = _Api(window, {})
        api.stage = Usd.Stage.CreateInMemory()
        UsdGeom.SetStageUpAxis(api.stage, UsdGeom.Tokens.z)
        prism_view = _FakeStageView(window, prismUsdview.RENDERER)
        with mock.patch.object(prismUsdview, "StageView", _FakeStageView):
            bridge = prismUsdview._SelectionBridge(api)
            bridge._timer.stop()
            bridge.sync()
            self.assertEqual(prism_view.GetRendererSetting(prismUsdview.BACKDROP_UP_AXIS), "z")
            UsdGeom.SetStageUpAxis(api.stage, UsdGeom.Tokens.y)
            bridge.sync()
            self.assertEqual(prism_view.GetRendererSetting(prismUsdview.BACKDROP_UP_AXIS), "y")
            bridge.deleteLater()
            window.close()

    def test_sync_sets_the_stage_meters_per_unit(self):
        window = QtWidgets.QWidget()
        api = _Api(window, {})
        api.stage = Usd.Stage.CreateInMemory()
        prism_view = _FakeStageView(window, prismUsdview.RENDERER)
        other_view = _FakeStageView(window, "HdStormRendererPlugin")
        with mock.patch.object(prismUsdview, "StageView", _FakeStageView):
            bridge = prismUsdview._SelectionBridge(api)
            bridge._timer.stop()
            bridge.sync()
            # Unauthored: USD's 0.01.
            self.assertAlmostEqual(prism_view.GetRendererSetting(prismUsdview.METERS_PER_UNIT), 0.01)
            UsdGeom.SetStageMetersPerUnit(api.stage, 1.0)
            bridge.sync()
            self.assertEqual(prism_view.GetRendererSetting(prismUsdview.METERS_PER_UNIT), 1.0)
            # Set by hand: kept.
            prism_view.settings[prismUsdview.METERS_PER_UNIT] = 0.5
            bridge.sync()
            self.assertEqual(prism_view.GetRendererSetting(prismUsdview.METERS_PER_UNIT), 0.5)
            self.assertEqual(other_view.writes, [])
            bridge.deleteLater()
            window.close()

    def test_first_empty_sync_writes_authoritative_empty_array(self):
        window = QtWidgets.QWidget()
        api = _Api(window, {Sdf.Path.absoluteRootPath: -1})
        prism_view = _FakeStageView(window, prismUsdview.RENDERER)

        with mock.patch.object(prismUsdview, "StageView", _FakeStageView):
            bridge = prismUsdview._SelectionBridge(api)
            bridge._timer.stop()
            bridge.sync()
            self.assertEqual(prism_view.GetRendererSetting(prismUsdview.SETTING), Vt.StringArray())
            self.assertEqual(prism_view.writes, [(prismUsdview.SETTING, Vt.StringArray())])
            bridge.sync()
            self.assertEqual(len(prism_view.writes), 1)
            bridge.deleteLater()
            window.close()


class _Engine:
    def __init__(self, stats):
        self.stats = stats
        self.calls = 0

    def GetRenderStats(self):
        self.calls += 1
        if isinstance(self.stats, Exception):
            raise self.stats
        return self.stats


class _HudView(_FakeStageView):
    def __init__(self, parent, renderer_id, stats, converged):
        super().__init__(parent, renderer_id)
        self._renderer = _Engine(stats)
        self.converged = converged
        self.resize(400, 300)

    def IsRendererConverged(self):
        return self.converged


def _hud_x(view, label):
    # usdview's top-right group, further left for text too wide for it (the fonts differ).
    return min(view.width() - 160, view.width() - label.width() - 2)


class UsdviewSampleHudTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QtWidgets.QApplication.instance() or QtWidgets.QApplication([])

    def test_hud_text_refining_converged_and_adaptive(self):
        self.assertEqual(prismUsdview.hud_text(512, 2048, False),
                         ("512 / 2048", "refining"))
        self.assertEqual(prismUsdview.hud_text(2048, 2048, True),
                         ("2048 / 2048", "converged"))
        # Adaptive early-out: converged below the target.
        self.assertEqual(prismUsdview.hud_text(300, 2048, True),
                         ("300 / 2048", "converged"))

    def test_hud_text_degrades_without_stats(self):
        self.assertEqual(prismUsdview.hud_text(None, None, True),
                         (None, "converged"))
        self.assertEqual(prismUsdview.hud_text(None, 64, False),
                         (None, "refining"))
        self.assertEqual(prismUsdview.hud_text(7, None, False),
                         ("7", "refining"))
        self.assertEqual(prismUsdview.hud_text(7, 0, False), ("7", "refining"))

    def test_device_line_names_gpu_and_flags_fallback(self):
        self.assertEqual(prismUsdview.device_line({}), None)
        self.assertEqual(
            prismUsdview.device_line({"prismDevice": "vulkan: NVIDIA GeForce RTX 4070 Ti"}),
            (" Device: vulkan (RTX 4070 Ti)", "normal"))
        self.assertEqual(prismUsdview.device_line({"prismDevice": "cpu"}),
                         (" Device: cpu", "normal"))
        self.assertEqual(
            prismUsdview.device_line({
                "prismDevice": "cpu (Vulkan fallback: kernel too large)"}),
            (" Device: cpu (Vulkan fallback: kernel too large)", "warning"))

    def test_shader_line_warns_about_failed_gpu_shaders(self):
        self.assertEqual(prismUsdview.shader_line({}), None)
        self.assertEqual(prismUsdview.shader_line({"prismGpuShaderFailures": 0}), None)
        failed = {"prismGpuShaderFailures": 2,
                  "prismGpuShaderFailure": "PrismRT Vulkan: cannot build the light AOV kernel",
                  "prismPhase": "rendering",
                  "prismDevice": "vulkan: NVIDIA GeForce RTX 4070 Ti"}
        self.assertEqual(
            prismUsdview.shader_line(failed),
            ("Shaders: 2 failed: PrismRT Vulkan: cannot build the light AOV kernel", "warning"))
        long = dict(failed, prismGpuShaderFailure="x" * 200)
        self.assertEqual(len(prismUsdview.shader_line(long)[0]), len("Shaders: 2 failed: ") + 100)
        # Right after the device line, whatever the state.
        self.assertEqual(
            [t for t, _ in prismUsdview.hud_lines(failed, 40, 256, False)][:2],
            [" Device: vulkan (RTX 4070 Ti)",
             "Shaders: 2 failed: PrismRT Vulkan: cannot build the light AOV kernel"])

    def test_cpu_preview_keeps_gpu_phase_and_counts_samples(self):
        preview = {"prismPhase": "kernel", "prismPhaseSeconds": 12.4,
                   "prismDevice": "cpu (preview while the GPU prepares)",
                   "prismGpuPreview": True}
        self.assertEqual(
            prismUsdview.device_line(preview),
            (" Device: cpu (preview while the GPU prepares)", "normal"))
        self.assertEqual(
            prismUsdview.hud_lines(preview, 17, 256, False),
            [(" Device: cpu (preview while the GPU prepares)", "normal"),
             (" Status: Compiling GPU kernel... 12 s", "busy"),
             ("Samples: 17 / 256", "normal")])
        # No samples yet, or an ordinary busy renderer: the phase lines alone.
        self.assertEqual(
            [t for t, _ in prismUsdview.hud_lines(preview, 0, 256, False)],
            [" Device: cpu (preview while the GPU prepares)",
             " Status: Compiling GPU kernel... 12 s"])
        plain = dict(preview, prismGpuPreview=False)
        self.assertEqual(len(prismUsdview.hud_lines(plain, 17, 256, False)), 2)
        # After the handover the GPU is named and the status line is gone.
        done = {"prismPhase": "rendering", "prismGpuPreview": False,
                "prismDevice": "vulkan: NVIDIA GeForce RTX 4070 Ti"}
        self.assertEqual(
            prismUsdview.hud_lines(done, 40, 256, False),
            [(" Device: vulkan (RTX 4070 Ti)", "normal"),
             ("Samples: 40 / 256", "normal"), ("  State: refining", "normal")])

    def test_phase_lines_for_each_phase(self):
        def lines(**stats):
            return prismUsdview.phase_lines(stats)

        self.assertEqual(lines(), [])  # older renderer: no phase statistics
        self.assertEqual(lines(prismPhase="rendering"), [])
        self.assertEqual(lines(prismPhase="idle"),
                         [(" Status: Preparing...", "busy")])
        self.assertEqual(
            lines(prismPhase="loading", prismMeshesDone=3, prismMeshesTotal=10),
            [(" Status: Loading scene (meshes 3 / 10)", "busy")])
        self.assertEqual(lines(prismPhase="loading"),
                         [(" Status: Loading scene...", "busy")])
        self.assertEqual(
            lines(prismPhase="materials", prismMaterialsDone=12,
                  prismMaterialsTotal=35),
            [(" Status: Compiling materials 12 / 35", "busy")])
        self.assertEqual(
            lines(prismPhase="materials", prismMaterialsDone=12,
                  prismMaterialsTotal=35, prismPhaseSeconds=7.9),
            [(" Status: Compiling materials 12 / 35 7 s", "busy")])
        self.assertEqual(
            lines(prismPhase="textures", prismTexturesDone=1, prismTexturesTotal=4),
            [(" Status: Preparing textures 1 / 4", "busy")])
        # Cold kernel compiles are long: elapsed time from the first second.
        self.assertEqual(
            lines(prismPhase="kernel", prismPhaseSeconds=42.2,
                  prismPhaseDetail="DXC to SPIR-V, 9 MDL programs, 310 KB HLSL"),
            [(" Status: Compiling GPU kernel... 42 s", "busy"),
             (" " * 9 + "DXC to SPIR-V, 9 MDL programs, 310 KB HLSL", "busy")])
        self.assertEqual(
            lines(prismPhase="upload", prismPhaseDetail="images",
                  prismUploadDone=5, prismUploadTotal=20),
            [(" Status: Uploading to GPU (images) 5 / 20", "busy")])
        self.assertEqual(
            lines(prismPhase="upload", prismPhaseDetail="acceleration structures",
                  prismUploadDone=0, prismUploadTotal=0),
            [(" Status: Uploading to GPU (acceleration structures)", "busy")])
        self.assertEqual(
            lines(prismPhase="error", prismError="scene conversion failed: x"),
            [(" Status: Error: scene conversion failed: x", "warning")])

    def test_overlapping_phases_show_secondary_counters(self):
        stats = {"prismPhase": "materials", "prismMaterialsDone": 2,
                 "prismMaterialsTotal": 35,
                 "prismActivePhases": "loading,materials,textures",
                 "prismTexturesDone": 4, "prismTexturesTotal": 20,
                 "prismMeshesDone": 5, "prismMeshesTotal": 5}
        self.assertEqual(prismUsdview.phase_lines(stats), [
            (" Status: Compiling materials 2 / 35", "busy"),
            (" " * 9 + "textures 4 / 20", "busy")])  # finished meshes omitted

    def test_hud_lines_switch_from_phase_to_samples(self):
        busy = {"prismPhase": "kernel", "prismDevice": "vulkan: AMD Radeon RX 7900",
                "numCompletedSamples": 0, "targetSamples": 256}
        self.assertEqual(
            [t for t, _ in prismUsdview.hud_lines(busy, 0, 256, False)],
            [" Device: vulkan (RX 7900)", " Status: Compiling GPU kernel..."])
        done = dict(busy, prismPhase="rendering",
                    prismDevice="cpu (Vulkan fallback: kernel too large)")
        lines = prismUsdview.hud_lines(done, 300, 2048, True)
        self.assertEqual(
            lines,
            [(" Device: cpu (Vulkan fallback: kernel too large)", "warning"),
             ("Samples: 300 / 2048", "normal"), ("  State: converged", "converged")])
        # Without phase statistics the original two lines remain.
        self.assertEqual(prismUsdview.hud_lines({}, 7, 64, False),
                         [("Samples: 7 / 64", "normal"), ("  State: refining", "normal")])

    def test_hud_lines_show_adaptive_progress(self):
        # While adaptive sampling has stopped some pixels, the overall
        # progress follows the sample count; not once converged.
        adaptive = {"prismPhase": "rendering", "activePixelFraction": 0.25, "percentDone": 81.4}
        self.assertEqual(prismUsdview.hud_lines(adaptive, 312, 2048, False),
                         [("Samples: 312 / 2048 (81%)", "normal"), ("  State: refining", "normal")])
        self.assertEqual(prismUsdview.hud_lines(dict(adaptive, percentDone=100.0), 312, 2048, True)[0],
                         ("Samples: 312 / 2048", "normal"))
        self.assertEqual(prismUsdview.hud_lines(dict(adaptive, activePixelFraction=1.0), 40, 2048, False)[0],
                         ("Samples: 40 / 2048", "normal"))

    def test_texture_streaming_line(self):
        self.assertIsNone(prismUsdview.texture_line({}))
        self.assertIsNone(prismUsdview.texture_line({"prismTextureStreaming": False}))
        stats = {"prismPhase": "rendering", "prismTextureStreaming": True,
                 "prismTextureResidentMiB": 411.6, "prismTextureBudgetMiB": 5355.2,
                 "prismTexturesPending": 12, "prismTexturesBelowRequested": 0}
        self.assertEqual(prismUsdview.texture_line(stats),
                         ("Texture: 412 / 5355 MiB, 12 pending", "busy"))
        settled = dict(stats, prismTexturesPending=0)
        self.assertEqual(prismUsdview.texture_line(settled), ("Texture: 412 / 5355 MiB", "normal"))
        limited = dict(settled, prismTexturesBelowRequested=7)
        self.assertEqual(prismUsdview.texture_line(limited),
                         ("Texture: 412 / 5355 MiB, 7 below requested", "warning"))
        self.assertEqual(prismUsdview.hud_lines(settled, 9, 64, False),
                         [("Texture: 412 / 5355 MiB", "normal"), ("Samples: 9 / 64", "normal"),
                          ("  State: refining", "normal")])

    def test_overlay_shows_phase_and_device_colors(self):
        window, hud, view = self._hud({
            "prismPhase": "materials", "prismMaterialsDone": 12,
            "prismMaterialsTotal": 35,
            "prismDevice": "cpu (Vulkan fallback: kernel too large)",
            "numCompletedSamples": 0, "targetSamples": 256})
        label = hud._labels[view]
        self.assertEqual(label.lines(), [
            (" Device: cpu (Vulkan fallback: kernel too large)",
             prismUsdview._WARNING_COLOR),
            (" Status: Compiling materials 12 / 35", prismUsdview._BUSY_COLOR)])
        view._renderer.stats = {
            "prismPhase": "rendering", "prismDevice": "vulkan: NVIDIA GeForce RTX 4070 Ti",
            "numCompletedSamples": 8, "targetSamples": 256}
        hud._stats_cache.clear()
        hud.refresh()
        self.assertEqual([text for text, _ in label.lines()], [
            " Device: vulkan (RTX 4070 Ti)", "Samples: 8 / 256", "  State: refining"])
        window.close()

    def _hud(self, stats, converged=False, renderer=None, show=True):
        window = QtWidgets.QWidget()
        window.resize(400, 300)
        api = _Api(window, {})
        api.dataModel.viewSettings = type("ViewSettings", (), {"showHUD": show})()
        view = _HudView(window, renderer or prismUsdview.RENDERER, stats, converged)
        window.show()
        patcher = mock.patch.object(prismUsdview, "StageView", _HudView)
        patcher.start()
        self.addCleanup(patcher.stop)
        hud = prismUsdview._SampleHud(api)
        hud._timer.stop()
        hud.refresh()
        return window, hud, view

    def test_overlay_shows_progress_and_converged_state(self):
        window, hud, view = self._hud({
            "numCompletedSamples": 512, "targetSamples": 2048})
        label = hud._labels[view]
        self.assertTrue(label.isVisible())
        self.assertEqual([text for text, _ in label.lines()],
                         ["Samples: 512 / 2048", "  State: refining"])
        # Below usdview's Hydra line, aligned with its top-right group.
        self.assertEqual(label.geometry().x(), _hud_x(view, label))
        self.assertGreater(label.geometry().y(), 14 + 15)
        self.assertTrue(label.testAttribute(
            prismUsdview._enum(prismUsdview.QtCore.Qt, "WidgetAttribute",
                               "WA_TransparentForMouseEvents")))

        view.converged = True
        view._renderer.stats = {"numCompletedSamples": 300, "targetSamples": 2048}
        hud._stats_cache.clear()
        hud.refresh()
        self.assertEqual(label.lines()[1][0], "  State: converged")
        self.assertEqual(label.lines()[0][0], "Samples: 300 / 2048")
        self.assertEqual(label.lines()[1][1], prismUsdview._CONVERGED_COLOR)
        window.close()

    def test_overlay_hides_and_survives_missing_stats(self):
        window, hud, view = self._hud({})
        self.assertEqual([t for t, _ in hud._labels[view].lines()],
                         ["  State: refining"])
        window.close()
        window, hud, view = self._hud(RuntimeError("no stats"), converged=True)
        self.assertEqual([t for t, _ in hud._labels[view].lines()],
                         ["  State: converged"])
        window.close()

        for kwargs in ({"show": False}, {"renderer": "HdStormRendererPlugin"}):
            window, hud, view = self._hud({"completedSamples": 1}, **kwargs)
            self.assertFalse(hud._labels[view].isVisible(), kwargs)
            window.close()

        window, hud, view = self._hud({"completedSamples": 1})
        view._renderPauseState = True
        hud.refresh()
        self.assertFalse(hud._labels[view].isVisible())
        window.close()

    def test_stats_are_read_at_most_ten_times_per_second(self):
        window, hud, view = self._hud({"numCompletedSamples": 1})
        before = view._renderer.calls
        for _ in range(5):
            hud.refresh()
        self.assertEqual(view._renderer.calls, before)
        window.close()

    def test_resize_repositions_overlay(self):
        window, hud, view = self._hud({"numCompletedSamples": 1})
        label = hud._labels[view]
        view.resize(640, 300)
        hud.eventFilter(view, QtCore_event("Resize"))
        self.assertEqual(label.geometry().x(), _hud_x(view, label))
        window.close()


class UsdviewEnvironmentTest(unittest.TestCase):
    """Prism > Environment...: the dome lives only in the session layer."""

    @classmethod
    def setUpClass(cls):
        cls.app = QtWidgets.QApplication.instance() or QtWidgets.QApplication([])

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.hdr = os.path.join(self.dir.name, "sky.hdr").replace("\\", "/")
        open(self.hdr, "wb").close()

    def _stage(self, up="Y", dome=False):
        path = os.path.join(self.dir.name, "asset_%s_%d.usda" % (up, dome))
        layer = Sdf.Layer.CreateNew(path)
        stage = Usd.Stage.Open(layer)
        UsdGeom.SetStageUpAxis(stage, up)
        UsdGeom.Sphere.Define(stage, "/World/Ball")
        if dome:
            UsdLux.DomeLight.Define(stage, "/World/StageDome")
        layer.Save()
        self.before = layer.ExportToString()
        # usdview opens the stage with a session layer.
        return Usd.Stage.Open(path)

    def test_authors_dome_in_session_layer_only(self):
        stage = self._stage("Y")
        environment = prismUsdview.environment
        environment.set_environment(stage, self.hdr, 2.0, 0.5, 30.0)
        light = UsdLux.DomeLight(stage.GetPrimAtPath("/__PrismEnvironment"))
        self.assertTrue(light)
        self.assertEqual(light.GetTextureFileAttr().Get().path, self.hdr)
        self.assertEqual(light.GetTextureFormatAttr().Get(), UsdLux.Tokens.latlong)
        self.assertAlmostEqual(light.GetIntensityAttr().Get(), 2.0)
        self.assertAlmostEqual(light.GetExposureAttr().Get(), 0.5)
        ops = UsdGeom.Xformable(light.GetPrim()).GetOrderedXformOps()
        self.assertEqual([op.GetOpType() for op in ops], [UsdGeom.XformOp.TypeRotateY])
        self.assertAlmostEqual(ops[0].Get(), 30.0)
        self.assertIsNotNone(
            stage.GetSessionLayer().GetPrimAtPath("/__PrismEnvironment"))
        # The asset layer is untouched, in memory and on disk.
        root = stage.GetRootLayer()
        self.assertFalse(root.dirty)
        self.assertIsNone(root.GetPrimAtPath("/__PrismEnvironment"))
        self.assertEqual(root.ExportToString(), self.before)
        with open(root.realPath, newline="") as f:
            self.assertEqual(f.read(), self.before)

    def test_rotation_uses_the_stage_up_axis(self):
        stage = self._stage("Z")
        prismUsdview.environment.set_environment(stage, self.hdr, rotation=90.0)
        ops = UsdGeom.Xformable(
            stage.GetPrimAtPath("/__PrismEnvironment")).GetOrderedXformOps()
        self.assertEqual([op.GetOpType() for op in ops], [UsdGeom.XformOp.TypeRotateZ])
        self.assertAlmostEqual(ops[0].Get(), 90.0)

    def test_update_reuses_prim_and_single_rotate_op(self):
        stage = self._stage("Y")
        environment = prismUsdview.environment
        environment.set_environment(stage, self.hdr, 1.0, 0.0, 10.0)
        environment.set_environment(stage, self.hdr, 3.0, -1.0, 45.0)
        self.assertEqual(environment.current_settings(stage),
                         (self.hdr, 3.0, -1.0, 45.0))
        ops = UsdGeom.Xformable(
            stage.GetPrimAtPath("/__PrismEnvironment")).GetOrderedXformOps()
        self.assertEqual(len(ops), 1)

    def test_remove_restores_the_stage(self):
        stage = self._stage("Y")
        environment = prismUsdview.environment
        self.assertFalse(environment.remove_environment(stage))
        environment.set_environment(stage, self.hdr)
        self.assertTrue(environment.remove_environment(stage))
        self.assertFalse(stage.GetPrimAtPath("/__PrismEnvironment").IsValid())
        self.assertIsNone(environment.current_settings(stage))
        self.assertEqual(stage.GetSessionLayer().ExportToString().count("def "), 0)
        self.assertEqual(stage.GetRootLayer().ExportToString(), self.before)

    def test_stage_domes_are_deactivated_and_restored(self):
        stage = self._stage("Y", dome=True)
        environment = prismUsdview.environment
        deactivated = environment.set_environment(stage, self.hdr)
        self.assertEqual([str(p) for p in deactivated], ["/World/StageDome"])
        self.assertFalse(stage.GetPrimAtPath("/World/StageDome").IsActive())
        self.assertEqual(environment.stage_dome_lights(stage), [])
        # Updating keeps the record, so removing still restores the dome.
        environment.set_environment(stage, self.hdr, 2.0)
        environment.remove_environment(stage)
        self.assertTrue(stage.GetPrimAtPath("/World/StageDome").IsActive())
        self.assertEqual(stage.GetSessionLayer().ExportToString().count("over "), 0)
        self.assertEqual(stage.GetRootLayer().ExportToString(), self.before)

    def test_keeping_stage_domes(self):
        stage = self._stage("Y", dome=True)
        environment = prismUsdview.environment
        environment.set_environment(stage, self.hdr, replace_stage_domes=False)
        self.assertTrue(stage.GetPrimAtPath("/World/StageDome").IsActive())
        # Switching to replace and back restores the dome.
        environment.set_environment(stage, self.hdr, replace_stage_domes=True)
        self.assertFalse(stage.GetPrimAtPath("/World/StageDome").IsActive())
        environment.set_environment(stage, self.hdr, replace_stage_domes=False)
        self.assertTrue(stage.GetPrimAtPath("/World/StageDome").IsActive())

    def test_default_dome_is_off_while_the_environment_is_on(self):
        stage = self._stage("Y")
        environment = prismUsdview.environment
        for dome in (True, False):
            hold = environment.DefaultDomeHold()
            settings = type("ViewSettings", (), {"domeLightEnabled": dome})()
            environment.set_environment(stage, self.hdr)
            hold.update(settings, stage)
            self.assertFalse(settings.domeLightEnabled)
            environment.remove_environment(stage)
            hold.update(settings, stage)
            self.assertEqual(settings.domeLightEnabled, dome)
        # Turned on by hand under an environment: it stays on.
        environment.set_environment(stage, self.hdr)
        hold.update(settings, stage)
        settings.domeLightEnabled = True
        hold.update(settings, stage)
        self.assertTrue(settings.domeLightEnabled)
        environment.remove_environment(stage)
        hold.update(settings, stage)
        self.assertTrue(settings.domeLightEnabled)

    def test_held_default_dome_is_not_saved(self):
        from pxr.Usdviewq.settings import Settings, StateSource

        class ViewSettings(StateSource):
            def __init__(self, parent):
                super().__init__(parent, "view")
                self.domeLightEnabled = self.stateProperty("domeLightEnabled", default=False)

            def onSaveState(self, state):
                state["domeLightEnabled"] = self.domeLightEnabled

        path = os.path.join(self.dir.name, "state.json")
        preferences = Settings("1", path)
        settings = ViewSettings(preferences)
        settings.domeLightEnabled = True
        stage = self._stage("Y")
        prismUsdview.environment.set_environment(stage, self.hdr)
        prismUsdview.environment.DefaultDomeHold().update(settings, stage)
        self.assertFalse(settings.domeLightEnabled)
        preferences.save()
        self.assertTrue(ViewSettings(Settings("1", path)).domeLightEnabled)

    def test_bridge_and_dialog_hold_the_default_dome(self):
        environment = prismUsdview.environment
        window = QtWidgets.QWidget()
        self.addCleanup(window.close)
        api = _Api(window, {})
        settings = api.dataModel.viewSettings = type("ViewSettings", (), {"domeLightEnabled": True})()
        api.stage = self._stage("Y")
        with mock.patch.object(environment, "default_dome", environment.DefaultDomeHold()):
            environment.set_environment(api.stage, self.hdr)
            bridge = prismUsdview._SelectionBridge(api)  # syncs once
            bridge._timer.stop()
            self.assertFalse(settings.domeLightEnabled)
            api.stage = self._stage("Z")  # another stage, without an environment
            bridge.sync()
            self.assertTrue(settings.domeLightEnabled)
            dialog = environment.dialog_class()(api)
            dialog._select(self.hdr)
            self.assertFalse(settings.domeLightEnabled)
            dialog.source.setCurrentIndex(0)  # Off
            self.assertTrue(settings.domeLightEnabled)

    def test_choices_list_usd_default_and_environment_dir_files(self):
        environment = prismUsdview.environment
        env_dir = os.path.join(self.dir.name, "hdris")
        os.makedirs(env_dir)
        for name in ("a.exr", "b.HDR", "notes.txt"):
            open(os.path.join(env_dir, name), "wb").close()
        choices = environment.environment_choices({environment.ROOTS_ENV: env_dir})
        labels = [label for label, _ in choices]
        self.assertEqual(labels[-2:], ["a.exr", "b.HDR"])
        self.assertNotIn("notes.txt", labels)
        # Without the variable only USD's default is offered: no directory of the
        # repository is searched.
        self.assertEqual([label for label, _ in environment.environment_choices({})],
                         labels[:-2])
        beach = prismUsdview.environment.usd_default_environment()
        if beach:
            self.assertEqual(labels[0], "Stinson Beach (USD default)")
            self.assertTrue(beach.endswith("StinsonBeach.hdr"))

    def test_menu_entry_is_registered(self):
        registry, builder = _Registry(), _Builder()
        container = prismUsdview.PrismContainer()
        window = QtWidgets.QWidget()
        container.registerPlugins(registry, _Api(window, {}))
        container.configureView(registry, builder)
        self.assertEqual([(n, d) for n, d, _ in registry.commands],
                         [("PrismContainer.environment", "Environment..."),
                          ("PrismContainer.renderSettings", "Render Settings...")])
        self.assertEqual(builder.menus, {"Prism": ["PrismContainer.environment",
                                                   "PrismContainer.renderSettings"]})


def QtCore_event(name):
    return prismUsdview.QtCore.QEvent(
        getattr(prismUsdview.QtCore.QEvent.Type, name))


if __name__ == "__main__":
    unittest.main()
