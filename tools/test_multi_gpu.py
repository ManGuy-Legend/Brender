"""Exercise the real band renderer, even on a machine with one GPU.

Run after building and deploying the evaluator. Pass the Blender executable
as the first argument if it is not on PATH.
"""
from pathlib import Path
import subprocess
import sys
import tempfile


CLI = Path(__file__).resolve().parents[1] / "build" / "brender-cli.exe"
SCENE = """
import bpy, sys
scene = bpy.context.scene
scene.render.engine = 'CYCLES'
scene.render.resolution_x = 201
scene.render.resolution_y = 133
scene.render.resolution_percentage = 100
scene.view_layers[0].use_pass_z = True
scene.view_layers[0].use_pass_normal = True
bpy.ops.wm.save_as_mainfile(filepath=sys.argv[-1])
"""


def main():
    blender = sys.argv[1] if len(sys.argv) > 1 else "blender"
    subprocess.run([CLI, "--list-gpus"], check=True)
    with tempfile.TemporaryDirectory(prefix="brender-test-") as folder:
        work = Path(folder)
        scene = work / "cube.blend"
        subprocess.run([blender, "-b", "--factory-startup", "--python-exit-code", "1",
                        "--python-expr", SCENE, "--", scene], check=True)

        def render(name, *options):
            subprocess.run([CLI, scene, "-o", work / name, *options], check=True)

        # The same hardware and fixed sampling isolate band coverage from
        # rounding differences between vendors and adaptive convergence.
        fixed = ["--samples", "32", "--no-denoise", "--ser", "off"]
        render("single.png", "--gpus", "0", *fixed)
        render("bands.png", "--gpus", "0,0", *fixed)
        if (work / "single.png").read_bytes() != (work / "bands.png").read_bytes():
            raise RuntimeError("Single and split renders differ on the odd-sized scene")
        render("all.png", "--device", "all", *fixed)
        render("frame_####.png", "--gpus", "0,0", "-f", "1-3", "--denoise", "--temporal",
               "--samples", "64", "--noise-threshold", "0.05", "--min-samples", "4",
               "--passes", work / "aux")
        for frame in range(1, 4):
            for pattern in ("frame_{:04d}.png", "aux_normal{:04d}.exr", "aux_albedo{:04d}.exr", "aux_motion{:04d}.exr"):
                if not (work / pattern.format(frame)).stat().st_size:
                    raise RuntimeError(f"Empty output for frame {frame}")
        print("Split frame, automatic selection and temporal rendering passed.")


if __name__ == "__main__":
    main()
