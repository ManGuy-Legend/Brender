# The same picture from fewer samples

## Denoising

| Denoiser | Notes | Basis |
| --- | --- | --- |
| [Open Image Denoise](https://github.com/RenderKit/oidn) 2.5.1 | Runs on NVIDIA GPUs. Better quality since 2.3 when albedo and normal images are denoised first. | Read |
| OptiX denoiser | NVIDIA only. 85.5 ms against 19.5 ms for OIDN in one comparison. RenderMan 28 removed it. | Snippet |
| [StatER](https://users.cg.tuwien.ac.at/~hiroyuki/StatER/) (2025) | Statistics instead of a neural network, no invented detail, gets more accurate with more samples. Aimed at a few hundred samples per pixel. Code available. | Read, abstract |
| Disney RaNAD and KPAL (2026) | Claim to beat OIDN 2.4.1 on their own data. | Snippet |
| DLSS Ray Reconstruction, NRD | For moving real-time images. Not suited to a still. | Estimate |

**For this renderer:** OIDN first. It needs two more images, albedo and normal at the first hit, plus the library.
The time per image is far below one second, so it costs almost nothing next to a 35 s render.

Risks: smeared block textures, lost smoke detail, and flicker in animations if frames are denoised one by one.
How many samples it saves here has not been measured. The way to find out is to denoise 16 to 512 samples and compare each with the 8192 sample render.

StatER is the interesting second choice, because it is made for the sample counts used here and does not invent detail.

## Adaptive sampling

Stops working on pixels that are already clean.

- [GPU path tracer test](https://tomclabault.github.io/blog/2024/per-pixel-adaptive-sampling/): 1.67x to 6.87x faster to reach the same noise threshold. The gain grows with stricter targets (Read).
- Cycles calls this the noise threshold. The reference image was rendered without it.
- RenderMan 28 now stops earlier as well (Snippet).

Details that matter:

- Judge noise after the view transform. Dark areas otherwise get too many samples.
- Require a minimum number of samples, and look at neighbouring pixels too. Otherwise caustics keep dark holes.
- Work on blocks of pixels, so whole groups of threads stop together.
- Stopping based on the same samples that form the image adds a small bias. More minimum samples make it smaller.

The test scene is noisy nearly everywhere, so expect less than in scenes with a large sky or plain areas (Estimate).

## Radiance caches

Paths stop early and read stored light instead.

- SHaRC: frame time 4.30 to 3.69 ms, together with SER 3.31 ms, RTX 5090
  ([NVIDIA guide](https://github.com/NVIDIA-RTX/Whitepapers/tree/main/pt_performance_whitepaper), Read, via summary).
- Biased: light blurs within a cell and can leak through thin walls. This breaks the goal of matching Blender, so it only suits a preview mode.
- The unbiased alternative is a cache plus random correction, see 2-sampling.md.
