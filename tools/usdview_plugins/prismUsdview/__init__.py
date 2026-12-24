"""PrismRT host extension for unmodified OpenUSD's usdview.

Two roles, both built on usdview's plugin API and public StageView methods; the
extension neither patches USD nor replaces any usdview implementation.

Selection: OpenUSD's scene-index selection path loses AddSelected's instance
index (UsdImagingGLEngine::AddSelected ignores it; 26.05 and 26.08). This
extension passes the selection model's original source indices to PrismRT.

Sample HUD: while a viewport uses PrismRT, a transparent, mouse-transparent
overlay in the HUD's top-right group (under usdview's Hydra/Hgi/AOV lines)
shows the active render device (a GPU fallback in a warning colour), what the
renderer is doing while it cannot render yet (loading, compiling materials or
the GPU kernel, preparing textures, uploading; from the `prism*` render
statistics), and then the completed and target sample counts and whether the
image is still refining or has converged (including adaptive early
convergence). usdview stops
repainting once the renderer converges, so the overlay runs on its own timer.
It follows the HUD toggle and hides while the renderer is paused or stopped.

Colour correction: PrismRT's colour AOV is linear in its output space (linear
Rec.709 by default, docs/color_management.md "Output space"), which usdview's
sRGB mode shows correctly. usdview saves the mode in its state file, and the
extension leaves it alone unless PRISM_USDVIEW_COLOR_CORRECTION names a mode
(openColorIO, sRGB or disabled) to start in; the extension also loads in
sessions that never render with PrismRT. The PrismRT launchers set it to
openColorIO (and $OCIO to ocio://studio-config-latest, with the Un-tone-mapped
view, like the CLI's 8-bit images). The extension sets the OCIO input colour
space to the colour space PrismRT reports for the AOV
(prism:color:aovColorSpace) whenever that changes, so both modes are right.
In openColorIO mode the view is the saved one; without one, the config's
default (for the studio config ACES 2.0 SDR on sRGB) unless
PRISM_USDVIEW_OCIO_DISPLAY or PRISM_USDVIEW_OCIO_VIEW choose another (see
startup_ocio_view), or a launcher started usdview and OpenUSD cannot display
that one (see displayable_ocio_view).

Default dome light: usdview saves Lights > "Enable Default Dome Light" in its
state file, and the extension leaves it alone unless
PRISM_USDVIEW_DEFAULT_DOME_LIGHT is on or off. The PrismRT launchers set it to
on, because a stage without lights is otherwise black; the menu entry still
turns it off for the session. PrismRT adds the default dome to the stage's own
lights.

Environment: the Prism menu's "Environment..." entry authors an HDR dome light
in the session layer (see environment.py). While it is on, the default dome is
off and, by default, the stage's own dome lights are deactivated.

Render settings: usdview's Hydra Settings > More... dialog shows the delegate's
descriptors, which the usdview launchers limit to PrismRT's everyday settings
(PRISM_HYDRA_SETTINGS=basic); the Prism menu's "Render
Settings..." window lists every setting by group, with search, while PrismRT
renders the viewport (see render_settings.py).

Metres per unit: Hydra does not pass the stage's metersPerUnit to render
delegates, so the extension sets the renderer setting
prism:materials:metersPerUnit to UsdGeom.GetStageMetersPerUnit of the open
stage (USD's 0.01 when unauthored), as the command line reads it; auto media
units (prism:materials:mediaUnits) convert media values with it
(docs/site/media_units.md). A value set by hand in the renderer settings stays until
the stage's own value changes.

Up axis: likewise the extension sets prism:geometry:backdropUpAxis to the open
stage's upAxis (y or z), which the studio backdrop (prism:geometry:backdrop)
stands on.
"""

import os
import re
import time

from pxr import Gf, Tf, UsdGeom, Vt
from pxr.Usdviewq.plugin import PluginContainer
from pxr.Usdviewq.qt import QtCore, QtGui, QtWidgets
from pxr.Usdviewq.stageView import StageView

from . import environment, render_settings


SETTING = "prism:selection:usdviewSelection"
RENDERER = "HdPrismRendererPlugin"
# Read-only: the OCIO name of the colour space the colour AOV is in.
AOV_COLOR_SPACE = "prism:color:aovColorSpace"
METERS_PER_UNIT = "prism:materials:metersPerUnit"
BACKDROP_UP_AXIS = "prism:geometry:backdropUpAxis"


