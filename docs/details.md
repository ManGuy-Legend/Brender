# How Brender works

This goes with the [README](https://github.com/ManGuy-Legend/Brender#readme).

A path tracer for `.blend` files that runs without an installed Blender. Its render engine, Sloples, compiles the
material node trees of a scene to Slang and renders on the graphics card through Vulkan ray queries, or on the processor.
The Blender and Cycles sources are the reference for the file format, the closures and the sampling.

Everything that happens in a scene before and after path tracing is done by Blender's own code: `brender-eval.exe` is built
from Blender's source tree and holds its dependency graph, modifiers, geometry nodes, simulation and
compositor, but no renderer and no user interface. Brender starts it in the background and gets evaluated scenes from it.

## Build and run

Needs Visual Studio 2022, CMake, Ninja, the Vulkan SDK, the headers of the OptiX SDK 8.1, and the source tree of Blender with
its prebuilt libraries. `paths.cmd` tells where the last two are, see `paths.example.cmd`. `run.ps1` builds everything into
`build/`: the desktop application `Brender.exe`, the command line renderer `brender-cli.exe` and `brender_cpu.dll` for
rendering on the processor.

The evaluation is built on its own, which is only needed again after a change in `eval/` or in the Blender sources:

    eval/build_blender.cmd        # the parts of Blender it needs, to build_blender/
    python eval/build_eval.py     # brender-eval.exe, to the same place
    python eval/deploy.py         # copies it with its libraries and data to build/evaluation/

## Desktop application

    ./build/Brender.exe [scene.blend] [--render]

Open a `.blend` file with the button, from the recent files, by dropping it on the window or with Ctrl O. The settings on
the right come from the file, except for the sampling: 1024 samples for every pixel, without a noise threshold.
"Use Settings From File" takes the file's own sampling. A setting that is not edited keeps following its animation.

- Render Engine has one entry so far, Sloples. Device offers GPU (default), CPU and All GPUs.
- Render Image (F12) renders the current frame and keeps it in the window; save it with Save As.
- Render Animation (Ctrl F12) renders from the start to the end frame and saves every image to the output path.
  As in Blender, `####` in the path is the frame number and existing files are replaced.
- Resume Animation appears when an animation of the open file was cancelled or cut short, also after the program was
  closed. It goes on with the settings the animation was started with and leaves out frames that are saved already. The
  settings are kept in `%APPDATA%\Brender\animations` until the last frame is done. Without such a record, it offers to
  complete the frames found at the output path with the current settings. Images get their name only once they are
  complete, so a frame that was cut short is rendered again.
- Esc cancels. The viewport shows the render while it is path traced: the wheel zooms, dragging pans, Home fits the image.
- Color management also changes a finished image. Denoiser and compositor run once the frame is finished.

The interface is drawn with [BUI](https://github.com/ppmpreetham/BUI) 0.6.0, a C library with Blender's widgets and
theme. `extern/bui` holds the parts that are used; its only change is the version number written into `CMakeLists.txt`.
BUI is licensed under GPL-3.0 and the evaluation is Blender code, so Brender as a whole falls under the GPL, version 3, when
it is distributed.

### Live preview and render passes

Press F11 to start or stop **Live Preview**. It renders the current camera view, follows changes to the frame and render
settings after a short pause, and checks the .blend file for saves. Save the scene in Blender for geometry and material
changes to appear. Shader compilation can delay a restart. Press F12 to switch directly to a full render.

Under **Preview & Passes**, the default draft uses 25% of the final width and height and at most 32 samples. The
preview itself does not write an animation frame. Zoom, pan and display adjustments work in the preview.
The sample and resolution settings for final renders stay unchanged.

The dropdown above a finished image lists **Final Image**, each rendered layer's Combined image before compositing,
Debug Sample Count and the other passes requested by the scene. Check **Depth and Normal** to collect those two
passes even if they are disabled in the file. The viewer scales depth and sample counts for display, maps normals
to RGB and colors IDs for inspection. Switching passes does not render again. Live Preview remembers the selected
pass across edits. Save As always saves the final image at the rendered resolution, even while viewing a data pass.
For animations, the viewer retains passes from the last rendered frame only.

### Render queue

1. Open a file and set the output path and format. Both queued stills and ranges use animation numbering.
2. Choose **Add Frame** or **Add Range**. Each item keeps its file, frame selection, output pattern, device and settings.
   Open another scene or change the settings to add another item. The file contents are read when the job runs.
3. Pick an item in the list to inspect its path, move it up or down or remove it. Start Queue runs from the top.
   Choose distinct output paths for variants. Existing images at the target paths are replaced.
4. **Pause After Item** finishes the current item. Esc stops the render and keeps unfinished work. On an error,
   the queue stops at the failed item. Start Queue continues from the first outstanding frame.

The desktop stores pending jobs in %APPDATA%/Brender/queue.txt and updates the list as frames finish.
Reopening Brender loads the list and waits for Start Queue. The queue is independent of Resume Animation.

### Multiple GPUs

**All GPUs** divides each view layer into equal horizontal bands. Each device traces its own pixels in full-frame
coordinates. Adaptive sampling includes a neighbouring row. Brender combines the bands and passes before denoising
and compositing once. Each device needs room for the scene and full-size buffers. The cards do not pool memory.
A slow card can hold up the frame. With one compatible GPU, All GPUs uses that card.

Run `brender-cli --list-gpus` to see device numbers. Use `--device all` for automatic selection or `--gpus 0,1` for a
specific set. GPU numbers are zero-based. The default still uses one GPU.

After building, run `python tools/test_multi_gpu.py` with the path of a Blender executable as its argument. The test
renders a small scene using one and two logical devices on the first card, compares the images, then exercises
automatic selection and a short temporal animation. Testing on different physical GPUs still requires those cards.

## Setup file

    pwsh tools/package.ps1

builds the application and packs it with everything it needs into `dist/Brender-Setup.exe`, with Inno Setup 6, and into
`dist/Brender-portable.zip`. Both hold the same files. The icon comes from `assets/brender.ico`, made by
`tools/make_icon.py`. This file is installed as the read me.

The source code of a release is its tag in https://github.com/ManGuy-Legend/Brender, and Blender's commit `3af93cfbc6fa` from
https://projects.blender.org/blender/blender for the scene evaluation.

## Updates

The desktop application reads `update.txt` from the newest release on GitHub when it starts, unless *Check for Updates at
Start* is off, and when *Help > Check for Updates* is picked. GitHub sees the address of the computer and the version of
Brender, nothing else is sent. The command line renderer never connects to anything.

`update.txt` names the version, the size and the SHA-256 checksum of the setup file, and starts with a signature of all
that (ECDSA with P-256). The program holds the public key (`src/ui/Updater.cpp`), the private one is only on the computer
that releases are made on. So a changed file is refused, no matter if it was changed on the way or on GitHub:

- `update.txt` counts only with a valid signature and only for a higher version than the one that runs.
- The setup file is compared with the signed checksum after the download, and again right before it starts. It is locked
  against changes in between.

Nothing is downloaded without a click, and not while something renders. The setup file waits for the program to end,
replaces it and starts it again. It does not start while other windows or renders of the same installation run.

A release is made with

    pwsh tools/release.ps1 -NotesFile notes.md -Short 'What is new', 'in a few lines'

after raising the version in `src/version.h` and pushing. The script builds and signs everything, uploads it to a draft,
compares the checksums and only then publishes it. It needs the private key in `%USERPROFILE%\.brender\update-key.pem`.
Without that key no installed copy accepts an update anymore, so it needs a safe copy somewhere else.

## Command line

    ./build/brender-cli.exe scene.blend -f 40 -o render.png

| Option | Meaning |
| --- | --- |
| `-f <n>` | frame, default is the one stored in the file; `-f 10-20` or `-f 10-20:2` renders an animation |
| `--resume` | leave out frames of the animation that are saved already |
| `-o <image>` | output with compositor and view transform; `.exr` stays scene linear |
| `--linear <file.exr>` | also save the scene linear render |
| `--samples <n>`, `--percentage <n>` | samples per pixel (default 1024) and resolution |
| `--device gpu\|cpu\|all` | default GPU, processor or all compatible GPUs |
| `--list-gpus`, `--gpus 0,1` | list compatible GPUs or select devices by index |
| `--noise-threshold <x>`, `--min-samples <n>` | adaptive sampling, off by default |
| `--file-samples` | use the sample count and noise threshold stored in the file |
| `--denoise`, `--no-denoise` | denoising, the default comes from the file |
| `--denoiser oidn\|optix` | the default comes from the file |
| `--temporal` | denoise animations with the help of the frames before |
| `--cheaper-volumes` | approximate volume objects in shadows and indirect light |
| `--ser on\|off\|auto` | shader execution reordering, by default used where it is faster |
| `--denoise-options "passes prefilter quality gpu"` | as numbers, see `--help` |
| `--passes <prefix>` | save what the denoiser gets: albedo, normal and with `--temporal` motion |
| `--training <n>` | samples used to learn light selection, 0 turns it off |
| `--keep-light` | keep the light that Cycles loses, see below |
| `--look "px py pz tx ty tz"` | look from one point at another |
| `--no-compositor`, `--validation`, `-v` | skip the compositor, Vulkan validation, verbose |
| `--components <mask>`, `--define "NAME VALUE"` | debugging, see `shaders/pathtrace.slang` |

`scene_dump`, `node_dump` and `blend_dump` print the loaded scene, the generated shader code and the
raw file blocks.

## Layout

- `eval` the program around Blender's evaluation code and the protocol between it and Brender (`Stream.h`)
- `src/blend` file format, `src/scene` the scene that is rendered, read from the evaluation
- `src/nodes` node tree to Slang compiler
- `src/gpu` Vulkan and Slang wrappers, `src/cpu` the same interface for the processor
- `src/render` scene upload, render loop, image output
- `src/ui` desktop application: window, viewport, the thread that renders and the updater
- `shaders` closures, node functions, tracing and light sampling, the integrator

## Device

Both devices run the same shader code and give the same image: 20 test scenes differed by less than 0.4 % on average, only
through the order of random numbers. For the processor, Slang writes the shaders as C++, Clang compiles them in memory and
Embree traces the rays. All threads are used at a lower priority, so the desktop stays usable.

The graphics card is much faster. The test scene at 480x270 with 48 samples takes 0.18 s on an RTX 4060 Ti and 5.9 s on a
Ryzen 5 7600.

## Shader execution reordering

Graphics cards run threads in groups that have to do the same work. Reordering sorts the threads by the material they hit
(`VK_EXT_ray_tracing_invocation_reorder`), which needs a ray generation shader instead of a compute shader. Which way is
the fastest depends on the scene, so the first batches of each frame try all three in turn: compute shader, ray generation
shader, and the same with reordering. Their samples are part of the image like any others. The test runs again when a
render suddenly gets much slower, because reordering suffers most when another program uses the graphics card.

Time per sample at 480x270 on an RTX 4060 Ti, in milliseconds:

| | Compute | Ray generation | Reordering |
| --- | --- | --- | --- |
| Test scene, frame 40 | 2.8 | **2.1** | 3.0 |
| Test scene, frame 900, with water | 9.2 | 7.2 | **3.3** |
| Twelve kinds of materials | 16.1 | 13.7 | **5.4** |
| Glass spheres | **0.14** | 1.03 | 1.25 |

Reordering changes how numbers are rounded, so some paths take another turn. The differences shrink with more samples and
have no direction: between 192 and 3072 samples they fell from 0.4 to 0.1 %.

## Cheaper volumes

Off by default, a tick box in the Volumes panel. Smoke and fire are averaged over cells of three voxels. Shadows, bounced
light and rough reflections march through these cells instead of evaluating the volume material at every step. The camera
and mirrors still see every voxel. This is for volume objects, volumes inside meshes such as water are cheap already.

The test scene takes 26 % less time (24.8 s instead of 33.5 s) and a scene with colored, scattering smoke 37 % less. The
brightness stays within 0.05 %, and blocks of 16 pixels within 1.4 %.

## Adaptive sampling

Off by default. With a noise threshold, pixels stop once their noise is below it. The settings, the convergence test and
the checks after every 16th sample are the same as in Cycles. Unfinished pixels are collected in a list, so finished ones
cost nothing.

Measured on the test scene at 480x270 with the file's settings (up to 1600 samples): 612 samples per pixel on average.
The squared error is about a third lower than a fixed number of samples would be expected to reach with the same work.
Stopping early makes the image 0.9 % darker, because pixels that look too dark by chance stop first. More minimum samples
reduce this (`--min-samples 256`: 0.6 % darker, 691 samples). Higher thresholds save more, but were up to 2 % darker.

## Denoising

The denoiser is Intel Open Image Denoise or the one of OptiX, which is part of the driver of NVIDIA graphics cards.

Open Image Denoise 2.5 runs on the finished frame, on the GPU by default and on the processor when that fails.
The albedo and normal passes follow the rules of Cycles: mirrors and glass record what they show, and emission counts as
albedo. Passes, prefilter and quality have the same choices as in Blender and come from the file.

Measured on the test scene at 1920x1080 with 64 samples, as squared error relative to the brightness against a render
with 8192 samples:

| | Error (x 1000) | Denoising time |
| --- | --- | --- |
| Not denoised | 86.1 | |
| Albedo and normal, accurate prefilter, high quality (default) | 1.6 | 0.43 s |
| Fast prefilter | 2.0 | 0.21 s |
| Fast quality | 2.4 | 0.30 s |
| Albedo only | 2.3 | 0.30 s |
| No passes | 2.8 | 0.23 s |
| Default on the processor | 1.6 | 6.3 s |

The denoised image is 0.4 % darker. Recording the passes slows path tracing by a few percent at most.

### Temporal denoising

Off by default, a tick box in the Denoise panel that works with both denoisers. A denoiser leaves soft blotches behind,
which are others in every frame and flicker in an animation. `src/render/History.cpp` finds the place of every surface
in the frame before, also with motion blur, and averages the light there over about six frames. Only the brightness of
small areas is averaged, so textures stay sharp. Where the light differs by more than noise explains, the old frames
follow the new one or are dropped. Mirrors, glass, water, smoke and fire are not touched.

Mean absolute error in blocks of 12 pixels on surfaces, of 255, with Open Image Denoise at 480x270:

| | Error | Flicker |
| --- | --- | --- |
| Frames 40 to 47, 32 samples | 0.51 | 0.67 |
| with temporal denoising | 0.38 | 0.50 |
| Frames 900 to 906 with water, 64 samples | 0.36 | 0.41 |
| with temporal denoising | 0.26 | 0.18 |

That is worth about 1.8 times as many samples in the first case. OptiX has a temporal mode of its own, which was tried
first: it gave the frame before little weight and got worse around the flames.

The first frames after a resume have no frames before them, so they are denoised on their own.

## Baked liquid

The Aquaflow Fluids add-on stores its liquid outside the `.blend` file and fills the empty output objects on every frame
change. The renderer reads the same cache by itself (`src/scene/Aquaflow.cpp`): the surface and the whitewater of the
newest baked frame that is not after the current one, with the display settings of the domain. When the cache is missing,
the mesh stored in the file is used and a warning is shown.

Whitewater is a point cloud, drawn as exact spheres. A volume shader on a mesh (absorption, scatter or emission) fills
the mesh evenly. Checked against scenes with a known result: absorption, nested meshes, a camera inside the liquid,
white scattering and clear or rough glass in white surroundings, and the size, attributes and lighting of spheres.

Water costs time. The test scene at 1920x1080 with 192 samples takes 12 s at frame 900, against about 7 s for the dry
frame 40. Without shader execution reordering it was 26 s. The first water frame also waits 40 to 50 s for its shaders, later frames 0.3 s.

## Test scene

`blenderMC_spbr_KCYCLES1.blend`, frame 40, 1920x1080, 1024 samples, not denoised (`--no-denoise`), RTX 4060 Ti:

| | Render time |
| --- | --- |
| Blender 5.3.1, Cycles (the reference image) | 125.46 s |
| This renderer | 33.5 s |
| with Cheaper Volumes | 24.8 s |

The time was measured with only the desktop using the GPU and leaves out about 7 s of setup. Before the ray generation
shader it was 34.6 to 39.3 s, depending on what else the computer did.
Compared in 40 pixel blocks, the average difference to the reference is 0.3 of 255 and the largest is 1.9.
At the same number of samples the image also has less noise than the reference: Cycles would need roughly
2 to 6 times as many samples, depending on the surface.

### Light that Cycles loses

Cycles is slightly biased, and this renderer reproduces that on purpose (`lampShare()` in `shaders/trace.slang`):

- A lamp hit inside a volume is not divided by the Russian roulette probability of that ray segment.
- Indirect samples are clamped, which costs more light the less often a lamp is picked by the light tree.

Both depend on the light tree. Cycles assumes an emission of one for every material with a linked emission
strength, so in this scene all walls compete with the lamps. `src/render/LightTree.cpp` rebuilds the top
level of that tree to get the same probabilities. `--keep-light` turns all of this off: the corridor then
gets 3 to 4 % brighter than in Blender. Not covered: lamps lighting volumes, and the share of environment lights in the tree.

## Coverage

- Objects: modifiers, geometry nodes, instances, particles, hair, curves, text, metaballs, volumes, point clouds, constraints,
  drivers, NLA, shape keys, baked simulations
- Shading: every shader node but one (Script), and displacement, thin film, volumes in the world and in meshes, light nodes,
  light linking, images from sequences, movies and UDIM tiles, all color spaces of Blender's configuration
- Rendering: motion blur, all panoramic lenses, stereo, several scenes and view layers, holdout, shadow catchers, fast global
  illumination, importance sampling of the environment, render passes with Cryptomatte, AOVs and light groups
- After rendering: the whole compositor, the sequencer, both denoisers

## Not supported

These print a warning and are skipped or approximated:

- Script nodes and custom cameras, which are written in OSL
- Grease Pencil objects
- Attributes at the hit point of a Raycast node
- The Vector pass of a panoramic camera is empty
- Light groups of volumes: all volumes of a scene count as part of the first one's group
- Volume shaders on meshes after the first 65536 objects

Without a warning:

- Path guiding is ignored. The image stays the same, but may need more samples where guiding helps.
- Add-ons, and scripts and handlers stored in the file, do not run. Aquaflow's liquid is the exception, see above. Python
  expressions of drivers work as far as Blender allows them without "Auto Run Python Scripts"; others keep their value.
