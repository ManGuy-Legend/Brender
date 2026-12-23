#!/usr/bin/env bash
set -euo pipefail
sudo apt-get update -qq
sudo apt-get install -y --no-install-recommends libboost-dev ninja-build libopenimageio-dev libopencolorio-dev libopenvdb-dev libglm-dev libtbb-dev libzstd-dev zlib1g-dev libfmt-dev libimath-dev libx11-dev libvulkan1 libxext-dev
mkdir -p build/deps/{Volk,vma,slang,oidn}
cd build/deps
curl -fsSL --retry 3 https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.363.tar.gz | tar xz --strip-components=1
for f in volk.h volk.c; do
  curl -fsSL --retry 3 "https://raw.githubusercontent.com/zeux/volk/vulkan-sdk-1.4.321.0/$f" -o "Volk/$f"
done
curl -fsSL --retry 3 https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/v3.3.0/include/vk_mem_alloc.h -o vma/vk_mem_alloc.h
curl -fsSL --retry 3 https://github.com/shader-slang/slang/releases/download/v2026.24.2/slang-2026.24.2-linux-x86_64.tar.gz | tar xz -C slang
curl -fsSL --retry 3 https://github.com/RenderKit/oidn/releases/download/v2.5.1/oidn-2.5.1.x86_64.linux.tar.gz | tar xz -C oidn --strip-components=1
