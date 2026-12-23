# More samples per second

## Volumes (largest measured cost)

| Idea | Correct | Notes |
| --- | --- | --- |
| Cached transmittance per light cell and lamp, corrected at random | yes | Targets the 32 % spent on volume shadows. A prototype exists but has not been timed. |
| Bake extinction and emission into one texture per volume | approximate | Replaces the full node graph per step by one or two texture reads. |
| Tighter majorant cells | yes | Cells are 8 voxels wide now. Smaller cells mean fewer false steps but more cells to walk. |
| [Unbiased ray marching](https://arxiv.org/pdf/2102.10294) (Kettunen 2021) | yes | Much lower error than ratio tracking per transmittance estimate (Snippet). |
| Fewer emission samples on indirect rays | yes | Measured: 6 % more noise and hardly faster. Not worth it. |

[Ghost ReSTIR](https://dl.acm.org/doi/10.1145/3799825.3818719) (2026) reports up to 30 % speedup over earlier volume ReSTIR (Snippet). It is made for real-time use.

## Shader execution reordering

Groups threads that run the same material. Supported by this GPU and driver (`VK_EXT_ray_tracing_invocation_reorder` reports
`REORDER`). It needs a ray generation shader; compute shaders cannot reorder.

| Source | Gain |
| --- | --- |
| [Khronos](https://www.khronos.org/blog/boosting-ray-tracing-performance-with-shader-execution-reordering-introducing-vk-ext-ray-tracing-invocation-reorder), Vulkan glTF path tracer | 47 % (Snippet) |
| [Indiana Jones](https://developer.nvidia.com/blog/path-tracing-optimization-in-indiana-jones-shader-execution-reordering-and-live-state-reductions/), RTX 5080 | 11 % less time, 24 % after shrinking the data kept per thread (Read) |
| [NVIDIA path tracing guide](https://github.com/NVIDIA-RTX/Whitepapers/tree/main/pt_performance_whitepaper), RTX 5090 | 12 % less frame time (Read, via summary) |
| [candela-rt](https://github.com/wesen/2026-11-21--pbr-spark/pull/2), hobby renderer | 12 to 21 % faster in some scenes, 24 to 39 % slower with meshes (Snippet) |

The last row is the warning: this renderer keeps a lot of data per path, which makes each reorder expensive. Shrink the path state first.

## First hit reuse

Trace and shade the camera ray once for 4 to 8 samples. No extra noise measured. The saving is below 25 %, because direct
light at the first hit still needs new samples. A path that scatters in a volume before the first surface cannot be shared this way.

## Megakernel or wavefront

- [Megakernel vs wavefront](https://arxiv.org/html/2605.27323) (2026), Vulkan ray queries, RTX 3060 Ti: 13.58 ms against 15.47 ms, about 14 % faster. One scene only (Read).
- [Laine 2013](https://research.nvidia.com/sites/default/files/publications/laine2013hpg_paper.pdf) found large gains with expensive materials, on much older GPUs (Snippet).
- Regeneration gains 2 % here (Measured).

SER gives a similar benefit for less work, so test it before any rewrite (Estimate).

## Acceleration structure

- Already built for fast tracing. Not compacted, which would mostly save memory.
- NVIDIA reports 14.7 to 11.4 ms after merging static meshes into one structure, in a deliberately extreme test (Read, via summary).
- Opacity micromaps: about 30 % lower tracing cost in a moderately alpha-tested scene according to the [SDK](https://github.com/NVIDIA-RTX/OMM) (Snippet). Nothing for solid meshes.

## Emulating the light that Cycles loses

It costs up to 24 % of the time. The learned guess already replaced most tree walks. Running it only where clamping or
roulette can matter would cut it further.

## What Blender itself did

- 5.1: 5 to 10 % faster on GPUs. 5.0: unbiased volumes became the default. 5.3: minor GPU optimizations and DLSS denoising in the viewport.
  ([5.0](https://projects.blender.org/blender/blender-developer-docs/raw/branch/main/docs/release_notes/5.0/cycles.md),
  [5.1](https://projects.blender.org/blender/blender-developer-docs/raw/branch/main/docs/release_notes/5.1/cycles.md),
  [5.3](https://projects.blender.org/blender/blender-developer-docs/raw/branch/main/docs/release_notes/5.3/cycles.md), Read)
- Cycles sorts its work by material in software, so Blender's developers doubted that SER would help it much
  ([2023 meeting](https://devtalk.blender.org/t/2023-09-05-render-cycles-meeting/30692), Snippet).
