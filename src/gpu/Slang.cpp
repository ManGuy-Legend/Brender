#ifdef _WIN32
#include <slang/slang-com-ptr.h>
#include <slang/slang.h>
#else
#include <slang-com-ptr.h>
#include <slang.h>
#endif

#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>

#include "Vk.h"

namespace brw {

std::vector<ShaderBlob> compileSlang(const std::string &dir, const std::string &file, const std::string &generated,
                                     const std::vector<std::string> &entries, bool cpu)
{
  // A cold cache entry and its generated source may be shared by several GPUs.
  static std::mutex compiler;
  const std::lock_guard lock(compiler);
  using Slang::ComPtr;
  namespace fs = std::filesystem;

  // Compiled code is kept in the temporary folder, keyed by everything that goes into it.
  std::string key = (cpu ? "cpu" : "") + generated;
  for (const auto &f : fs::directory_iterator(dir)) {
    if (f.path().extension() == ".slang") {
      std::ifstream in(f.path(), std::ios::binary);
      key.append(std::istreambuf_iterator<char>(in), {});
    }
  }
  for (const std::string &e : entries) {
    key += e;
  }
  uint64_t h0 = 14695981039346656037ull, h1 = 0x9e3779b97f4a7c15ull;
  for (const char ch : key) {
    h0 = (h0 ^ uint8_t(ch)) * 1099511628211ull;
    h1 = (h1 + uint8_t(ch)) * 0xff51afd7ed558ccdull;
    h1 ^= h1 >> 29;
  }
  char name[64];
  snprintf(name, sizeof(name), "%016llx%016llx.spv", static_cast<unsigned long long>(h0), static_cast<unsigned long long>(h1));
  const fs::path cacheDir = fs::temp_directory_path() / "brender_cache";
  fs::create_directories(cacheDir);
  const std::string objectFile = (cacheDir / name).replace_extension("").string();
  if (std::ifstream in(cacheDir / name, std::ios::binary); in && cpu) {
    ShaderBlob b;
    b.cpp.assign(std::istreambuf_iterator<char>(in), {});
    b.cache = objectFile;
    return {b};
  }
  else if (in) {
    std::vector<ShaderBlob> out;
    for (const std::string &e : entries) {
      uint64_t n = 0;
      ShaderBlob b;
      b.entry = e;
      in.read(reinterpret_cast<char *>(&n), 8);
      if (!in || n > (1u << 26)) {
        break;
      }
      b.spirv.resize(size_t(n));
      in.read(reinterpret_cast<char *>(b.spirv.data()), std::streamsize(n * 4));
      if (in) {
        out.push_back(std::move(b));
      }
    }
    if (out.size() == entries.size()) {
      return out;
    }
  }

  // The generated header is found through the search path.
  const fs::path tmp = cacheDir / ("source_" + std::string(name, 12));
  fs::create_directories(tmp);
  std::ofstream(tmp / "scene_gen.slang", std::ios::binary) << generated;

  ComPtr<slang::IGlobalSession> global;
  if (SLANG_FAILED(slang::createGlobalSession(global.writeRef()))) {
    throw std::runtime_error("could not start the Slang compiler");
  }
  slang::TargetDesc target;
  if (cpu) {
    target.format = SLANG_CPP_SOURCE;
    target.flags = SLANG_TARGET_FLAG_GENERATE_WHOLE_PROGRAM;
  }
  else {
    target.format = SLANG_SPIRV;
    target.profile = global->findProfile("spirv_1_6");
    target.flags = SLANG_TARGET_FLAG_GENERATE_SPIRV_DIRECTLY;
    target.forceGLSLScalarBufferLayout = true;
  }
  slang::CompilerOptionEntry opts[2];
  opts[0].name = slang::CompilerOptionName::Optimization;
  opts[0].value.intValue0 = SLANG_OPTIMIZATION_LEVEL_HIGH;
  opts[1].name = slang::CompilerOptionName::VulkanUseEntryPointName;
  opts[1].value.intValue0 = 1;
  slang::SessionDesc sd;
  sd.targets = &target;
  sd.targetCount = 1;
  sd.compilerOptionEntries = opts;
  sd.compilerOptionEntryCount = 2;
  const std::string gen = tmp.string();
  const char *paths[] = {gen.c_str(), dir.c_str()};
  sd.searchPaths = paths;
  sd.searchPathCount = 2;
  ComPtr<slang::ISession> session;
  if (SLANG_FAILED(global->createSession(sd, session.writeRef()))) {
    throw std::runtime_error("could not create a Slang session");
  }
  ComPtr<slang::IBlob> diag;
  auto fail = [&](const char *what) {
    throw std::runtime_error(std::string(what) + ":\n" + (diag ? static_cast<const char *>(diag->getBufferPointer()) : "") + "\ngenerated code: " + (tmp / "scene_gen.slang").string());
  };
  slang::IModule *module = session->loadModule(file.c_str(), diag.writeRef());
  if (!module) {
    fail("shader compilation failed");
  }
  if (cpu) {
    std::vector<ComPtr<slang::IEntryPoint>> found(entries.size());
    std::vector<slang::IComponentType *> parts = {module};
    for (size_t i = 0; i < entries.size(); i++) {
      if (SLANG_FAILED(module->findEntryPointByName(entries[i].c_str(), found[i].writeRef()))) {
        fail(("missing entry point " + entries[i]).c_str());
      }
      parts.push_back(found[i]);
    }
    ComPtr<slang::IComponentType> prog, linked;
    ComPtr<slang::IBlob> code;
    if (SLANG_FAILED(session->createCompositeComponentType(parts.data(), SlangInt(parts.size()), prog.writeRef(), diag.writeRef())) ||
        SLANG_FAILED(prog->link(linked.writeRef(), diag.writeRef())) || SLANG_FAILED(linked->getTargetCode(0, code.writeRef(), diag.writeRef()))) {
      fail("C++ generation failed");
    }
    ShaderBlob b;
    b.cpp.assign(static_cast<const char *>(code->getBufferPointer()), code->getBufferSize());
    b.cache = objectFile;
    std::ofstream(cacheDir / name, std::ios::binary) << b.cpp;
    return {b};
  }
  std::vector<ShaderBlob> out;
  for (const std::string &e : entries) {
    ComPtr<slang::IEntryPoint> ep;
    diag = nullptr;
    if (SLANG_FAILED(module->findEntryPointByName(e.c_str(), ep.writeRef()))) {
      fail(("missing entry point " + e).c_str());
    }
    slang::IComponentType *parts[] = {module, ep};
    ComPtr<slang::IComponentType> prog, linked;
    if (SLANG_FAILED(session->createCompositeComponentType(parts, 2, prog.writeRef(), diag.writeRef())) ||
        SLANG_FAILED(prog->link(linked.writeRef(), diag.writeRef()))) {
      fail("linking failed");
    }
    ComPtr<slang::IBlob> code;
    if (SLANG_FAILED(linked->getEntryPointCode(0, 0, code.writeRef(), diag.writeRef()))) {
      fail("SPIR-V generation failed");
    }
    ShaderBlob b;
    b.entry = e;
    b.spirv.resize(code->getBufferSize() / 4);
    memcpy(b.spirv.data(), code->getBufferPointer(), b.spirv.size() * 4);
    out.push_back(std::move(b));
  }
  std::ofstream file2(cacheDir / name, std::ios::binary);
  for (const ShaderBlob &b : out) {
    const uint64_t n = b.spirv.size();
    file2.write(reinterpret_cast<const char *>(&n), 8);
    file2.write(reinterpret_cast<const char *>(b.spirv.data()), std::streamsize(n * 4));
  }
  return out;
}

}  // namespace brw
