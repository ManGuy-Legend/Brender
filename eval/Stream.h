// Messages between Brender and brender-eval, the program that evaluates scenes with Blender's own code.
// Every message is a byte count followed by that many bytes, the first one tells its kind.
#pragma once
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#endif

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace stream {

enum Kind : uint8_t {
  // To brender-eval.
  OPEN = 1,    // blend file, file to write the upgraded and local copy to
  RENDER,      // RenderRequest: frame and settings
  PASSES,      // Answer to LAYER: the rendered passes
  CANCEL,      // Answer to LAYER: stop
  // From brender-eval.
  OPENED = 20, // warnings
  LAYER,       // An evaluated scene that needs to be path traced
  IMAGE,       // The finished frame
  FAILED,      // Error text
};

enum GeometryType : uint8_t { MESH = 0, CURVES, POINTS, VOLUME };
enum Domain : uint8_t { POINT = 0, EDGE, FACE, CORNER, CURVE };
enum NormalDomain : uint8_t { N_POINT = 0, N_FACE, N_CORNER };
enum ObjectFlag : uint32_t { HOLDOUT = 1, INDIRECT_ONLY = 2, SHADOW_CATCHER = 4, INSTANCE = 8, PARTICLE = 16, MOTION = 32, HAIR = 64 };
// Render passes that are properties of Cycles.
enum ExtraPass : uint32_t { VOLUME_DIRECT = 1, VOLUME_INDIRECT = 2, CATCHER_PASS = 4, SAMPLE_COUNT = 8, NOISY = 16 };

class Writer {
 public:
  explicit Writer(Kind k) { put(k); }
  template<typename T> void put(const T &v)
  {
    static_assert(std::is_trivially_copyable_v<T>);
    raw(&v, sizeof(T));
  }
  void str(const std::string &s)
  {
    put(uint32_t(s.size()));
    raw(s.data(), s.size());
  }
  // Element count and data.
  void array(const void *p, size_t count, size_t size)
  {
    put(uint64_t(count));
    raw(p, count * size);
  }
  void raw(const void *p, size_t n)
  {
    const size_t at = data.size();
    data.resize(at + n);
    if (n) {
      memcpy(data.data() + at, p, n);
    }
  }
  // For values that are known later.
  template<typename T> size_t reserve()
  {
    const size_t at = data.size();
    data.resize(at + sizeof(T));
    return at;
  }
  template<typename T> void fill(size_t at, const T &v) { memcpy(data.data() + at, &v, sizeof(T)); }

  std::vector<uint8_t> data;
};

class Reader {
 public:
  explicit Reader(std::vector<uint8_t> d) : data(std::move(d)), kind(data.empty() ? Kind(0) : Kind(data[0])) {}
  template<typename T> T get()
  {
    static_assert(std::is_trivially_copyable_v<T>);
    T v;
    memcpy(&v, take(sizeof(T)), sizeof(T));
    return v;
  }
  std::string str()
  {
    const uint32_t n = get<uint32_t>();
    return std::string(reinterpret_cast<const char *>(take(n)), n);
  }
  template<typename T> std::vector<T> array()
  {
    const uint64_t n = get<uint64_t>();
    if (n > data.size()) {
      throw std::runtime_error("damaged message");
    }
    std::vector<T> v(static_cast<size_t>(n));
    if (n) {
      memcpy(v.data(), take(size_t(n) * sizeof(T)), size_t(n) * sizeof(T));
    }
    return v;
  }

  std::vector<uint8_t> data;
  Kind kind;

 private:
  const uint8_t *take(size_t n)
  {
    if (n > data.size() - at_) {
      throw std::runtime_error("damaged message");
    }
    const uint8_t *p = data.data() + at_;
    at_ += n;
    return p;
  }
  size_t at_ = 1;
};

#ifdef _WIN32
inline void transfer(HANDLE pipe, void *p, size_t n, bool write)
{
  uint8_t *b = static_cast<uint8_t *>(p);
  while (n) {
    const DWORD part = DWORD(n < (1u << 26) ? n : (1u << 26));
    DWORD done = 0;
    if (!(write ? WriteFile(pipe, b, part, &done, nullptr) : ReadFile(pipe, b, part, &done, nullptr)) || !done) {
      throw std::runtime_error("the connection to the scene evaluation ended");
    }
    b += done;
    n -= done;
  }
}

inline void send(HANDLE pipe, Writer &w)
{
  uint64_t n = w.data.size();
  transfer(pipe, &n, sizeof(n), true);
  transfer(pipe, w.data.data(), w.data.size(), true);
}

inline Reader receive(HANDLE pipe)
{
  uint64_t n = 0;
  transfer(pipe, &n, sizeof(n), false);
  std::vector<uint8_t> d(static_cast<size_t>(n));
  transfer(pipe, d.data(), d.size(), false);
  return Reader(std::move(d));
}
#endif

}  // namespace stream
