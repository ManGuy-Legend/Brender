"""Where the Blender source tree is: BLENDER_SRC from the environment or paths.cmd, or else the folder next to this project."""
import os, re

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def blender_source():
    path = os.environ.get("BLENDER_SRC")
    local = os.path.join(root, "paths.cmd")
    if not path and os.path.isfile(local):
        found = re.search(r"^\s*set\s+BLENDER_SRC=(.+?)\s*$", open(local, encoding="utf-8").read(), re.M | re.I)
        path = found and found.group(1)
    path = os.path.normpath(path or os.path.join(root, "..", "blender"))
    if not os.path.isdir(os.path.join(path, "source", "blender")):
        raise SystemExit(f"The Blender source tree was not found at {path}. See paths.example.cmd.")
    return path
