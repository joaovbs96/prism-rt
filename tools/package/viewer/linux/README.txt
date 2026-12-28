PrismRT Viewer (preview) for Linux
==================================

A small window that shows a USD scene or a MaterialX material, rendered by
PrismRT.

Start it
--------
In this folder, run:
    ./prism_viewer.sh
or, with a file:
    ./prism_viewer.sh scene.usda

For PrismRT Viewer in your application menu, press the button on its start page,
or run this once:
    ./add_to_menu.sh
Do it again after you move this folder. It writes two files into your own
~/.local/share, the menu entry and the types of USD and MaterialX files, and
needs no administrator.
A double click on a USD, MaterialX or .mtl file then opens the viewer, unless
another program is set for these files. You can change it in your file manager.

To open a file, drop it on the window or use the Open button. The window also
offers sample scenes. The first picture of a scene takes longer, because its
materials and shaders are prepared.

What it needs
-------------
  - x86_64 with glibc 2.28 or later, such as RHEL 8, Debian 10, Ubuntu 20.04 and
    newer.
  - An X11 or Wayland session, libxkbcommon, and a graphics driver with Vulkan
    and with OpenGL 4.5 and EGL, even to render on the CPU.
  - For the Open button: a desktop portal (xdg-desktop-portal), which most
    desktops have. Without one, name the file after ./prism_viewer.sh.
  - To render on the GPU: a card with hardware ray tracing (the Vulkan extension
    VK_KHR_ray_query) and its driver. Without one, PrismRT renders on the CPU.

Help: https://joaovbs96.github.io/prism-rt/viewer/
Problems: https://github.com/joaovbs96/prism-rt/issues

Remove it
---------
If you added it to the menu, run ./add_to_menu.sh --remove or press the button
in the About window (F1). Then delete this folder. Nothing else was installed.
Prepared materials and shaders are in ~/.cache/PrismRT, and the logs of runs
with an error in ~/.local/state/prismrt-viewer. You can delete both at any
time.

Licences
--------
PrismRT and PrismRT Viewer have the Apache 2.0 licence. The folder licenses has
the licence of everything in this package, and the viewer shows them (F1).
This software is based in part on the work of the Independent JPEG Group.