def meters_per_unit_update(stage_value, current, last_synced):
    """The prism:materials:metersPerUnit to set for the stage's metres per
    unit, or None to leave the renderer's.

    The renderer's value follows the stage while it is unset (0, a new
    renderer) or still the value last synced; another value was set by hand
    and stays until the stage's value changes.
    """
    try:
        stage_value = float(stage_value)
    except (TypeError, ValueError):
        return None
    if not stage_value > 0.0:
        return None
    try:
        current = float(current or 0.0)
    except (TypeError, ValueError):
        current = 0.0
    if current > 0.0 and current != last_synced and stage_value == last_synced:
        return None
    return stage_value if current != stage_value else None


def backdrop_up_axis_update(stage_axis, current, last_synced):
    """The prism:geometry:backdropUpAxis ("y" or "z") to set for the stage's
    upAxis, or None to leave the renderer's.

    The renderer's value follows the stage unless it was set by hand (another
    value than the one last synced) and the stage's axis has not changed.
    """
    stage_axis = str(stage_axis or "").lower()
    if stage_axis not in ("y", "z"):
        return None
    current = str(current or "").lower()
    if last_synced is not None and current and current != last_synced and stage_axis == last_synced:
        return None
    return stage_axis if current != stage_axis else None


def ocio_input_update(reported, last_synced, current):
    """The OCIO input colour space to set in usdview, or None to leave it.

    The extension follows the space PrismRT reports only when that changes
    (or at the first report), so a space chosen in usdview's OCIO menu stays
    until the renderer's output space changes.
    """
    reported = str(reported or "")
    if not reported or reported == last_synced:
        return None
    return reported if reported != current else None

# usdview's ColorCorrectionModes (HdxColorCorrectionTokens).
_COLOR_MODES = ("disabled", "sRGB", "openColorIO")
COLOR_CORRECTION_ENV = "PRISM_USDVIEW_COLOR_CORRECTION"


def startup_color_correction(saved, environ=os.environ):
    """usdview's colour correction mode at start-up, given its saved mode.

    Unset PRISM_USDVIEW_COLOR_CORRECTION leaves usdview's saved mode alone: the
    extension also loads in sessions that never render with PrismRT, and the
    mode is the user's preference. The launchers set it to openColorIO. A mode
    it names (or "saved") is applied; without $OCIO usdview cannot use
    openColorIO (it disables the menu entry but would keep a saved openColorIO
    mode, which OpenColorIO then runs without a config), so that becomes sRGB.
    An unknown value is warned about and leaves the saved mode alone.
    """
    choice = environ.get(COLOR_CORRECTION_ENV, "").strip()
    if not choice:
        return saved
    if choice.lower() == "saved":
        mode = saved
    else:
        mode = next((m for m in _COLOR_MODES if m.lower() == choice.lower()), None)
        if mode is None:
            Tf.Warn("prismUsdview: %s=%s is not one of %s or saved" %
                    (COLOR_CORRECTION_ENV, choice, ", ".join(_COLOR_MODES)))
            return saved
    if mode == "openColorIO" and not environ.get("OCIO"):
        mode = "sRGB"
    return mode


DEFAULT_DOME_ENV = "PRISM_USDVIEW_DEFAULT_DOME_LIGHT"


def startup_default_dome_light(saved, environ=os.environ):
    """Whether usdview's default dome light starts enabled, given its saved state.

    PRISM_USDVIEW_DEFAULT_DOME_LIGHT on (1, true, yes) or off (0, false, no)
    sets it; unset or "saved" keeps usdview's saved state, the user's
    preference. The launchers set it to on. An unknown value is warned about
    and keeps the saved state.
    """
    choice = environ.get(DEFAULT_DOME_ENV, "").strip().lower()
    if not choice or choice == "saved":
        return saved
    if choice in ("off", "0", "false", "no"):
        return False
    if choice in ("on", "1", "true", "yes"):
        return True
    Tf.Warn("prismUsdview: %s=%s is not on, off or saved" %
            (DEFAULT_DOME_ENV, choice))
    return saved


