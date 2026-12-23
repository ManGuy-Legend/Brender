# Measurements on the test scene

1920x1080, RTX 4060 Ti, on a copy of the renderer. The scene has 46,750 triangles, 21 light groups, 128 emitters and
4 volumes. The desktop shares the GPU, so single timings vary by up to about 15 %. Interleaved timings show the best of 3 or 4.

## Time by path length (192 samples, single runs)

| Bounces allowed | Time |
| --- | --- |
| 0 | 1.92 s |
| 1 | 4.22 s |
| 2 | 5.87 s |
| 4 | 7.26 s |
| all | 7.15 s |

Most of the time goes into the first two bounces. Paths average 3.24 segments.

## Time by kind of work

Switching a part off gives an upper limit for what optimizing it can save. These images are wrong, only the time matters.

| Variant (128 samples, best of 3) | Time | Saved |
| --- | --- | --- |
| normal | 5.37 s | |
| no volume shadows | 3.66 s | 32 % |
| no volume marching after the first hit | 3.61 s | 33 % |
| `--keep-light` (no emulation of light lost by Cycles) | 4.08 s | 24 % |

Doing a part twice gives a second, rougher view (single runs, about 4.9 s normally): closest hit rays +1.0 s, shadow rays
+0.9 s, volume shadows +1.8 s, volume marching +1.1 s, material evaluation about +1.9 s.

**Volumes take up to about two thirds of the time.** Every shadow ray to a torch ends inside a flame volume and marches
through it with ratio tracking. Indirect rays also evaluate the full volume material several times per cell.

## Idle threads

| | Busy threads | Time (160 samples, best of 4) |
| --- | --- | --- |
| normal | 58 % | 6.62 s |
| finished paths replaced at once (regeneration) | 87 % | 6.50 s |

Idle threads are not the main limit here, since filling them gains only 2 %.

## Noise

Error against an 8192 sample render of the same renderer with another seed, 128 samples, relative squared error x 1000.

| Variant | Error | Remark |
| --- | --- | --- |
| normal (Owen scrambled Sobol) | 39.86 | |
| plain random numbers | 42.43 | 6 % more |
| one camera ray shared by 2 samples | 39.86 | same |
| shared by 4 | 40.07 | same |
| shared by 8 | 40.13 | same |
| indirect volume emission evaluated for 1 in 4 cells | 42.24 | 6 % more; barely faster in one run (5.47 s against 5.61 s) |

- The sample sequence matters little in this scene, so better sequences cannot gain much.
- Camera rays contribute almost no noise. Tracing and shading the first hit once for 4 to 8 samples would lose nothing.
  Paths without bounces cost 27 % of the time, but that includes direct light, which still needs new samples.

## Not measured

Denoising quality, adaptive sampling, SER, path guiding, cached transmittance, and the real time saved by first hit reuse.
