// Generic .blend reader.
//
// Every struct layout comes from the SDNA block stored inside the file, so nothing here depends on
// a particular Blender version. Fields are looked up by name.
#pragma once
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace brw {

class BlendFile;

struct SdnaMember {
  std::string name;  // Plain identifier, without '*' and array dimensions.
  std::string type;
  int offset = 0;
  int size = 0;      // Total size in bytes, including array dimensions.
  int elemSize = 0;
  int count = 1;     // Product of array dimensions.
  bool pointer = false;
  int structIndex = -1;
};

struct SdnaStruct {
  std::string name;
  int size = 0;
  std::vector<SdnaMember> members;
  std::unordered_map<std::string, int> index;
};

struct Block {
  uint32_t code = 0;
  int sdna = 0;
  uint64_t old = 0;
  int64_t len = 0;
  int64_t nr = 0;
  const uint8_t *data = nullptr;
  int scope = -1;  // Index of the ID block that owns this data block.
};

// A view on one struct instance inside the file. Cheap to copy, false when null.
class Ref {
 public:
  Ref() = default;
  Ref(const BlendFile *f, const uint8_t *p, int s, int scope, uint64_t old)
      : file_(f), p_(p), s_(s), scope_(scope), old_(old) {}

  explicit operator bool() const { return p_ != nullptr; }
  const std::string &type() const;
  bool isType(std::string_view t) const { return p_ && type() == t; }
  uint64_t address() const { return old_; }
  bool has(const std::string &name) const { return member(name) != nullptr; }

  // Embedded struct (not a pointer).
  Ref sub(const std::string &name, int idx = 0) const;
  // Follow a pointer to a struct. `idx` indexes an array of structs behind the pointer.
  Ref ptr(const std::string &name, int64_t idx = 0) const;
  // Follow a pointer to an array of pointers and dereference element `idx`.
  Ref ptrArray(const std::string &name, int64_t idx) const;
  uint64_t rawPtr(const std::string &name, int idx = 0) const;
  // Raw bytes behind a pointer.
  const uint8_t *bytes(const std::string &name, int64_t *len = nullptr) const;
  // Reinterpret raw bytes behind a pointer as an array of the named struct.
  int64_t blockCount(const std::string &name) const;

  double num(const std::string &name, double def = 0.0, int idx = 0) const;
  float f(const std::string &name, float def = 0.0f, int idx = 0) const
  {
    return float(num(name, def, idx));
  }
  int i(const std::string &name, int def = 0, int idx = 0) const
  {
    return int(int64_t(num(name, def, idx)));
  }
  // String held in a char array, or behind a char pointer.
  std::string str(const std::string &name) const;
  // ID name without the two letter type prefix.
  std::string idName() const;
  std::string idCode() const;

  // Elements of a ListBase member.
  std::vector<Ref> list(const std::string &name) const;

  const BlendFile *file() const { return file_; }
  int scope() const { return scope_; }
  const uint8_t *raw() const { return p_; }
  const SdnaMember *member(const std::string &name) const;
  const SdnaStruct &sdna() const;

 private:
  const BlendFile *file_ = nullptr;
  const uint8_t *p_ = nullptr;
  int s_ = -1;
  int scope_ = -1;
  uint64_t old_ = 0;
};

class BlendFile {
 public:
  void open(const std::string &path);

  const std::string &path() const { return path_; }
  int version() const { return version_; }
  int subversion() const { return subversion_; }
  const std::vector<SdnaStruct> &structs() const { return structs_; }
  const std::vector<Block> &blocks() const { return blocks_; }

  std::vector<Ref> ids(std::string_view code) const;  // "OB", "ME", "SC", ...
  Ref idByName(std::string_view code, std::string_view name) const;
  Ref global() const;

  const Block *find(uint64_t old, int scope) const;
  Ref resolve(uint64_t old, int scope, int64_t idx = 0) const;
  int structIndex(const std::string &name) const;
  Ref cast(const uint8_t *p, const std::string &structName, int scope, uint64_t old = 0) const;

  // Resolve Blender's "//" relative paths.
  std::string absPath(const std::string &p) const;

 private:
  void parseSdna(const uint8_t *p, int64_t len);

  std::string path_;
  std::vector<uint8_t> data_;
  std::vector<Block> blocks_;
  std::vector<SdnaStruct> structs_;
  std::unordered_map<std::string, int> structByName_;
  std::unordered_map<uint64_t, int> idByOld_;
  std::vector<std::unordered_map<uint64_t, int>> scopes_;
  int version_ = 0, subversion_ = 0;
};

// IDProperty access. `group` may be null, in which case lookups return the default.
Ref idpropFind(const Ref &group, std::string_view name);
double idpropNum(const Ref &group, std::string_view name, double def);
// Custom properties of an ID, looked up in both the user and the system group.
Ref idpropGroup(const Ref &id, std::string_view name);

}  // namespace brw