OCIO_DISPLAY_ENV = "PRISM_USDVIEW_OCIO_DISPLAY"
OCIO_VIEW_ENV = "PRISM_USDVIEW_OCIO_VIEW"
_STUDIO_DISPLAY = "sRGB - Display"
def startup_ocio_view(environ=os.environ):
    """(display, view) for usdview's openColorIO mode, or None for the config's
    defaults.

    PRISM_USDVIEW_OCIO_VIEW chooses the view ("default" or unset: the
    config's defaults), on PRISM_USDVIEW_OCIO_DISPLAY (default: the studio
    config's "sRGB - Display"); usdview takes a display only with a view. The
    studio config's default ACES 2.0 views render black in OpenUSD's colour
    correction (it does not support their LUT textures); set
    PRISM_USDVIEW_OCIO_VIEW=Un-tone-mapped for a view without LUTs.
    """
    display = environ.get(OCIO_DISPLAY_ENV, "").strip()
    view = environ.get(OCIO_VIEW_ENV, "").strip()
    if not view or view.lower() == "default":
        return None
    return (display or _STUDIO_DISPLAY, view)


def _names_lookup_tables(uri):
    """Whether an OpenColorIO config names lookup tables, read from its name or
    text. An archive (.ocioz) counts as one that does."""
    if uri.startswith("ocio://"):
        return "aces-v1." not in uri
    try:
        with open(uri, "rb") as config:
            text = config.read()
    except OSError:  # usdview reports it.
        return False
    return text.startswith(b"PK") or bool(re.search(rb"FileTransform|ACES-OUTPUT[^,}\n]*_2\.\d", text))


def displayable_ocio_view(environ=os.environ):
    """(mode, view) for a start on the default view of the config in $OCIO.

    OpenUSD's colour correction cannot display views with 1D or 2D LUT
    textures, among them all ACES 2.0 views: they are black on OpenGL and
    Vulkan and too dark on Metal. Such a view is replaced by Un-tone-mapped,
    by the first other view of its display without them that is neither data
    nor a log encoding, or else by the sRGB mode, except in usdview's saved
    mode, which stays: usdview would save another one. View None keeps the
    config's.
    """
    display, view = _STUDIO_DISPLAY, None
    try:
        import PyOpenColorIO as OCIO
        config = OCIO.GetCurrentConfig()
        display = config.getDefaultDisplay()

        def has_luts(name):
            shader = OCIO.GpuShaderDesc.CreateShaderDesc()
            transform = OCIO.DisplayViewTransform(src=OCIO.ROLE_SCENE_LINEAR, display=display, view=name)
            config.getProcessor(transform).getDefaultGPUProcessor().extractGpuShaderInfo(shader)
            return any(True for _ in shader.getTextures())

        def is_picture(name):
            if name == "Un-tone-mapped":
                return True
            space = config.getDisplayViewColorSpaceName(display, name)
            space = config.getColorSpace(display if space == "<USE_DISPLAY_NAME>" else space)
            # Many configs give no encoding, so the names count too.
            return bool(space) and not (space.isData() or space.getEncoding() in ("data", "log") or name == "Raw" or
                                        "log" in (name + space.getName()).lower())

        def is_shown(name):
            try:
                return is_picture(name) and not has_luts(name)
            except Exception:  # A view the config cannot build.
                return False

        if not has_luts(config.getDefaultView(display)):
            return ("openColorIO", None)
        views = sorted(config.getViews(display), key=lambda v: v != "Un-tone-mapped")
        view = next(filter(is_shown, views), None)
    except ImportError:  # The Linux packages have no bindings.
        uri = environ.get("OCIO", "")
        if not _names_lookup_tables(uri):
            return ("openColorIO", None)
        if uri.startswith("ocio://"):
            view = "Un-tone-mapped"
    except Exception as error:  # A config that usdview reports itself.
        Tf.Status("prismUsdview: the OpenColorIO view was not checked: %s" % error)
        return ("openColorIO", None)
    reason = "prismUsdview: this OpenColorIO config uses lookup tables, which OpenUSD cannot display; "
    if not view and environ.get(COLOR_CORRECTION_ENV, "").strip().lower() != "opencolorio":
        Tf.Warn(reason + "usdview keeps its saved openColorIO mode, and the viewport may be black. "
                "Use Display > Color Management > sRGB.")
        return ("openColorIO", None)
    Tf.Warn(reason + "usdview starts with %s. %s=default keeps the config's default view." %
            ("the view \"%s\"" % view if view else "the sRGB colour correction", OCIO_VIEW_ENV))
    return ("openColorIO", (display, view)) if view else ("sRGB", None)


