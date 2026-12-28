PrismRT Viewer (preview) for macOS
==================================

A small window that shows a USD scene or a MaterialX material, rendered by
PrismRT.

Start it
--------
Double-click PrismRT Viewer. You can move it to Applications first, or to any
other folder.

macOS does not open it the first time, because Apple has not checked the app (it
is not notarized). Allow it once:
1. Double-click PrismRT Viewer, and click Done in the message.
2. Open System Settings > Privacy & Security, scroll down to Security, and click
   Open Anyway. The button is there for about an hour.
3. macOS asks once more: click Open or Open Anyway, and enter your password if
   it asks for it.

To open a file, drop it on the window or use the Open button. The window also
offers sample scenes. The first picture of a scene takes longer, because its
materials and shaders are prepared. macOS can ask whether the viewer may read
your Desktop, Documents or Downloads folder: a scene there needs it for the
textures and other files that it uses.

What it needs
-------------
macOS 14 or later on Apple silicon.

Help: https://joaovbs96.github.io/prism-rt/viewer/
Problems: https://github.com/joaovbs96/prism-rt/issues

Remove it
---------
Move the app to the Trash. Nothing else was installed. Prepared materials and
shaders are in ~/Library/Caches/PrismRT, and the logs of runs with an error in
~/.local/state/prismrt-viewer. You can delete both at any time.

Licences
--------
PrismRT and PrismRT Viewer have the Apache 2.0 licence. The viewer shows the
licence of everything in the app (F1).
This software is based in part on the work of the Independent JPEG Group.
