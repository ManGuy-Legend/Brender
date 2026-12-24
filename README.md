<div align="center">

<img src="assets/brender.png" width="128" alt="">

# Brender

**Opens your `.blend` file and path traces it on the graphics card. Same picture as Cycles, in a fraction of the time.**

![License: GPL-3.0](https://img.shields.io/badge/license-GPL--3.0-blue)
![Platform: Windows and Linux](https://img.shields.io/badge/platform-Windows%2010%20%7C%2011%20%7C%20Linux%20experimental-0078d4)
![Vulkan and Slang](https://img.shields.io/badge/Vulkan-Slang-ac162c)

![The desktop application after rendering a scene with water](docs/images/window.jpg)

</div>

Brender is a standalone renderer for Blender scenes. It has its own render engine, **Sloples**, written in C++ with
Vulkan ray tracing and [Slang](https://shader-slang.org) shaders. You don't need to have Blender installed, and nothing
in your scene has to change: open the file, press F12.

> [!NOTE]
> Brender is an independent project. It is not made or endorsed by the Blender Foundation.

Under **Render Properties > Cameras**, click a camera to use it for stills and animations without editing the scene file.
The CLI supports `--list-cameras` and `--camera "Camera Name"`.

## Download

| | |
| --- | --- |
| **[Setup file](https://github.com/ManGuy-Legend/Brender/releases/latest/download/Brender-Setup.exe)** | Installs Brender with a start menu entry. Needs no administrator rights. |
| **[Portable zip](https://github.com/ManGuy-Legend/Brender/releases/latest/download/Brender-portable.zip)** | Unpack it anywhere and start `Brender.exe`. |
| **[Linux x86-64 (experimental)](https://github.com/ManGuy-Legend/Brender/releases/latest/download/Brender-linux-x86_64.tar.gz)** | Ubuntu 24.04 with a Vulkan ray-tracing GPU. See [installation and limitations](linux/README.md). |

The Windows executables are not signed, so Windows may show "Windows protected your PC". Click *More info*, then *Run anyway*. Checksums
are on the [release page](https://github.com/ManGuy-Legend/Brender/releases/latest). The first render of a scene takes longer to start, because its shaders are compiled then.

On Windows, Brender tells you when there is a new version. A click downloads it, another one installs it and opens Brender again with
your file. The portable version opens the download page instead. For this, it asks GitHub for the newest version when it
starts; switch that off under *Program* at the bottom of the settings. Version 1.0.0 cannot do this yet and has to be
updated by hand once.

## How fast is it?

![The same frame in Blender and in Brender](docs/images/comparison.jpg)

| 1920x1080, 1024 samples, no denoising, RTX 4060 Ti | Render time | |
| --- | --- | --- |
| Blender 5.3.1, Cycles | 125.5 s | |
| **Brender** | **33.5 s** | 3.7x faster |
| **Brender with Cheaper Volumes** | **24.8 s** | 5.1x faster |

This is one scene, an interior lit by torches, and yours will differ. The two pictures differ by 0.3 of 255 brightness levels
on average. How this was measured is written down in [docs/details.md](docs/details.md#test-scene).

## What it does

- **Reads scenes with Blender's own code.** Modifiers, geometry nodes, simulations, drivers, hair, particles and the
  compositor behave as they do in Blender, because a trimmed-down Blender evaluates them in the background.
- **Renders what Cycles renders.** Volumes, subsurface scattering, motion blur, depth of field, panoramas, light linking,
  shadow catchers, render passes, Cryptomatte and light groups all work, and so does every shader node but one: Script,
  which needs OSL.
- **Picks the fastest way for every frame.** It times plain compute, ray generation shaders and shader execution reordering
  on the first samples, then goes on with the winner. Water in the test scene renders 2 to 3 times faster because of it.
- **Denoises** with Open Image Denoise or OptiX. Temporal denoising also uses the frames before, against flicker in
  animations.
- **Resumes animations** after a cancel, a crash or a restart, with the settings they were started with.
- **Updates itself** when you want it to. Updates are signed, and anything without the right signature is refused.
- **Runs on the processor too**, with the same shaders and the same result. The graphics card is much faster.

![Materials, textured and glass objects, hair and points](docs/images/gallery.jpg)

## Using it

**Desktop:** drop a `.blend` file on the window. The settings come from the file, except for the sampling, which starts at
1024 samples per pixel.

| Key | |
| --- | --- |
| <kbd>F12</kbd> | Render the current frame |
| <kbd>Ctrl</kbd> <kbd>F12</kbd> | Render the animation |
| <kbd>Esc</kbd> | Cancel |
| <kbd>Shift</kbd> <kbd>Alt</kbd> <kbd>S</kbd> | Save the image |

**Render Queue** lets you select several .blend files at once from the start screen or the Render Properties panel.
Click **Add .blend Files**, arrange the files in order and click **Start Queue**. Brender renders each animation from
its saved start to end frame using its own frame step and output settings. [Queue details](docs/details.md#render-queue)

Choose **Device → All GPUs** to split each frame across compatible Vulkan cards. Each card needs room for the scene
and full-frame buffers. After rendering, use the dropdown above the image to inspect passes. Save As exports the selected pass. Choose **Final Image** to save the composited frame.

**Command line:**

```powershell
brender-cli --list-gpus
brender-cli scene.blend -f 40 -o frame.png --device all
brender-cli scene.blend -f 1-250 -o out/frame_####.png --denoise --temporal --resume
```

`brender-cli --help` lists all options, and [docs/details.md](docs/details.md#command-line) explains them.

![A frame with simulated water, rendered with Brender](docs/images/water.jpg)

## Requirements

- Windows 10 (version 1903) or 11, 64 bit
- A graphics card with Vulkan ray queries. Everything here was tested on an NVIDIA RTX 4060 Ti only. OptiX denoising needs
  an NVIDIA card, shader execution reordering a card and driver that offer it.
- Without such a card, rendering on the processor still works

## Building

You need Visual Studio 2022, CMake, Ninja, Python 3, the [Vulkan SDK](https://vulkan.lunarg.com/) 1.4, the headers of the
[OptiX SDK](https://developer.nvidia.com/designworks/optix/download) 8.1, and the
[source tree of Blender](https://projects.blender.org/blender/blender) with its prebuilt Windows libraries. Brender was built
against Blender's commit `3af93cfbc6fa` (5.4 alpha).

1. Copy `paths.example.cmd` to `paths.cmd` and enter where Blender's source tree and the OptiX headers are.
2. Build the part of Blender that evaluates scenes. This takes a while, but only has to be done once.

   ```powershell
   eval\build_blender.cmd
   python eval\build_eval.py
   ```

3. Build Brender, then put the evaluation next to it.

   ```powershell
   .\run.ps1
   python eval\deploy.py
   ```

4. Start `build\Brender.exe`. To make the setup file and the portable zip, install
   [Inno Setup 6](https://jrsoftware.org/isinfo.php) and run `tools\package.ps1`.

## Where things are

| Folder | |
| --- | --- |
| [`src/render`](src/render) | Scene upload, render loop, denoising |
| [`src/nodes`](src/nodes) | Compiles shader node trees to Slang |
| [`shaders`](shaders) | The path tracer: materials, lights, volumes |
| [`src/scene`](src/scene), [`src/blend`](src/blend) | The scene and the `.blend` file format |
| [`src/gpu`](src/gpu), [`src/cpu`](src/cpu) | Vulkan, and its stand-in for the processor |
| [`src/ui`](src/ui) | The desktop application |
| [`eval`](eval) | The program around Blender's evaluation code |
| [`docs/details.md`](docs/details.md) | How it works, measurements, known differences to Cycles |
| [`research`](research) | Notes on making path tracing faster and less noisy |

## Not supported yet

- OSL: Script nodes and custom cameras
- Grease Pencil
- Path guiding is ignored, which only costs samples
- Add-ons and Python scripts stored in a file don't run

The full list is in [docs/details.md](docs/details.md#not-supported).

## License

[GPL-3.0](LICENSE). Brender builds on the work of others:

- [Blender and Cycles](https://www.blender.org): scene evaluation, reference for the renderer, data tables and MikkTSpace
  (GPL-2.0-or-later and Apache-2.0)
- [BUI](https://github.com/ppmpreetham/BUI): the interface with Blender's widgets and theme (GPL-3.0)
- [Slang](https://shader-slang.org), [Open Image Denoise](https://www.openimagedenoise.org),
  [Embree](https://www.embree.org), [LLVM](https://llvm.org), [OpenVDB](https://www.openvdb.org),
  [OpenImageIO](https://openimageio.org) and [OpenColorIO](https://opencolorio.org)

Blender is a trademark of the Blender Foundation.