def _apply_color_correction(api):
    # Plugins load before the stage and the viewport, so the first image already
    # uses this mode (usdview documents this order for global settings).
    settings = api.dataModel.viewSettings
    mode = startup_color_correction(settings.colorCorrectionMode)
    view = startup_ocio_view()
    if (mode == "openColorIO" and not settings.ocioSettings.view and os.environ.get(COLOR_CORRECTION_ENV)
            and not os.environ.get(OCIO_VIEW_ENV)):
        mode, view = displayable_ocio_view()
    if mode != settings.colorCorrectionMode:
        settings.colorCorrectionMode = mode
    if mode == "openColorIO" and view and not settings.ocioSettings.view:
        settings.setOcioSettings(display=view[0], view=view[1])


def _apply_default_dome_light(api):
    settings = api.dataModel.viewSettings
    enabled = startup_default_dome_light(settings.domeLightEnabled)
    if enabled != settings.domeLightEnabled:
        settings.domeLightEnabled = enabled


def selection_records(selection):
    """Wire format: authored prim path, tab, sorted source instance indices."""
    records = []
    for path, indices in sorted(selection.items(), key=lambda item: str(item[0])):
        if str(path) == "/":
            continue  # usdview uses the pseudo-root for an empty selection.
        values = [indices] if isinstance(indices, int) else sorted(indices)
        records.append(str(path) + "\t" + ",".join(str(i) for i in values))
    return Vt.StringArray(records)


class _SelectionBridge(QtCore.QObject):
    def __init__(self, api):
        super().__init__(api.qMainWindow)
        self._api = api
        self._views = set()
        self._ocio_synced = ""
        self._ocio_warned = False
        self._meters_synced = {}
        self._meters_warned = False
        self._up_axis_synced = {}
        self._up_axis_warned = False
        self._dome_warned = False
        api.dataModel.selection.signalPrimSelectionChanged.connect(self.sync)
        # Plugins load before the viewport is constructed. This also discovers
        # a replacement viewport without retaining a renderer or patching it.
        self._timer = QtCore.QTimer(self)
        self._timer.timeout.connect(self.sync)
        self._timer.start(100)
        self.sync()

    def _sync_default_dome(self):
        # The environment can go without the dialog (Reopen Stage).
        try:
            stage = getattr(self._api, "stage", None)
            if stage:
                environment.default_dome.update(self._api.dataModel.viewSettings, stage)
        except Exception as error:  # Never break the selection bridge.
            if not self._dome_warned:
                self._dome_warned = True
                Tf.Warn("prismUsdview default dome light: %s" % error)

    def sync(self, *unused):
        self._sync_default_dome()
        views = set(self._api.qMainWindow.findChildren(StageView))
        for view in views - self._views:
            view.installEventFilter(self)
        self._views = views
        for view in views:
            self._sync_view(view)

    def _sync_view(self, view):
        if view.GetCurrentRendererId() != RENDERER:
            return
        value = selection_records(
            self._api.dataModel.selection.getPrimPathInstances())
        # Read back from the current renderer, so switching away and back (or
        # recreating it with the same ID) cannot leave stale selection state.
        if view.GetRendererSetting(SETTING) != value:
            view.SetRendererSetting(SETTING, value)
        self._sync_ocio_input(view)
        self._sync_meters_per_unit(view)
        self._sync_backdrop_up_axis(view)

    def _sync_backdrop_up_axis(self, view):
        try:
            stage = getattr(self._api, "stage", None)
            if not stage:
                return
            stage_axis = str(UsdGeom.GetStageUpAxis(stage)).lower()
            last = self._up_axis_synced.get(id(view))
            value = backdrop_up_axis_update(stage_axis, view.GetRendererSetting(BACKDROP_UP_AXIS), last)
            if value is not None:
                view.SetRendererSetting(BACKDROP_UP_AXIS, value)
            self._up_axis_synced[id(view)] = stage_axis
        except Exception as error:  # Never break the selection bridge.
            if not self._up_axis_warned:
                self._up_axis_warned = True
                Tf.Warn("prismUsdview up axis: %s" % error)

    def _sync_meters_per_unit(self, view):
        try:
            stage = getattr(self._api, "stage", None)
            if not stage:
                return
            stage_value = UsdGeom.GetStageMetersPerUnit(stage)
            last = self._meters_synced.get(id(view))
            value = meters_per_unit_update(stage_value, view.GetRendererSetting(METERS_PER_UNIT), last)
            if value is not None:
                view.SetRendererSetting(METERS_PER_UNIT, value)
            self._meters_synced[id(view)] = float(stage_value)
        except Exception as error:  # Never break the selection bridge.
            if not self._meters_warned:
                self._meters_warned = True
                Tf.Warn("prismUsdview metres per unit: %s" % error)

    def _sync_ocio_input(self, view):
        # usdview's openColorIO mode reads the AOV as the config's scene_linear
        # role (ACEScg) unless an input colour space is set.
        try:
            reported = view.GetRendererSetting(AOV_COLOR_SPACE)
            if not reported:
                return
            settings = self._api.dataModel.viewSettings
            space = ocio_input_update(reported, self._ocio_synced,
                                      settings.ocioSettings.colorSpace)
            if reported:
                self._ocio_synced = str(reported)
            if space:
                settings.setOcioSettings(colorSpace=space)
        except Exception as error:  # Never break the selection bridge.
            if not self._ocio_warned:
                self._ocio_warned = True
                Tf.Warn("prismUsdview OCIO input colour space: %s" % error)

    def eventFilter(self, watched, event):
        if event.type() == QtCore.QEvent.Paint:
            self._sync_view(watched)
        return False


