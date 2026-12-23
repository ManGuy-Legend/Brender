cmake_minimum_required(VERSION 3.24)
project(Brender C CXX)
if(WIN32)
  enable_language(RC)
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# BUI, Blender's interface toolkit (GPL-3.0). Before the options below, which are not meant for it.
foreach(o BUI_BUILD_TESTS BUI_BUILD_PYTHON_BINDINGS BUI_BUILD_IMGUI BUI_A11Y BUI_VIDEO BUI_IMAGE_TIFF BUI_IMAGE_WEBP BUI_IMAGE_HEIC)
  set(${o} OFF CACHE BOOL "" FORCE)
endforeach()
add_subdirectory(extern/bui EXCLUDE_FROM_ALL)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  include(linux/build.cmake)
  return()
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
add_compile_options(/utf-8 /EHsc /W3 /MP /permissive- /Zc:__cplusplus)
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES _SILENCE_ALL_CXX20_DEPRECATION_WARNINGS)

# Blender's source tree, used for its prebuilt libraries and as reference for data tables.
# build.cmd takes both paths from paths.cmd when there is one.
set(BLENDER_SRC_DEFAULT "${CMAKE_SOURCE_DIR}/../blender")
if(DEFINED ENV{BLENDER_SRC})
  file(TO_CMAKE_PATH "$ENV{BLENDER_SRC}" BLENDER_SRC_DEFAULT)
endif()
set(BLENDER_SRC "${BLENDER_SRC_DEFAULT}" CACHE PATH "Blender source tree")
set(BL "${BLENDER_SRC}/lib/windows_x64")
if(NOT EXISTS "${BL}")
  message(FATAL_ERROR "The libraries of Blender were not found in ${BL}. See paths.example.cmd.")
endif()

add_library(blend STATIC src/blend/BlendFile.cpp)
target_include_directories(blend PUBLIC src PRIVATE ${BL}/zstd/include ${BL}/zlib/include)
target_link_libraries(blend PRIVATE ${BL}/zstd/lib/zstd_static.lib ${BL}/zlib/lib/libz_st.lib)

add_executable(blend_dump src/blend/blend_dump.cpp)
target_link_libraries(blend_dump PRIVATE blend)

