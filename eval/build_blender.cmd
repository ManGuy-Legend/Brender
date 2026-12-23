@echo off
rem Compiles the parts of Blender that evaluate scenes, without its renderers and interface, into build_blender.
rem Only reads the source tree, see paths.example.cmd. Usage: build_blender.cmd [configure]
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
pushd "%~dp0.."
if exist "%CD%\paths.cmd" call "%CD%\paths.cmd"
if not defined BLENDER_SRC set BLENDER_SRC=%CD%\..\blender
set SRC=%BLENDER_SRC:\=/%
set BLD=%CD:\=/%/build_blender
popd

if "%1"=="configure" goto configure
if exist "%BLD%\build.ninja" goto build

:configure
cmake -S "%SRC%" -B "%BLD%" -G Ninja -C "%SRC%/build_files/cmake/config/blender_lite.cmake" ^
  -DCMAKE_BUILD_TYPE=Release -DWITH_STRICT_BUILD_OPTIONS=OFF -DWITH_UNITY_BUILD=ON ^
  -DWITH_HEADLESS=ON -DWITH_CYCLES=OFF -DWITH_FREESTYLE=OFF -DWITH_WINDOWS_RELEASE_PDB=OFF ^
  -DWITH_PYTHON=ON -DWITH_PYTHON_INSTALL=OFF ^
  -DWITH_TBB=ON -DWITH_TBB_MALLOC_PROXY=OFF -DWITH_OPENVDB=ON -DWITH_OPENVDB_BLOSC=ON -DWITH_NANOVDB=OFF ^
  -DWITH_OPENSUBDIV=ON -DWITH_BULLET=ON -DWITH_JOLT=ON -DWITH_GMP=ON -DWITH_MANIFOLD=ON -DWITH_FFTW3=ON ^
  -DWITH_MOD_FLUID=ON -DWITH_MOD_OCEANSIM=ON -DWITH_MOD_REMESH=ON -DWITH_QUADRIFLOW=ON -DWITH_UV_SLIM=ON ^
  -DWITH_IK_SOLVER=ON -DWITH_IK_ITASC=ON -DWITH_LIBMV=ON -DWITH_ALEMBIC=ON -DWITH_USD=OFF -DWITH_HYDRA=OFF ^
  -DWITH_MATERIALX=OFF -DWITH_IO_WAVEFRONT_OBJ=ON -DWITH_IO_STL=ON -DWITH_IO_PLY=ON -DWITH_IO_CSV=ON ^
  -DWITH_CODEC_FFMPEG=ON -DWITH_IMAGE_OPENJPEG=ON -DWITH_IMAGE_WEBP=ON -DWITH_IMAGE_CINEON=ON ^
  -DWITH_OPENIMAGEDENOISE=ON -DWITH_HARFBUZZ=ON -DWITH_FRIBIDI=ON -DWITH_COMPILER_PRECOMPILED_HEADERS=ON || exit /b 1

:build
cmake --build "%BLD%" --target blender || exit /b 1
echo BUILD_OK
