"""Copies brender-eval.exe with the libraries and data it needs to build/evaluation, where Brender looks for it."""
import os, shutil, struct, sys

from paths import blender_source

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.dirname(here)
source = blender_source()
libs = os.path.join(source, "lib", "windows_x64")
out = os.path.join(root, "build", "evaluation")
version = "5.4"


def imports(path):
    """Names of the libraries a program loads at its start or on first use."""
    d = open(path, "rb").read()
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    count, size = struct.unpack_from("<H", d, pe + 6)[0], struct.unpack_from("<H", d, pe + 20)[0]
    sections = [struct.unpack_from("<IIII", d, pe + 24 + size + 40 * i + 8) for i in range(count)]

    def at(rva):
        for vs, va, rs, raw in sections:
            if va <= rva < va + max(vs, rs):
                return raw + rva - va
        return None

    text = lambda o: d[o:d.index(b"\0", o)].decode("latin1")
    names = []
    for entry, step, field in ((1, 20, 12), (13, 32, 4)):
        rva = struct.unpack_from("<I", d, pe + 24 + 112 + 8 * entry)[0]
        o = at(rva) if rva else None
        while o:
            name = struct.unpack_from("<I", d, o + field)[0]
            if not name:
                break
            names.append(text(at(name)))
            o += step
    return names


available = {}
for d, _, files in os.walk(libs):
    if "debug" in d.lower() or d.endswith("_d") or "site-packages" in d:
        continue
    for f in files:
        if f.lower().endswith(".dll"):
            available.setdefault(f.lower(), os.path.join(d, f))

os.makedirs(out, exist_ok=True)
# The Denoise node of the compositor loads these by itself.
for name in ("openimagedenoise_device_cpu.dll", "openimagedenoise_device_cuda.dll"):
    shutil.copy2(available[name], out)
exe = os.path.join(root, "build_blender", "bin", "brender-eval.exe")
shutil.copy2(exe, out)
todo, done, system = [exe], set(), set()
while todo:
    for name in imports(todo.pop()):
        key = name.lower()
        if key in done:
            continue
        done.add(key)
        if key in available:
            shutil.copy2(available[key], out)
            todo.append(available[key])
        else:
            system.add(key)

data = os.path.join(out, version)
if not os.path.isdir(data) or "data" in sys.argv:
    shutil.rmtree(data, ignore_errors=True)
    release = os.path.join(source, "release")
    skip = shutil.ignore_patterns("__pycache__", "*.pyc", "locale", "studiolights", "icons_svg", "alembic", "colormanagement_src", "test", "tests", "idlelib", "tkinter", "turtledemo", "lib2to3", "ensurepip", "site-packages", "*.pdb", "*_d.*", "*.lib", "*.exe", "include", "libs", "distutils")
    shutil.copytree(os.path.join(release, "datafiles", "colormanagement"), os.path.join(data, "datafiles", "colormanagement"), ignore=skip)
    shutil.copytree(os.path.join(release, "datafiles", "fonts"), os.path.join(data, "datafiles", "fonts"), ignore=skip)
    assets = os.path.join(source, "assets")
    if os.path.isdir(assets):
        shutil.copytree(assets, os.path.join(data, "datafiles", "assets"), ignore=skip)
    shutil.copytree(os.path.join(source, "scripts"), os.path.join(data, "scripts"), ignore=shutil.ignore_patterns("__pycache__", "addons_core", "presets", "templates_*", "bl_app_templates_system"))
    python = os.path.join(libs, "python", "313")
    shutil.copytree(python, os.path.join(data, "python"), ignore=skip)
size = sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(out) for f in fs)
print(f"{size / 1e6:.0f} MB in {out}\nfrom Windows: {' '.join(sorted(x for x in system if not x.startswith('api-ms')))}")
