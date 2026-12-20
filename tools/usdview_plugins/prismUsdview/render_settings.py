"""Prism > Render Settings...: every PrismRT render setting, editable live.

usdview's own Renderer > Hydra Settings > More... dialog lists the delegate's
render setting descriptors in one form without a scroll bar, so the usdview
launchers set PRISM_HYDRA_SETTINGS=basic and PrismRT lists only its everyday
settings there. This window lists all of them: one tab per
settings group (each tab scrolls), a search box across all groups, an editor
per type (enumerated strings as combo boxes) and a per-setting button that sets
the default.

The settings, their groups, labels, types, defaults and choices come from the
renderer itself: the read-only render setting prism:device:settingDescriptors
holds the delegate's full settings table as JSON. Values are read and set
through the stage view's GetRendererSetting/SetRendererSetting, which reach the
delegate for keys outside its descriptor list too. A value set here is the
host's, like one set in usdview's own dialog: it stays over the scene's
RenderSettings prim.
"""

import json

from pxr import Tf

DESCRIPTORS_KEY = "prism:device:settingDescriptors"
RENDERER = "HdPrismRendererPlugin"
_REFRESH_MS = 1000


def load_descriptors(view):
    """The renderer's settings as a list of dicts (key, group, label, type,
    default, everyday, choices and, for numbers, the optional min, max, softMin,
    softMax and step), or [] when the view's renderer does not
    report them."""
    if view is None:
        return []
    try:
        text = view.GetRendererSetting(DESCRIPTORS_KEY)
    except Exception:
        return []
    if not text:
        return []
    try:
        descriptors = json.loads(str(text))
    except ValueError as error:
        Tf.Warn("prismUsdview render settings: %s" % error)
        return []
    return [d for d in descriptors if isinstance(d, dict) and d.get("key")]


def grouped(descriptors):
    """[(group, [descriptor])] in the order the renderer lists them."""
    groups = {}
    for descriptor in descriptors:
        groups.setdefault(descriptor.get("group") or "Other", []).append(descriptor)
    return list(groups.items())


def matches(descriptor, text):
    """Whether a search text matches a setting's label, key or group (all
    words, any case)."""
    haystack = " ".join(str(descriptor.get(k, "")) for k in ("label", "key", "group")).lower()
    return all(word in haystack for word in str(text).lower().split())


def coerce(descriptor, value):
    """A value of the setting's type, or None when it has none."""
    kind = descriptor.get("type")
    try:
        if kind == "bool":
            return bool(value)
        if kind == "int":
            return int(value)
        if kind == "float":
            return float(value)
        return "" if value is None else str(value)
    except (TypeError, ValueError):
        return None


def _bounds(descriptor, low, high):
    """The editor's range: the descriptor's min and max when it has them (both
    optional), else the editor's own."""
    return (descriptor["min"] if descriptor.get("min") is not None else low,
            descriptor["max"] if descriptor.get("max") is not None else high)


def is_default(descriptor, value):
    default = coerce(descriptor, descriptor.get("default"))
    value = coerce(descriptor, value)
    if descriptor.get("type") == "float" and default is not None and value is not None:
        return abs(default - value) <= 1e-6 * max(1.0, abs(default))
    return value == default


def prism_view(api):
    """usdview's stage view when PrismRT renders it, else None."""
    from pxr.Usdviewq.stageView import StageView
    for view in api.qMainWindow.findChildren(StageView):
        if view.GetCurrentRendererId() == RENDERER:
            return view
    return None


