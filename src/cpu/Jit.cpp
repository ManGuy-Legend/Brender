// Compiles C++ in memory with Clang and links it into this process with LLVM's ORC.
#include "CpuDevice.h"

#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>

#pragma warning(push, 0)
#include <clang/Basic/Diagnostic.h>
#include <clang/Basic/DiagnosticOptions.h>
#include <clang/CodeGen/CodeGenAction.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/CompilerInvocation.h>
#include <clang/Frontend/TextDiagnosticPrinter.h>
#include <clang/Lex/PreprocessorOptions.h>
#include <llvm/ExecutionEngine/Orc/AbsoluteSymbols.h>
#include <llvm/ExecutionEngine/Orc/ExecutionUtils.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/VirtualFileSystem.h>
#include <llvm/TargetParser/Host.h>
#pragma warning(pop)

extern "C" void __chkstk();

namespace brw {

// Comes before the output of Slang.
static const char *head = R"(
#define SLANG_LLVM 1
extern "C" void brenderTrace(const float *ray, unsigned mask, unsigned flags, const unsigned *last, float *hit, unsigned *id);
struct RaytracingAccelerationStructure { void *scene; };
template<class V3, class U4, class F4>
inline __attribute__((always_inline)) void cpuTrace(const V3 &o, const V3 &d, const V3 &range, unsigned mask, unsigned flags, const U4 &last, F4 *a, U4 *b)
{
  const float ray[9] = {o.x, o.y, o.z, d.x, d.y, d.z, range.x, range.y, range.z};
  const unsigned l[4] = {last.x, last.y, last.z, last.w};
  float h[3];
  unsigned i[4];
  brenderTrace(ray, mask, flags, l, h, i);
  a->x = h[0]; a->y = h[1]; a->z = h[2];
  b->x = i[0]; b->y = i[1]; b->z = i[2]; b->w = i[3];
}
template<class B> inline void cpuAdd(const B &b, unsigned at, float v)
{
  unsigned *p = b.data + (at >> 2), old = __atomic_load_n(p, __ATOMIC_RELAXED);
  for (;;) {
    float f;
    __builtin_memcpy(&f, &old, 4);
    f += v;
    unsigned next;
    __builtin_memcpy(&next, &f, 4);
    if (__atomic_compare_exchange_n(p, &old, next, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) break;
  }
}
template<class B> inline void cpuCount(const B &b, unsigned i, unsigned *prev) { *prev = __atomic_fetch_add(&b.data[i], 1u, __ATOMIC_RELAXED); }
template<class B> inline void cpuClaim(const B &b, unsigned i, unsigned key, unsigned *prev)
{
  unsigned old = 0;
  __atomic_compare_exchange_n(&b.data[i], &old, key, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
  *prev = old;
}
)";

// Comes after it: the functions that Slang only declares.
static const char *tail = R"(
extern "C" {
#define ONE(name, function) float F32_##name(float x) { return function(x); }
ONE(ceil, __builtin_ceilf) ONE(floor, __builtin_floorf) ONE(round, __builtin_roundf) ONE(sin, __builtin_sinf) ONE(cos, __builtin_cosf)
ONE(tan, __builtin_tanf) ONE(asin, __builtin_asinf) ONE(acos, __builtin_acosf) ONE(atan, __builtin_atanf) ONE(sinh, __builtin_sinhf)
ONE(cosh, __builtin_coshf) ONE(tanh, __builtin_tanhf) ONE(log2, __builtin_log2f) ONE(log, __builtin_logf) ONE(log10, __builtin_log10f)
ONE(exp2, __builtin_exp2f) ONE(exp, __builtin_expf) ONE(abs, __builtin_fabsf) ONE(trunc, __builtin_truncf) ONE(sqrt, __builtin_sqrtf)
ONE(asinh, __builtin_asinhf) ONE(acosh, __builtin_acoshf) ONE(atanh, __builtin_atanhf)
bool F32_isnan(float x) { return __builtin_isnan(x); }
bool F32_isfinite(float x) { return __builtin_isfinite(x); }
bool F32_isinf(float x) { return __builtin_isinf(x); }
float F32_pow(float a, float b) { return __builtin_powf(a, b); }
float F32_fmod(float a, float b) { return __builtin_fmodf(a, b); }
float F32_remainder(float a, float b) { return __builtin_remainderf(a, b); }
float F32_atan2(float a, float b) { return __builtin_atan2f(a, b); }
float F32_frexp(float x, int *e) { return __builtin_frexpf(x, e); }
float F32_modf(float x, float *i) { return __builtin_modff(x, i); }
}
)";

static std::string text(llvm::Error e)
{
  return llvm::toString(std::move(e));
}

namespace {
class Code : public CpuCode {
 public:
  std::unique_ptr<llvm::orc::LLJIT> jit;
  void *find(const std::string &name) override
  {
    auto s = jit->lookup(name);
    if (!s) {
      throw std::runtime_error("compiled code misses " + name + ": " + text(s.takeError()));
    }
    return s->toPtr<void *>();
  }
};
}  // namespace

static std::unique_ptr<llvm::MemoryBuffer> compileObject(const std::string &source)
{
  std::vector<std::string> args = {"-triple", "x86_64-pc-windows-msvc-elf", "-emit-obj", "-O2", "-x", "c++", "-std=c++17", "-nostdsysteminc", "-nobuiltininc", "-I", "/none", "-fms-extensions",
                                   "-fno-rtti", "-ffp-contract=fast", "-fno-signed-zeros", "-freciprocal-math", "-mrelocation-model", "static", "-mcmodel=large",
                                   "-vectorize-slp", "-vectorize-loops", "-w"};
  args.push_back("-target-cpu");
  args.push_back(llvm::sys::getHostCPUName().str());
  for (const auto &f : llvm::sys::getHostCPUFeatures()) {
    args.push_back("-target-feature");
    args.push_back((f.second ? "+" : "-") + f.first().str());
  }
  args.push_back("/none/brender.cpp");
  std::vector<const char *> argv;
  for (const std::string &a : args) argv.push_back(a.c_str());

  std::string messages;
  llvm::raw_string_ostream stream(messages);
  auto invocation = std::make_shared<clang::CompilerInvocation>();
  clang::DiagnosticOptions options;
  auto *printer = new clang::TextDiagnosticPrinter(stream, options);
  llvm::IntrusiveRefCntPtr<clang::DiagnosticsEngine> diag(new clang::DiagnosticsEngine(llvm::IntrusiveRefCntPtr<clang::DiagnosticIDs>(new clang::DiagnosticIDs()), options, printer));
  if (!clang::CompilerInvocation::CreateFromArgs(*invocation, argv, *diag)) {
    throw std::runtime_error("Clang does not understand its arguments: " + stream.str());
  }
  clang::CompilerInstance compiler(invocation);
  // Nothing is read from the disk.
  auto files = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
  files->addFile("/none/brender.cpp", 0, llvm::MemoryBuffer::getMemBufferCopy(head + source + tail));
  files->addFile("/none/intrin.h", 0, llvm::MemoryBuffer::getMemBufferCopy(""));
  compiler.setVirtualFileSystem(files);
  compiler.setDiagnostics(diag);
  compiler.createFileManager();
  llvm::SmallVector<char, 0> object;
  compiler.setOutputStream(std::make_unique<llvm::raw_svector_ostream>(object));
  llvm::LLVMContext context;
  clang::EmitObjAction action(&context);
  if (!compiler.ExecuteAction(action) || object.empty()) {
    throw std::runtime_error("Clang failed: " + stream.str().substr(0, 4000));
  }
  return llvm::MemoryBuffer::getMemBufferCopy(llvm::StringRef(object.data(), object.size()), "brender.o");
}

CpuCode *compileCpu(const std::string &source, const std::map<std::string, void *> &functions, const std::string &cache)
{
  static std::once_flag once;
  std::call_once(once, [] {
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();
    llvm::InitializeNativeTargetAsmParser();
  });

  std::unique_ptr<llvm::MemoryBuffer> object;
  const std::string file = cache + "_" + llvm::sys::getHostCPUName().str() + ".o";
  if (auto b = llvm::MemoryBuffer::getFile(file); b && (*b)->getBufferSize() > 0) {
    object = std::move(*b);
  }
  else {
    object = compileObject(source);
    std::ofstream(file, std::ios::binary).write(object->getBufferStart(), std::streamsize(object->getBufferSize()));
  }

  auto code = std::make_unique<Code>();
  auto target = llvm::orc::JITTargetMachineBuilder(llvm::Triple("x86_64-pc-windows-msvc-elf"));
  target.setCodeModel(llvm::CodeModel::Large);
  auto jit = llvm::orc::LLJITBuilder().setJITTargetMachineBuilder(target).create();
  if (!jit) {
    throw std::runtime_error("could not start the compiler for the processor: " + text(jit.takeError()));
  }
  code->jit = std::move(*jit);
  auto &main = code->jit->getMainJITDylib();
  llvm::orc::SymbolMap symbols;
  for (const auto &[name, address] : functions) {
    symbols[code->jit->mangleAndIntern(name)] = {llvm::orc::ExecutorAddr::fromPtr(address), llvm::JITSymbolFlags::Exported};
  }
  symbols[code->jit->mangleAndIntern("__chkstk")] = {llvm::orc::ExecutorAddr::fromPtr(&__chkstk), llvm::JITSymbolFlags::Exported};
  static int used = 0;
  symbols[code->jit->mangleAndIntern("_fltused")] = {llvm::orc::ExecutorAddr::fromPtr(&used), llvm::JITSymbolFlags::Exported};
  if (auto e = main.define(llvm::orc::absoluteSymbols(symbols))) {
    throw std::runtime_error(text(std::move(e)));
  }
  if (auto e = code->jit->addObjectFile(std::move(object))) {
    throw std::runtime_error(text(std::move(e)));
  }
  return code.release();
}

}  // namespace brw