def hud_text(completed, target, converged):
    """HUD content for the sample overlay: (samples text or None, state).

    completed/target are None when the renderer statistics are unavailable, in
    which case only the convergence state is reported. state is "converged" or
    "refining"; a converged image below the target is adaptive early-out.
    """
    state = "converged" if converged else "refining"
    if completed is None:
        return None, state
    completed = max(0, int(completed))
    if target is not None and int(target) > 0:
        return "%d / %d" % (completed, int(target)), state
    return str(completed), state


# usdview's TopRight HUD group: x = width - 160, y = 14, line spacing 15, and
# keys right-justified to int(1.4 * len(longest key)); its keys are always five
# characters wide ("Hydra", "  Hgi", "  AOV"), so the colon sits after 7 columns.
_HUD_RIGHT_INSET = 160
_HUD_TOP = 14
_HUD_LINE = 15
_HUD_COLOR = (.733, .604, .333)
_CONVERGED_COLOR = (.45, .78, .42)
_BUSY_COLOR = (.45, .72, .95)     # work in progress before the first sample
_WARNING_COLOR = (1.0, .42, .2)    # GPU fallback, errors
_STATS_INTERVAL = 0.1  # seconds; GetRenderStats is called at most 10x/s

_KIND_COLORS = {"normal": _HUD_COLOR, "converged": _CONVERGED_COLOR,
                "busy": _BUSY_COLOR, "warning": _WARNING_COLOR}

# Phase names of the `prismPhase` statistic -> (HUD wording, counter key).
_PHASE_TEXT = {
    "device": ("Creating render device", None),
    "loading": ("Loading scene", "Meshes"),
    "materials": ("Compiling materials", "Materials"),
    "textures": ("Preparing textures", "Textures"),
    "kernel": ("Compiling GPU kernel", None),
    "upload": ("Uploading to GPU", "Upload"),
}
_PHASE_ORDER = ("upload", "kernel", "materials", "textures", "loading", "device")
_COUNTER_LABELS = {"loading": ("Meshes", "meshes"), "materials": ("Materials", "materials"),
                   "textures": ("Textures", "textures"), "upload": ("Upload", "upload")}
_VENDOR_PREFIXES = ("NVIDIA GeForce ", "NVIDIA ", "AMD Radeon ", "AMD ", "Intel(R) ")


def _count(stats, name):
    """(done, total) of a prism<Name>Done/Total statistic pair, or None."""
    done = stats.get("prism%sDone" % name)
    total = stats.get("prism%sTotal" % name)
    if done is None or total is None or int(total) <= 0:
        return None
    return min(int(done), int(total)), int(total)


def device_line(stats):
    """(text, kind) for the active render device, or None if not reported.

    "vulkan: NVIDIA GeForce RTX 4070 Ti" -> "vulkan (RTX 4070 Ti)". A CPU
    device that stands in for a GPU one ("cpu (Vulkan fallback: ...)") is a
    warning.
    """
    device = str(stats.get("prismDevice") or "").strip()
    if not device:
        return None
    kind = "normal"
    if " fallback" in device:
        kind = "warning"
    elif ": " in device:
        name, _, model = device.partition(": ")
        for prefix in _VENDOR_PREFIXES:
            if model.startswith(prefix):
                model = model[len(prefix):]
                break
        device = "%s (%s)" % (name, model)
    return "Device".rjust(7) + ": " + device, kind