def window_class():
    """The window, built on first use so the module imports without Qt widgets."""
    from pxr.Usdviewq.qt import QtCore, QtWidgets

    class _Row(object):
        """One setting's label, editor and default button."""

        def __init__(self, window, descriptor):
            self.window = window
            self.descriptor = descriptor
            key = descriptor["key"]
            self.label = QtWidgets.QLabel(descriptor.get("label") or key)
            tip = "%s\nDefault: %s" % (key, json.dumps(descriptor.get("default")))
            self.label.setToolTip(tip)
            kind = descriptor.get("type")
            choices = descriptor.get("choices") or []
            if kind == "bool":
                self.editor = QtWidgets.QCheckBox()
                self.editor.toggled.connect(self._edited)
            elif kind == "int":
                self.editor = QtWidgets.QSpinBox()
                self.editor.setRange(*_bounds(descriptor, -2 ** 31, 2 ** 31 - 1))
                if descriptor.get("step"):
                    self.editor.setSingleStep(int(descriptor["step"]))
                self.editor.setKeyboardTracking(False)
                self.editor.valueChanged.connect(self._edited)
            elif kind == "float":
                self.editor = QtWidgets.QDoubleSpinBox()
                self.editor.setDecimals(4)
                self.editor.setRange(*_bounds(descriptor, -1.0e9, 1.0e9))
                if descriptor.get("step"):
                    self.editor.setSingleStep(float(descriptor["step"]))
                self.editor.setKeyboardTracking(False)
                self.editor.valueChanged.connect(self._edited)
            elif choices:
                self.editor = QtWidgets.QComboBox()
                self.editor.addItems([str(c) for c in choices])
                self.editor.currentTextChanged.connect(self._edited)
            else:
                self.editor = QtWidgets.QLineEdit()
                self.editor.editingFinished.connect(self._edited)
            self.editor.setToolTip(tip)
            self.reset = QtWidgets.QToolButton()
            self.reset.setText("Default")
            self.reset.setToolTip("Set the default: %s" % json.dumps(descriptor.get("default")))
            self.reset.clicked.connect(self._reset)
            self.editor.setMinimumWidth(150)
            self.field = QtWidgets.QWidget()
            row = QtWidgets.QHBoxLayout(self.field)
            row.setContentsMargins(0, 0, 0, 0)
            row.addWidget(self.editor, 1)
            row.addWidget(self.reset)

        def value(self):
            editor = self.editor
            if isinstance(editor, QtWidgets.QCheckBox):
                return editor.isChecked()
            if isinstance(editor, (QtWidgets.QSpinBox, QtWidgets.QDoubleSpinBox)):
                return editor.value()
            if isinstance(editor, QtWidgets.QComboBox):
                return editor.currentText()
            return editor.text()

        def show_value(self, value):
            """Show a value read from the renderer without applying it."""
            value = coerce(self.descriptor, value if value is not None else self.descriptor.get("default"))
            if value is None:
                return
            editor = self.editor
            blocked = editor.blockSignals(True)
            try:
                if isinstance(editor, QtWidgets.QCheckBox):
                    editor.setChecked(value)
                elif isinstance(editor, (QtWidgets.QSpinBox, QtWidgets.QDoubleSpinBox)):
                    editor.setValue(value)
                elif isinstance(editor, QtWidgets.QComboBox):
                    if editor.findText(value) < 0:
                        editor.addItem(value)
                    editor.setCurrentIndex(editor.findText(value))
                elif editor.text() != value:
                    editor.setText(value)
            finally:
                editor.blockSignals(blocked)
            self._mark()

        def _mark(self):
            font = self.label.font()
            font.setBold(not is_default(self.descriptor, self.value()))
            self.label.setFont(font)
            self.reset.setEnabled(font.bold())

        def _edited(self, *unused):
            self.window.apply(self.descriptor, self.value())
            self._mark()

        def _reset(self):
            self.show_value(self.descriptor.get("default"))
            self.window.apply(self.descriptor, self.value())
            self._mark()

    class RenderSettingsWindow(QtWidgets.QDialog):
        """Non-modal: edits apply as they are made."""

        def __init__(self, parent, view_provider):
            super().__init__(parent)
            self._view_provider = view_provider
            self.setWindowTitle("Prism Render Settings")
            self.setModal(False)
            self.resize(680, 800)
            self.descriptors = []
            self.rows = {}  # key -> _Row in the tabs
            self.search_rows = {}  # key -> _Row in the search results
            layout = QtWidgets.QVBoxLayout(self)
            self.search = QtWidgets.QLineEdit()
            self.search.setPlaceholderText("Search settings (label or key)")
            self.search.setClearButtonEnabled(True)
            self.search.textChanged.connect(self._search)
            layout.addWidget(self.search)
            self.note = QtWidgets.QLabel()
            self.note.setWordWrap(True)
            self.note.hide()
            layout.addWidget(self.note)
            self.stack = QtWidgets.QStackedWidget()
            self.tabs = QtWidgets.QTabWidget()
            self.tabs.setUsesScrollButtons(True)
            self.results = QtWidgets.QScrollArea()
            self.results.setWidgetResizable(True)
            self.stack.addWidget(self.tabs)
            self.stack.addWidget(self.results)
            layout.addWidget(self.stack, 1)
            self._timer = QtCore.QTimer(self)
            self._timer.timeout.connect(self.refresh)
            self.rebuild()

        def view(self):
            return self._view_provider()

        def rebuild(self):
            """Read the renderer's settings and build one tab per group."""
            view = self.view()
            descriptors = load_descriptors(view)
            self.descriptors = descriptors
            self.rows = {}
            while self.tabs.count():
                page = self.tabs.widget(0)
                self.tabs.removeTab(0)
                page.deleteLater()
            for group, items in grouped(descriptors):
                self.tabs.addTab(self._page(items, self.rows), group)
            if view is None:
                self._show_note("PrismRT is not the viewport's renderer: choose it in the "
                                "Hydra renderer menu to edit its settings.")
            elif not descriptors:
                self._show_note("This PrismRT does not report its settings.")
            else:
                self.note.hide()
            self.stack.setEnabled(bool(descriptors))
            self._search(self.search.text())
            self.refresh()

        def _show_note(self, text):
            self.note.setText(text)
            self.note.show()

        def _page(self, items, rows, headed=False):
            """A scroll area with a form row per setting (with group headings)."""
            area = QtWidgets.QScrollArea()
            area.setWidgetResizable(True)
            content = QtWidgets.QWidget()
            form = QtWidgets.QFormLayout(content)
            form.setFieldGrowthPolicy(QtWidgets.QFormLayout.FieldGrowthPolicy.AllNonFixedFieldsGrow)
            form.setLabelAlignment(QtCore.Qt.AlignmentFlag.AlignLeft | QtCore.Qt.AlignmentFlag.AlignVCenter)
            group = None
            for descriptor in items:
                if headed and descriptor.get("group") != group:
                    group = descriptor.get("group")
                    heading = QtWidgets.QLabel(group or "")
                    font = heading.font()
                    font.setBold(True)
                    heading.setFont(font)
                    form.addRow(heading)
                row = _Row(self, descriptor)
                rows[descriptor["key"]] = row
                form.addRow(row.label, row.field)
            area.setWidget(content)
            return area

        def _search(self, text):
            text = str(text).strip()
            self.search_rows = {}
            if not text:
                self.stack.setCurrentWidget(self.tabs)
                return
            found = [d for d in self.descriptors if matches(d, text)]
            page = self._page(found, self.search_rows, headed=True)
            content = page.takeWidget()
            if not found:
                content = QtWidgets.QLabel("No setting matches '%s'." % text)
                content.setAlignment(QtCore.Qt.AlignmentFlag.AlignTop | QtCore.Qt.AlignmentFlag.AlignLeft)
            page.deleteLater()
            old = self.results.takeWidget()
            if old is not None:
                old.deleteLater()
            self.results.setWidget(content)
            self.stack.setCurrentWidget(self.results)
            self.refresh()

        def refresh(self, *unused):
            """Show the renderer's current values (another dialog, a scene's
            RenderSettings prim or the extension may change them)."""
            view = self.view()
            if view is None:
                if self.descriptors:
                    self.rebuild()
                return
            if not self.descriptors:
                if load_descriptors(view):
                    self.rebuild()
                return
            focus = QtWidgets.QApplication.focusWidget()
            for rows in (self.rows, self.search_rows):
                for key, row in rows.items():
                    if focus is not None and (focus is row.editor or row.editor.isAncestorOf(focus)):
                        continue
                    try:
                        row.show_value(view.GetRendererSetting(key))
                    except Exception:
                        pass

        def apply(self, descriptor, value):
            view = self.view()
            value = coerce(descriptor, value)
            if view is None or value is None:
                return
            try:
                if view.GetRendererSetting(descriptor["key"]) != value:
                    view.SetRendererSetting(descriptor["key"], value)
            except Exception as error:
                Tf.Warn("prismUsdview render settings: %s: %s" % (descriptor["key"], error))
                return
            # The same setting may be shown in both the tabs and the results.
            for rows in (self.rows, self.search_rows):
                row = rows.get(descriptor["key"])
                if row is not None and row.descriptor is descriptor and row.value() != value:
                    row.show_value(value)

        def showEvent(self, event):
            super().showEvent(event)
            self.refresh()
            self._timer.start(_REFRESH_MS)

        def hideEvent(self, event):
            self._timer.stop()
            super().hideEvent(event)

    return RenderSettingsWindow


_windows = {}


def show_window(api):
    """Command callback: open (or raise) the render settings window while
    PrismRT renders the viewport."""
    if prism_view(api) is None:
        from pxr.Usdviewq.qt import QtCore, QtWidgets
        box = QtWidgets.QMessageBox(QtWidgets.QMessageBox.Icon.Information, "Prism Render Settings",
                                    "Choose PrismRT as the viewport's renderer to edit its settings.",
                                    QtWidgets.QMessageBox.StandardButton.Ok, api.qMainWindow)
        box.setAttribute(QtCore.Qt.WidgetAttribute.WA_DeleteOnClose, True)
        box.show()
        return None
    window = _windows.get("window")
    if window is None:
        window = _windows["window"] = window_class()(api.qMainWindow, lambda: prism_view(api))
        window.destroyed.connect(lambda *_: _windows.pop("window", None))
    else:
        window.rebuild()
    window.show()
    window.raise_()
    window.activateWindow()
    return window
