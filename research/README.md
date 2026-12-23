# Making the path tracer faster and less noisy: findings

Research from 2026-12-22 for this renderer (Vulkan ray queries, Slang, RTX 4060 Ti) and the test scene
`blenderMC_spbr_KCYCLES1.blend`, frame 40.

- [1-measurements.md](1-measurements.md): where time and noise come from in the test scene
- [2-sampling.md](2-sampling.md): less noise per sample
- [3-gpu-speed.md](3-gpu-speed.md): more samples per second
- [4-denoising-adaptive.md](4-denoising-adaptive.md): the same picture from fewer samples

How sure each claim is:

- **Measured**: tested here, on a copy of this renderer.
- **Read**: taken from the text of the paper or page.
- **Snippet**: only seen in a search summary or abstract. Check before relying on the number.
- **Estimate**: my own judgement, not tested.

## Ranking for this renderer

| # | Technique | Expected gain | Image stays correct | Work | Basis |
| --- | --- | --- | --- | --- | --- |
| 1 | Denoise with Open Image Denoise, render fewer samples | largest, not measured yet | no, small bias and possible lost detail | small | Snippet, Estimate |
| 2 | Cheaper volumes (**added**, 26 % less time, see the main README): cached transmittance to lamps, baked extinction and emission | at most about 30 % less time for volume shadows and 30 % for indirect volume marching | yes for the cached version with random correction, approximate for baking | medium | Measured ceiling |
| 3 | Adaptive sampling (**added**, see the main README) | 62 % fewer samples with the file's settings at 480x270 | almost, 0.9 % darker | done | Measured |
| 4 | Reuse the first hit for several samples | below 25 % less time | yes | small | Noise measured, time not |
| 5 | Shader execution reordering (SER) (**added**, 2 to 3 times faster with water, see the main README) | 11 to 47 % in other path tracers | yes | medium, needs a ray generation shader | Read |
| 6 | Path guiding | about 1.5x to 4x on hard indirect light, can lose on easy scenes | yes | large | Read |
| 7 | Efficiency-aware roulette and splitting (EARS, MARS) | up to 4x reported over older roulette | yes | large | Snippet, Read |
| 8 | Cheaper emulation of the light Cycles loses | at most 24 % less time | yes | medium | Measured ceiling |
| 9 | Radiance cache (SHaRC) | 14 % less frame time in NVIDIA's test | no, biased | medium | Read |
| 10 | Better sample sequences (SZ) | a few percent here | yes | small | Measured, Read |
| 11 | Path regeneration | 2 % | yes | small | Measured |

Gains do not simply multiply. Items 2, 4 and 8 cut partly overlapping work.

## Suggested order

1. Volumes (2) and first hit reuse (4). They keep the image the same and target measured costs.
2. SER (5), because this GPU and driver support it and materials vary a lot between bounces.
3. Denoising (1) as an option that is off by default. Adaptive sampling (3) is done.
4. Path guiding (6) only when a scene is dominated by hard indirect light.

## Not worth it for a still image

- Temporal ReSTIR. Reused samples are correlated between frames, which hinders convergence. See 2-sampling.md.
- Real-time denoisers (NRD, DLSS Ray Reconstruction). They are built for 1 to 4 samples per pixel and moving images.
- Opacity micromaps, unless a scene has a lot of cut-out foliage.