def shader_line(stats):
    """(text, kind) when GPU shaders failed, or None.

    "Shaders: 2 failed: PrismRT Vulkan: ..." from prismGpuShaderFailures and
    prismGpuShaderFailure: the scene renders on the CPU (the device line says
    so) or partly wrong on the GPU. Always a warning.
    """
    failures = int(stats.get("prismGpuShaderFailures") or 0)
    if failures <= 0:
        return None
    message = str(stats.get("prismGpuShaderFailure") or "").strip()
    if len(message) > 100:
        message = message[:97] + "..."
    text = "Shaders".rjust(7) + ": %d failed" % failures
    if message:
        text += ": " + message
    return text, "warning"


def phase_lines(stats):
    """[(text, kind)] describing work in progress, or [] once rendering.

    Reads the `prismPhase*` statistics: a primary line such as "Compiling
    materials 12 / 35" (with an elapsed-seconds counter for long phases) and,
    while several phases overlap, one indented counter line per other active
    phase that still has work left. Statistics without `prismPhase` (older
    renderers) yield no lines.
    """
    phase = stats.get("prismPhase")
    if phase is None or phase == "rendering":
        return []
    if phase == "error":
        message = str(stats.get("prismError") or "error")
        return [("Status".rjust(7) + ": Error: " + message, "warning")]
    detail = str(stats.get("prismPhaseDetail") or "")
    if phase == "idle":
        return [("Status".rjust(7) + ": Preparing...", "busy")]
    wording, counter = _PHASE_TEXT.get(phase, (str(phase), None))
    text = wording
    progress = _count(stats, counter) if counter else None
    if phase == "loading":
        text = wording + (" (meshes %d / %d)" % progress if progress else "...")
    elif phase == "upload":
        text = wording + (" (%s)" % detail if detail else "...")
        if progress:
            text += " %d / %d" % progress
    elif progress:
        text = "%s %d / %d" % (wording, progress[0], progress[1])
    else:
        text = wording + "..."
    seconds = stats.get("prismPhaseSeconds") or 0.0
    if seconds >= (1.0 if phase == "kernel" else 3.0):
        text += " %d s" % int(seconds)
    lines = [("Status".rjust(7) + ": " + text, "busy")]
    if phase == "kernel" and detail:
        lines.append((" " * 9 + detail, "busy"))
    active = [name for name in str(stats.get("prismActivePhases") or "").split(",")
              if name]
    for name in _PHASE_ORDER:
        if name == phase or name not in active or name not in _COUNTER_LABELS:
            continue
        label, key = _COUNTER_LABELS[name]
        other = _count(stats, label)
        if other and other[0] < other[1]:
            lines.append((" " * 9 + "%s %d / %d" % (key, other[0], other[1]), "busy"))
    return lines


def texture_line(stats):
    """(text, kind) for GPU texture streaming, or None when it is off.

    "Texture: 412 / 5355 MiB, 12 pending" while the levels shading asks for
    are being loaded (busy), then the resident memory alone; textures the
    budget keeps below the requested resolution are a warning.
    """
    if not stats.get("prismTextureStreaming"):
        return None
    resident = float(stats.get("prismTextureResidentMiB") or 0.0)
    budget = float(stats.get("prismTextureBudgetMiB") or 0.0)
    text = "Texture".rjust(7) + ": %d / %d MiB" % (round(resident), round(budget))
    kind = "normal"
    pending = int(stats.get("prismTexturesPending") or 0)
    below = int(stats.get("prismTexturesBelowRequested") or 0)
    if pending:
        text += ", %d pending" % pending
        kind = "busy"
    if below:
        text += ", %d below requested" % below
        kind = "warning"
    return text, kind


