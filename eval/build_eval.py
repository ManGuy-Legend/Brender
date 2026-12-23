"""Builds brender-eval.exe: compiles brender_eval.cc like Blender's creator.cc and links it in its place.

Usage: python build_eval.py [compile]   (needs the finished build of build_blender.cmd, "compile" only its headers)"""
import os, re, subprocess, sys

from paths import blender_source

here = os.path.dirname(os.path.abspath(__file__))
build = os.path.join(os.path.dirname(here), "build_blender")
vs = r"C:\Program Files\Microsoft Visual Studio\2022\Community"
ninja = vs + r"\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"

env = {}
for line in subprocess.run(f'"{vs}\\VC\\Auxiliary\\Build\\vcvars64.bat" >nul && set', shell=True, capture_output=True, text=True).stdout.splitlines():
    k, _, v = line.partition("=")
    env[k] = v


def run(command):
    r = subprocess.run(command, cwd=build, env=env, capture_output=True, text=True, errors="replace")
    lines = [l for l in r.stdout.splitlines() + r.stderr.splitlines() if "Note: including file" not in l]
    print("\n".join(l for l in lines if re.search(r"error|unresolved|fatal", l))[:9000] or f"exit {r.returncode}")
    return r.returncode


commands = subprocess.run([ninja, "-t", "commands", "blender"], cwd=build, env=env, capture_output=True, text=True).stdout.splitlines()
command = next(l for l in commands if "creator.cc.obj" in l and "/c " in l.replace("-c ", "/c "))
command = re.sub(r'"[^"]*creator\.cc"$', lambda _: f'"{here}\\brender_eval.cc"', command)
includes = " ".join(f'-I"{blender_source()}\\source\\blender\\{d}"' for d in ("nodes", "blenloader", "animrig", "blentranslation", "blenfont"))
includes += f' -I"{build}\\source\\blender\\makesrna"'
command = command.replace(" /nologo ", f" /nologo {includes} ", 1)
command = re.sub(r"/Fo\S+", "/Fobrender_eval.obj", command)
command = re.sub(r"/Fd\S+", "/Fdbrender_eval.pdb", command)
if run(command.replace("/showIncludes", "")) != 0:
    sys.exit(1)
if "compile" in sys.argv:
    sys.exit(0)

rules = open(os.path.join(build, "build.ninja"), encoding="utf-8").read()
block = re.search(r"^build bin\\blender\.exe[^\n]*?: \S+ (.*?)\n((?:  [^\n]*\n)+)", rules, re.M)
inputs = [x for x in block.group(1).split(" | ")[0].replace("$ ", "\0").split(" ") if "creator" not in x or x.endswith(".res")]
inputs = [x.replace("\0", " ") for x in inputs if x and not x.endswith(".res")]
values = dict(re.findall(r"^  (\w+) = (.*)$", block.group(2), re.M))
objects = ["brender_eval.obj"] + [x for x in inputs if x.endswith(".obj")]
with open(os.path.join(build, "brender_eval.rsp"), "w") as f:
    f.write("\n".join(f'"{x}"' for x in objects) + "\n" + values["LINK_PATH"] + "\n" + values["LINK_LIBRARIES"].replace("$:", ":").replace("$ ", " "))
link = os.path.join(os.path.dirname(re.match(r'"?([^"]*cl\.exe)', command).group(1)), "link.exe")
if run(f'"{link}" /nologo @brender_eval.rsp /out:bin\\brender-eval.exe {values["LINK_FLAGS"]}') != 0:
    sys.exit(1)