# Scene evaluation.
file(GLOB SCENE_SRC CONFIGURE_DEPENDS src/scene/*.cpp)
list(FILTER SCENE_SRC EXCLUDE REGEX "scene_dump")
add_library(scene STATIC ${SCENE_SRC})
target_include_directories(scene PUBLIC $ENV{VULKAN_SDK}/Include extern PRIVATE ${BL}/zlib/include ${BL}/openvdb/include ${BL}/tbb/include ${BL}/imath/include ${BL}/imath/include/Imath)
target_compile_definitions(scene PRIVATE OPENVDB_DLL OPENVDB_OPENEXR_DLL _USE_MATH_DEFINES)
target_link_libraries(scene PUBLIC blend PRIVATE ${BL}/zlib/lib/libz_st.lib ${BL}/openvdb/lib/openvdb.lib ${BL}/tbb/lib/tbb12.lib ${BL}/imath/lib/Imath.lib)
target_compile_options(scene PRIVATE /bigobj)

add_executable(scene_dump src/scene/scene_dump.cpp)
target_link_libraries(scene_dump PRIVATE scene)

# Runtime libraries next to the executables.
file(GLOB RUNTIME_DLLS ${BL}/openvdb/bin/openvdb.dll ${BL}/tbb/bin/tbb12.dll ${BL}/aom/bin/aom.dll ${BL}/openjph/bin/openjph.0.25.dll ${BL}/imath/bin/imath.dll
  ${BL}/openexr/bin/Iex.dll ${BL}/openexr/bin/IlmThread.dll ${BL}/openexr/bin/OpenEXR.dll ${BL}/openexr/bin/OpenEXRCore.dll
  ${BL}/openexr/bin/OpenEXRUtil.dll ${BL}/OpenImageIO/bin/OpenImageIO.dll ${BL}/OpenImageIO/bin/OpenImageIO_Util.dll
  ${BL}/opencolorio/bin/OpenColorIO_2_5.dll $ENV{VULKAN_SDK}/Bin/slang.dll $ENV{VULKAN_SDK}/Bin/slang-compiler.dll
  ${BL}/openimagedenoise/bin/OpenImageDenoise.dll ${BL}/openimagedenoise/bin/OpenImageDenoise_core.dll
  ${BL}/openimagedenoise/bin/OpenImageDenoise_device_cpu.dll ${BL}/openimagedenoise/bin/OpenImageDenoise_device_cuda.dll
  ${BL}/openimagedenoise/bin/OpenImageDenoise_device_hip.dll ${BL}/openimagedenoise/bin/OpenImageDenoise_device_sycl.dll
  $ENV{VULKAN_SDK}/Bin/slang-glslang.dll $ENV{VULKAN_SDK}/Bin/slang-glsl-module.dll $ENV{VULKAN_SDK}/Bin/slang-rt.dll)
add_custom_target(runtime ALL COMMAND ${CMAKE_COMMAND} -E copy_if_different ${RUNTIME_DLLS} ${CMAKE_BINARY_DIR})

add_executable(node_dump src/nodes/node_dump.cpp)
target_link_libraries(node_dump PRIVATE blend)

add_library(nodes STATIC src/nodes/NodeCompiler.cpp src/nodes/CurveTable.cpp src/nodes/Ies.cpp src/nodes/Sky.cpp
  ${BLENDER_SRC}/intern/sky/source/sky_single_scattering.cpp ${BLENDER_SRC}/intern/sky/source/sky_multiple_scattering.cpp ${BLENDER_SRC}/intern/sky/source/sky_hosek.cpp)
target_include_directories(nodes PUBLIC src PRIVATE ${BLENDER_SRC}/intern/sky/include ${BL}/tbb/include)
target_link_libraries(nodes PRIVATE ${BL}/tbb/lib/tbb12.lib)
target_link_libraries(nodes PUBLIC scene)

# Vulkan layer.
add_library(gpu STATIC src/gpu/Vk.cpp src/gpu/Slang.cpp)
target_include_directories(gpu PUBLIC src $ENV{VULKAN_SDK}/Include)
target_compile_definitions(gpu PUBLIC VK_NO_PROTOTYPES VK_USE_PLATFORM_WIN32_KHR)
target_link_libraries(gpu PRIVATE $ENV{VULKAN_SDK}/Lib/slang.lib)

add_library(render STATIC src/render/Renderer.cpp src/render/Geometry.cpp src/render/Frame.cpp src/render/Denoise.cpp src/render/OptixDenoise.cpp src/render/History.cpp src/render/Images.cpp src/render/LightTree.cpp)
target_include_directories(render PUBLIC src extern PRIVATE ${BL}/openimagedenoise/include ${BL}/OpenImageIO/include ${BL}/opencolorio/include ${BL}/fmt/include ${BL}/imath/include ${BL}/imath/include/Imath)
# Headers of the OptiX SDK 8.1. The denoiser itself is in the driver.
set(OPTIX_INCLUDE_DEFAULT "${CMAKE_SOURCE_DIR}/../deps/optix-8.1/include")
if(DEFINED ENV{OPTIX_INCLUDE})
  file(TO_CMAKE_PATH "$ENV{OPTIX_INCLUDE}" OPTIX_INCLUDE_DEFAULT)
endif()
set(OPTIX_INCLUDE "${OPTIX_INCLUDE_DEFAULT}" CACHE PATH "OptiX SDK headers")
if(NOT EXISTS "${OPTIX_INCLUDE}/optix.h")
  message(FATAL_ERROR "The headers of the OptiX SDK were not found in ${OPTIX_INCLUDE}. See paths.example.cmd.")
endif()
target_include_directories(render PRIVATE ${OPTIX_INCLUDE})
target_link_libraries(render PRIVATE cfgmgr32 advapi32)
target_compile_definitions(render PUBLIC SHADER_DIR="${CMAKE_SOURCE_DIR}/shaders")
target_link_libraries(render PUBLIC nodes gpu PRIVATE ${BL}/OpenImageIO/lib/OpenImageIO.lib ${BL}/OpenImageIO/lib/OpenImageIO_Util.lib ${BL}/opencolorio/lib/OpenColorIO.lib
  ${BL}/openimagedenoise/lib/openimagedenoise.lib)
add_custom_command(TARGET runtime POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${BLENDER_SRC}/release/datafiles/colormanagement ${CMAKE_BINARY_DIR}/colormanagement)

# The manifest makes file names UTF-8 in every Windows call.
add_executable(brender-cli src/main.cpp src/brender.rc src/utf8.manifest)
set_source_files_properties(src/brender.rc PROPERTIES OBJECT_DEPENDS ${CMAKE_SOURCE_DIR}/assets/brender.ico)
target_link_libraries(brender-cli PRIVATE render)

# Desktop application.
file(GLOB UI_SRC CONFIGURE_DEPENDS src/ui/*.cpp)
add_executable(Brender WIN32 ${UI_SRC} src/brender.rc src/utf8.manifest)
target_link_libraries(Brender PRIVATE render bui::kit comctl32 shell32 dwmapi winhttp bcrypt)

# Rendering on the processor. A library of its own because Clang makes it large; it is loaded when needed.
set(LLVM_ROOT_DIR ${BL}/llvm)
file(GLOB LLVM_LIBS ${LLVM_ROOT_DIR}/lib/LLVM*.lib)
file(GLOB CLANG_LIBS ${LLVM_ROOT_DIR}/lib/clang*.lib)
list(FILTER LLVM_LIBS EXCLUDE REGEX "LLVMNVPTX|LLVMExegesis|LLVMFuzz|LLVMDebuginfod|LLVMInterfaceStub|LLVM-C|LLVMTableGen")
list(FILTER CLANG_LIBS EXCLUDE REGEX "clangStaticAnalyzer|clangTooling|clangInterpreter|clangHandle|clangFrontendTool|clangCrossTU|clangFormat|clangTransformer")
add_library(brender_cpu MODULE src/cpu/CpuDevice.cpp src/cpu/Jit.cpp)
target_include_directories(brender_cpu PRIVATE ${LLVM_ROOT_DIR}/include ${BL}/embree/include $ENV{VULKAN_SDK}/include/slang)
target_compile_options(brender_cpu PRIVATE /bigobj /GR- /wd4996 /wd4267 /wd4244 /wd4146)
target_link_libraries(brender_cpu PRIVATE ${CLANG_LIBS} ${LLVM_LIBS} ${BL}/embree/lib/embree4.lib version ntdll ws2_32 psapi shell32 ole32 uuid advapi32 ${BL}/zlib/lib/libz_st.lib ${BL}/zstd/lib/zstd_static.lib)
target_link_options(brender_cpu PRIVATE /OPT:REF /OPT:ICF)
add_custom_command(TARGET runtime POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different ${BL}/embree/bin/embree4.dll ${BL}/dpcpp/bin/sycl9.dll ${BL}/dpcpp/bin/ur_win_proxy_loader.dll ${BL}/dpcpp/bin/ur_loader.dll ${CMAKE_BINARY_DIR})