def hud_lines(stats, completed, target, converged):
    """Every HUD line for one refresh as [(text, kind)].

    The device line comes first, then a warning if GPU shaders failed; then
    either the phase lines (nothing is
    rendering yet, or a scene edit is being converted) or the texture
    streaming line, the sample count and state.
    """
    lines = []
    device = device_line(stats)
    if device:
        lines.append(device)
    shaders = shader_line(stats)
    if shaders:
        lines.append(shaders)
    busy = phase_lines(stats)
    if busy:
        # The CPU renders a preview while the GPU prepares ("prismGpuPreview"):
        # keep the GPU phase and count the preview's samples beside it.
        if stats.get("prismGpuPreview") and completed:
            samples, _ = hud_text(completed, target, converged)
            busy = busy + [("Samples".rjust(7) + ": " + samples, "normal")]
        return lines + busy
    texture = texture_line(stats)
    if texture:
        lines.append(texture)
    samples, state = hud_text(completed, target, converged)
    if samples is not None:
        # Adaptive sampling stops pixels early: the sample count alone would
        # sit far below the target, so show the overall progress too.
        active = stats.get("activePixelFraction")
        done = stats.get("percentDone")
        if not converged and active is not None and float(active) < 1.0 and done is not None:
            samples += " (%d%%)" % int(float(done))
        lines.append(("Samples".rjust(7) + ": " + samples, "normal"))
    lines.append(("State".rjust(7) + ": " + state,
                  "converged" if converged else "normal"))
    return lines


def _enum(owner, group, name):
    """Qt enum member under both scoped (Qt6) and legacy (Qt5) spellings."""
    scope = getattr(owner, group, None)
    return getattr(scope, name, None) or getattr(owner, name)


class _SampleLabel(QtWidgets.QWidget):
    """HUD-styled lines: coloured text over a 1-px dark shadow."""

    def __init__(self, view):
        super().__init__(view)
        for attribute in ("WA_TransparentForMouseEvents",
                          "WA_TranslucentBackground"):
            self.setAttribute(
                _enum(QtCore.Qt, "WidgetAttribute", attribute), True)
        self.setAutoFillBackground(False)
        self._lines = []  # [(text, (r, g, b))]
        self.hide()

    def lines(self):
        return list(self._lines)

    def set_lines(self, lines):
        self._lines = list(lines)
        self.update()

    @staticmethod
    def _font(view):
        # usdview keeps its HUD font on the private HUD helper (older versions
        # on the view); there is no public accessor, so fall back to monospace.
        hud = getattr(view, "_hud", None)
        base = getattr(view, "_HUDFont", None) or getattr(hud, "_HUDFont", None)
        if base is not None:
            font = QtGui.QFont(base)
            # usdview paints at device pixels with a point size scaled by the
            # pixel ratio; this widget paints in logical pixels.
            ratio = QtWidgets.QApplication.instance().devicePixelRatio() or 1.0
            font.setPointSizeF(max(1.0, base.pointSizeF() / ratio))
            return font
        font = QtGui.QFontDatabase.systemFont(
            _enum(QtGui.QFontDatabase, "SystemFont", "FixedFont"))
        font.setPointSizeF(9.0)
        return font

    def place(self, view, row):
        """Size and position under usdview's `row` top-right HUD lines."""
        font = self._font(view)
        self.setFont(font)
        metrics = QtGui.QFontMetrics(font)
        width = max([metrics.horizontalAdvance(text) for text, _ in self._lines]
                    + [0]) + 2
        height = _HUD_LINE * len(self._lines) + 2
        x = min(view.width() - _HUD_RIGHT_INSET, view.width() - width - 2)
        y = _HUD_TOP + _HUD_LINE * row + 1
        self.setGeometry(max(0, x), y, width, height)

    def paintEvent(self, event):
        painter = QtGui.QPainter(self)
        painter.setFont(self.font())
        # Same shadow tone as usdview: display 0.2 converted to linear.
        shadow = Gf.ConvertDisplayToLinear(Gf.Vec3f(.2, .2, .2))
        for i, (text, rgb) in enumerate(self._lines):
            baseline = 10 + _HUD_LINE * i
            painter.setPen(QtGui.QColor.fromRgbF(*shadow))
            painter.drawText(1, baseline + 1, text)
            painter.setPen(QtGui.QColor.fromRgbF(*rgb))
            painter.drawText(0, baseline, text)
        painter.end()


