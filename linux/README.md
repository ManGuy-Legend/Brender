# Brender for Linux

This experimental x86-64 build targets Ubuntu 24.04 with X11 or XWayland. Install your GPU vendor's Vulkan driver with Vulkan 1.3 and hardware ray tracing support. Install the system libraries and launch from the extracted Brender folder.

    sudo apt install libopenimageio-dev libopencolorio-dev libopenvdb-dev libtbb12 libimath-dev libfmt-dev libvulkan1 libx11-6
    ./brender-cli --list-gpus
    ./Brender

Keep the executables, shaders, color configuration and lib directory together. User settings and the render queue use $XDG_CONFIG_HOME/Brender or ~/.config/Brender.

## Cameras

Open a .blend file and click a camera under Cameras in Render Properties. Only the active scene's cameras appear. The filled circle shows the selected camera. A click pins that camera for stills and animations. Opening a file again restores the file's default view. To use the same view for a new queue job, select the camera and then add the open file to the queue.

    ./brender-cli scene.blend --list-cameras
    ./brender-cli scene.blend --camera "Camera" -o image.png

## Coverage

Linux uses Brender's built-in scene reader. Modifiers, constraints, simulations and compositing that depend on Blender's evaluation helper may render differently or be missing. Test a frame before queuing an animation. This build uses Open Image Denoise and Blender 4.2's color configuration. CPU rendering, OptiX, Windows drag-and-drop and automatic updates are unavailable.

For the pinned sources and build commands see [the Linux workflow](https://github.com/ManGuy-Legend/Brender/blob/linux-build/.github/workflows/linux.yml).
