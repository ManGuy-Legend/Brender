# Less noise per sample

## Path guiding

Learns where light comes from and sends bounce rays there. Unbiased when mixed with normal BSDF sampling.

| Method | Result | Basis |
| --- | --- | --- |
| Practical Path Guiding (Mueller 2017, 2019) | Baseline of most papers. Tree over position and direction. | Snippet |
| Variance-aware guiding (Rath 2020) | About 4x over no guiding in realistic scenes, according to its authors. In a later comparison 0.64x to 1.46x of PPG. | Snippet, [Read](https://arxiv.org/html/2504.04315v1) |
| [Neural Parametric Mixtures](https://arxiv.org/html/2504.04315v1) | Error 1.38x to 4.69x lower than PPG (product version). RTX 3070, about 10 to 15 s of training, light sampling was switched off in the test. | Read |
| [Guiding for wavefront tracers](https://arxiv.org/html/2405.06997) | A sample costs 2.0x to 3.3x as much. Loses to plain path tracing at equal time in 3 of 5 scenes. Only 1 to 4 MB of scene memory. | Read |
| [Markov chain guiding](https://dl.acm.org/doi/10.1145/3728296) (2025) | Hash grids with one direction lobe each, unbiased, handles single scattering in volumes, cost similar to ReSTIR. | Snippet |
| [Disney Hyperion](https://www.yiningkarlli.com/projects/pathguidinginzootopia2.html) with OpenPGL | 2.16x more efficient in one Zootopia 2 scene, no efficiency gain in another. | Read |

**For this renderer:** the hash grid variant fits best, because light cells already exist. Direct light is sampled by learned
probabilities already, so the gain is limited to indirect light. Expect little in the test scene.

## Roulette and splitting

- [EARS](https://graphics.cg.uni-saarland.de/publications/rath-sig2022.html) learns when to stop a path and when to split it. Up to 4x over
  adjoint-driven roulette (Snippet).
- [MARS](https://arxiv.org/html/2410.20429) also chooses how many light, BSDF and guided samples to take. 1.32x over EARS on average with path
  guiding, 2.6x over plain bidirectional path tracing (Read). CPU only, and the overhead hurts short renders.
- First hit reuse is the simplest form of splitting. It adds no noise here, see 1-measurements.md.

## Choosing lights

- This renderer already learns light probabilities per cell. That is close to the learned methods below.
- [Neural sampling of many lights](https://arxiv.org/html/2505.11729v1) (2025): lower FLIP error than light trees, ReSTIR and learned clusters in all
  8 scenes at equal time, for example 0.091 against 0.313 for a light tree in the bedroom scene. RTX 4090, 15 % of samples used for training (Read).
- [ReGIR for offline rendering](https://tomclabault.github.io/blog/2025/regir/): candidate lights stored in a hash grid. In Bistro at a cell size of 1 it needs
  5.41 s against 48.23 s with power sampling and 6.65 s with a light tree. In a simpler room power sampling wins (Read).
- [Neural visibility cache](https://arxiv.org/html/2506.05930v2): learns which lights are visible. FLIP 0.298 against 0.361 for ReSTIR with 32 lights (Snippet).

These pay off with hundreds of lights or more. The test scene has 21 light groups.

## ReSTIR

Reuses good samples between pixels and frames. Excellent at 1 sample per pixel.

- [ReSTIR PT Enhanced](https://research.nvidia.com/labs/rtr/publication/lin2026restirptenhanced/) (2026): 2x to 3x faster than ReSTIR PT with lower error (Read, abstract).
- The [GRIS paper](https://graphics.cs.utah.edu/research/projects/gris/sig22_GRIS.pdf) says correlation between frames hinders convergence in offline rendering. It suggests
  independent frames with spatial reuse only (Snippet).

At 1024 samples a learned sampler gives much of the same benefit without correlation (Estimate).

## Control variates and neural caches

- [Neural two-level Monte Carlo](https://arxiv.org/html/2412.04634v1): a small network predicts light, a few paths correct it. The unbiased version has 3x to 5x lower
  squared error than path tracing at equal time with 2 samples per pixel on an RTX 3080. Weak around bushes and other complex occlusion (Read).
- The same idea works without a network: store the mean transmittance from each light cell to each lamp, use it for most
  shadow rays, and correct it at random with a real march. It stays unbiased and targets the biggest cost in the test scene (Estimate).

## Sample sequences

- [SZ sequences](https://arxiv.org/html/2505.20434v1): replacement for Sobol matrices at the same speed, up to 1.93x lower error in the authors' best scene (Read).
- Here Sobol is only 6 % better than random numbers, so expect a few percent.
- Blue noise spreads error so that it looks finer. It helps at low sample counts and before denoising (Snippet).

## Materials and caustics

- [Bounded VNDF sampling](https://dl.acm.org/doi/fullHtml/10.1145/3610543.3626163): fewer wasted rays on rough reflections, small change, unbiased (Snippet).
- Specular manifold sampling and photon methods help with caustics through glass or water. Large effort, no use in the test scene.