class _SampleHud(QtCore.QObject):
    """Sample-count and convergence overlay for PrismRT viewports."""

    def __init__(self, api):
        super().__init__(api.qMainWindow)
        self._api = api
        self._labels = {}  # StageView -> _SampleLabel
        self._stats_cache = {}  # StageView -> (monotonic time, stats dict)
        self._timer = QtCore.QTimer(self)
        self._timer.timeout.connect(self.refresh)
        self._timer.start(100)

    def refresh(self, *unused):
        try:
            self._refresh()
        except Exception as error:  # Never raise out of a Qt timer.
            Tf.Warn("prismUsdview sample HUD: %s" % error)

    def _refresh(self):
        views = set(self._api.qMainWindow.findChildren(StageView))
        for view in views - set(self._labels):
            self._labels[view] = _SampleLabel(view)
            view.installEventFilter(self)
        for view in list(self._labels):
            if view not in views:
                self._labels.pop(view).deleteLater()
                self._stats_cache.pop(view, None)
        for view, label in self._labels.items():
            self._refresh_view(view, label)

    def _refresh_view(self, view, label):
        if not self._wanted(view):
            label.hide()
            return
        completed, target, converged, stats = self._read(view)
        if converged is None:
            label.hide()
            return
        lines = [(text, _KIND_COLORS[kind]) for text, kind in
                 hud_lines(stats, completed, target, converged)]
        if lines != label.lines():
            label.set_lines(lines)
        self._place(view, label)
        label.show()
        label.raise_()

    def _wanted(self, view):
        if view.GetCurrentRendererId() != RENDERER or not view.isVisible():
            return False
        if not self._api.dataModel.viewSettings.showHUD:
            return False
        # usdview exposes pause/stop only through its private flags (they also
        # select "(paused)" for the Hydra line); no public getter exists.
        return not (getattr(view, "_renderPauseState", False) or
                    getattr(view, "_renderStopState", False))

    @staticmethod
    def _place(view, label):
        # Rows used by usdview's own Hydra / Hgi / AOV lines (public properties).
        rows = 1
        if getattr(view, "rendererHgiDisplayName", ""):
            rows += 1
        if getattr(view, "rendererAovName", "color") != "color":
            rows += 1
        label.place(view, rows)

    def _read(self, view):
        """(completed, target, converged, stats); converged is None if unknown."""
        converged = view.IsRendererConverged()
        now = time.monotonic()
        cached = self._stats_cache.get(view)
        if cached and now - cached[0] < _STATS_INTERVAL * 0.9:
            stats = cached[1]
        else:
            stats = self._stats(view)
            self._stats_cache[view] = (now, stats)
        completed = stats.get("numCompletedSamples",
                              stats.get("completedSamples"))
        target = stats.get("targetSamples")
        if converged is None:
            converged = stats.get("converged")
        return (completed, target, None if converged is None else bool(converged),
                stats)

    @staticmethod
    def _stats(view):
        # StageView has no public render-stats accessor; its engine is the
        # private `_renderer`. Read it defensively and degrade to the
        # convergence marker alone if anything is missing.
        try:
            return dict(view._renderer.GetRenderStats())
        except Exception:
            return {}

    def eventFilter(self, watched, event):
        label = self._labels.get(watched)
        if label is not None and event.type() == QtCore.QEvent.Resize \
                and label.isVisible():
            self._place(watched, label)
        return False


class PrismContainer(PluginContainer):
    def registerPlugins(self, plugRegistry, usdviewApi):
        try:
            _apply_color_correction(usdviewApi)
        except Exception as error:  # Never stop usdview from starting.
            Tf.Warn("prismUsdview colour correction: %s" % error)
        try:
            _apply_default_dome_light(usdviewApi)
        except Exception as error:
            Tf.Warn("prismUsdview default dome light: %s" % error)
        self._bridge = _SelectionBridge(usdviewApi)
        self._hud = _SampleHud(usdviewApi)
        self._environment = plugRegistry.registerCommandPlugin(
            "PrismContainer.environment", "Environment...",
            environment.show_dialog,
            "Light the stage with an HDR/EXR dome light in the session layer")
        self._render_settings = plugRegistry.registerCommandPlugin(
            "PrismContainer.renderSettings", "Render Settings...",
            render_settings.show_window,
            "Every PrismRT render setting, by group, applied as it is edited")

    def configureView(self, plugRegistry, plugUIBuilder):
        menu = None
        for name in ("_environment", "_render_settings"):
            command = getattr(self, name, None)
            if command is not None:
                menu = menu or plugUIBuilder.findOrCreateMenu("Prism")
                menu.addItem(command)


Tf.Type.Define(PrismContainer)
