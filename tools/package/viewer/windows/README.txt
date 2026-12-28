PrismRT Viewer (preview) for Windows
====================================

A small window that shows a USD scene or a MaterialX material, rendered by
PrismRT.

Start it
--------
Installed with the setup program: PrismRT Viewer is in the Start menu.

From the zip:
1. Extract the whole zip first: right-click it and choose Extract All. The
   viewer cannot start from inside the zip.
2. Open the new folder, then the folder prismrt-viewer-<version> in it, and
   double-click PrismRT Viewer.exe.

Windows can say that it protected your PC, because the program is not signed:
click More info, then Run anyway. Windows 11's Smart App Control has no such
button. Where it is on, it blocks the viewer:
https://joaovbs96.github.io/prism-rt/viewer/#windows

To open a file, drop it on the window or on PrismRT Viewer.exe, or use the Open
button. The window also offers sample scenes. The first picture of a scene takes
longer, because its materials and shaders are prepared.

What it needs
-------------
  - Windows 11, 64-bit. Windows 10 should work.
  - A graphics driver with OpenGL 4.5, even to render on the CPU.
  - To render on the GPU: a card with hardware ray tracing, such as NVIDIA RTX,
    AMD Radeon RX 6000 or Intel Arc, with an up-to-date driver. Without one,
    PrismRT renders on the CPU.

When something goes wrong
-------------------------
  - "The viewer's other files are not here": the exe was started from inside the
    zip or was moved away from its folder. Extract the whole zip again. For the
    desktop, make a shortcut and leave the exe where it is.
  - Windows cannot extract the zip, or a scene does not open: the path of the
    folder is too long. Use a folder whose path has fewer than 160 characters.
  - Help: https://joaovbs96.github.io/prism-rt/viewer/
    Problems: https://github.com/joaovbs96/prism-rt/issues

Remove it
---------
Installed with the setup program: Settings > Apps > Installed apps, PrismRT
Viewer, Uninstall. From the zip: delete the folder. Prepared materials and
shaders stay in
%LOCALAPPDATA%\PrismRT\cache, and the logs of runs with an error in
%TEMP%\prismrt-viewer. You can delete both at any time.

Licences
--------
PrismRT and PrismRT Viewer have the Apache 2.0 licence. The folder licenses has
the licence of everything in this package, and the viewer shows them (F1).
This software is based in part on the work of the Independent JPEG Group.
