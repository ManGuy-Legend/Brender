#include "BlendFile.h"

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <zlib.h>
#include <zstd.h>

namespace brw {

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

static constexpr uint32_t code4(char a, char b, char c, char d)
{
  return uint32_t(uint8_t(a)) | uint32_t(uint8_t(b)) << 8 | uint32_t(uint8_t(c)) << 16 |
         uint32_t(uint8_t(d)) << 24;
}

static std::vector<uint8_t> decompress(std::vector<uint8_t> in)
{
  if (in.size() > 4 && rd32(in.data()) == 0xFD2FB528u) {
    // Blender writes many independent frames followed by a skippable seek table.
    std::vector<uint8_t> out;
    ZSTD_DStream *ds = ZSTD_createDStream();
    ZSTD_initDStream(ds);
    std::vector<uint8_t> buf(1 << 20);
    ZSTD_inBuffer ib{in.data(), in.size(), 0};
    while (ib.pos < ib.size) {
      ZSTD_outBuffer ob{buf.data(), buf.size(), 0};
      const size_t r = ZSTD_decompressStream(ds, &ob, &ib);
      if (ZSTD_isError(r)) {
        ZSTD_freeDStream(ds);
        throw std::runtime_error(std::string("zstd: ") + ZSTD_getErrorName(r));
      }
      out.insert(out.end(), buf.data(), buf.data() + ob.pos);
    }
    ZSTD_freeDStream(ds);
    return out;
  }
  if (in.size() > 2 && in[0] == 0x1f && in[1] == 0x8b) {
    std::vector<uint8_t> out;
    z_stream zs{};
    if (inflateInit2(&zs, 31) != Z_OK) {
      throw std::runtime_error("zlib init failed");
    }
    zs.next_in = in.data();
    zs.avail_in = uInt(in.size());
    std::vector<uint8_t> buf(1 << 20);
    int r = Z_OK;
    while (r != Z_STREAM_END) {
      zs.next_out = buf.data();
      zs.avail_out = uInt(buf.size());
      r = inflate(&zs, Z_NO_FLUSH);
      if (r != Z_OK && r != Z_STREAM_END) {
        inflateEnd(&zs);
        throw std::runtime_error("gzip stream is damaged");
      }
      out.insert(out.end(), buf.data(), buf.data() + (buf.size() - zs.avail_out));
    }
    inflateEnd(&zs);
    return out;
  }
  return in;
}

void BlendFile::open(const std::string &path)
{
  path_ = path;
  {
    std::ifstream fs(std::filesystem::u8path(path), std::ios::binary | std::ios::ate);
    if (!fs) {
      throw std::runtime_error("cannot open " + path);
    }
    std::vector<uint8_t> raw(size_t(fs.tellg()));
    fs.seekg(0);
    fs.read(reinterpret_cast<char *>(raw.data()), std::streamsize(raw.size()));
    data_ = decompress(std::move(raw));
  }
  if (data_.size() < 12 || memcmp(data_.data(), "BLENDER", 7) != 0) {
    throw std::runtime_error("not a .blend file: " + path);
  }

  const char *h = reinterpret_cast<const char *>(data_.data());
  size_t pos = 12;
  bool ptr8 = true, large = false;
  if (h[7] == '_' || h[7] == '-') {
    // Legacy header: BLENDER, pointer size, endian, three digit version.
    ptr8 = h[7] == '-';
    if (h[8] != 'v') {
      throw std::runtime_error("big endian .blend files are not supported");
    }
    version_ = std::stoi(std::string(h + 9, 3));
  }
  else {
    // Blender 5 header: BLENDER, header size, '-', format version, 'v', four digit version.
    pos = size_t(std::stoi(std::string(h + 7, 2)));
    const int format = std::stoi(std::string(h + 10, 2));
    if (format != 1) {
      throw std::runtime_error("unknown .blend container version " + std::to_string(format));
    }
    version_ = std::stoi(std::string(h + 13, 4));
    large = true;
  }

  int scope = -1;
  const size_t headSize = large ? 32 : (ptr8 ? 24 : 20);
  while (pos + headSize <= data_.size()) {
    const uint8_t *p = data_.data() + pos;
    Block b;
    b.code = rd32(p);
    if (large) {
      b.sdna = int(rd32(p + 4));
      b.old = rd64(p + 8);
      b.len = int64_t(rd64(p + 16));
      b.nr = int64_t(rd64(p + 24));
    }
    else {
      b.len = int32_t(rd32(p + 4));
      b.old = ptr8 ? rd64(p + 8) : rd32(p + 8);
      b.sdna = int(rd32(p + (ptr8 ? 16 : 12)));
      b.nr = int32_t(rd32(p + (ptr8 ? 20 : 16)));
    }
    pos += headSize;
    if (b.code == code4('E', 'N', 'D', 'B')) {
      break;
    }
    if (b.len < 0 || pos + size_t(b.len) > data_.size()) {
      throw std::runtime_error("truncated .blend file");
    }
    b.data = data_.data() + pos;
    pos += size_t(b.len);

    if (b.code == code4('D', 'N', 'A', '1')) {
      parseSdna(b.data, b.len);
      continue;
    }
    const int index = int(blocks_.size());
    if (b.code == code4('D', 'A', 'T', 'A')) {
      b.scope = scope;
      if (scope >= 0) {
        scopes_[size_t(scope)][b.old] = index;
      }
    }
    else {
      // Any other code starts a new owner: an ID, or a one-off block such as GLOB.
      scope = int(scopes_.size());
      scopes_.emplace_back();
      b.scope = scope;
      scopes_.back()[b.old] = index;
      if ((b.code >> 16) == 0) {
        idByOld_[b.old] = index;
      }
    }
    blocks_.push_back(b);
  }
  if (structs_.empty()) {
    throw std::runtime_error("no SDNA in .blend file");
  }
  if (const Ref g = global()) {
    subversion_ = g.i("subversion");
  }
}

void BlendFile::parseSdna(const uint8_t *base, int64_t len)
{
  const uint8_t *p = base, *end = base + len;
  auto align4 = [&] { p = base + ((p - base + 3) & ~ptrdiff_t(3)); };
  auto expect = [&](const char *tag) {
    if (p + 4 > end || memcmp(p, tag, 4) != 0) {
      throw std::runtime_error(std::string("SDNA: missing ") + tag);
    }
    p += 4;
  };
  auto strings = [&] {
    const uint32_t n = rd32(p);
    p += 4;
    std::vector<std::string> v(n);
    for (auto &s : v) {
      s = reinterpret_cast<const char *>(p);
      p += s.size() + 1;
    }
    align4();
    return v;
  };
  auto rd16 = [&] { uint16_t v; memcpy(&v, p, 2); p += 2; return v; };

  expect("SDNA");
  expect("NAME");
  const std::vector<std::string> names = strings();
  expect("TYPE");
  const std::vector<std::string> types = strings();
  expect("TLEN");
  std::vector<int> tlen(types.size());
  for (int &t : tlen) {
    t = rd16();
  }
  align4();
  expect("STRC");
  const uint32_t n = rd32(p);
  p += 4;
  structs_.resize(n);
  for (uint32_t s = 0; s < n; s++) {
    SdnaStruct &st = structs_[s];
    const int type = rd16();
    st.name = types[size_t(type)];
    st.size = tlen[size_t(type)];
    st.members.resize(rd16());
    structByName_[st.name] = int(s);
    int offset = 0;
    for (SdnaMember &m : st.members) {
      const int mt = rd16();
      std::string nm = names[rd16()];
      m.type = types[size_t(mt)];
      m.pointer = nm[0] == '*' || nm[0] == '(';
      m.elemSize = m.pointer ? 8 : tlen[size_t(mt)];
      for (size_t q = nm.find('['); q != std::string::npos; q = nm.find('[', q + 1)) {
        m.count *= std::stoi(nm.substr(q + 1));
      }
      const size_t a = nm.find_first_not_of("*(");
      m.name = nm.substr(a, nm.find_first_of("[)", a) - a);
      m.size = m.elemSize * m.count;
      m.offset = offset;
      offset += m.size;
    }
  }
  for (SdnaStruct &st : structs_) {
    for (size_t i = 0; i < st.members.size(); i++) {
      SdnaMember &m = st.members[i];
      const auto it = structByName_.find(m.type);
      m.structIndex = it == structByName_.end() ? -1 : it->second;
      st.index[m.name] = int(i);
    }
  }
}

int BlendFile::structIndex(const std::string &name) const
{
  const auto it = structByName_.find(name);
  return it == structByName_.end() ? -1 : it->second;
}

Ref BlendFile::cast(const uint8_t *p, const std::string &s, int scope, uint64_t old) const
{
  const int i = structIndex(s);
  return (p && i >= 0) ? Ref(this, p, i, scope, old) : Ref();
}

const Block *BlendFile::find(uint64_t old, int scope) const
{
  if (!old) {
    return nullptr;
  }
  if (scope >= 0) {
    const auto &m = scopes_[size_t(scope)];
    if (const auto it = m.find(old); it != m.end()) {
      return &blocks_[size_t(it->second)];
    }
  }
  if (const auto it = idByOld_.find(old); it != idByOld_.end()) {
    return &blocks_[size_t(it->second)];
  }
  return nullptr;
}

Ref BlendFile::resolve(uint64_t old, int scope, int64_t idx) const
{
  const Block *b = find(old, scope);
  if (!b || b->sdna < 0 || size_t(b->sdna) >= structs_.size()) {
    return {};
  }
  const int64_t size = structs_[size_t(b->sdna)].size;
  if (idx < 0 || (idx + 1) * size > b->len) {
    return {};
  }
  return Ref(this, b->data + idx * size, b->sdna, b->scope, old);
}

std::vector<Ref> BlendFile::ids(std::string_view code) const
{
  std::vector<Ref> r;
  const uint32_t c = code4(code[0], code[1], 0, 0);
  for (const Block &b : blocks_) {
    if (b.code == c) {
      r.push_back(Ref(this, b.data, b.sdna, b.scope, b.old));
    }
  }
  return r;
}

Ref BlendFile::idByName(std::string_view code, std::string_view name) const
{
  for (const Ref &r : ids(code)) {
    if (r.idName() == name) {
      return r;
    }
  }
  return {};
}

Ref BlendFile::global() const
{
  for (const Block &b : blocks_) {
    if (b.code == code4('G', 'L', 'O', 'B')) {
      return Ref(this, b.data, b.sdna, b.scope, b.old);
    }
  }
  return {};
}

std::string BlendFile::absPath(const std::string &p) const
{
  if (p.rfind("//", 0) != 0) {
    return p;
  }
  // The file may have been copied: prefer its current folder.
  const auto dir = std::filesystem::absolute(std::filesystem::u8path(path_)).parent_path();
  const auto here = (dir / std::filesystem::u8path(p.substr(2))).lexically_normal();
  if (std::filesystem::exists(here)) {
    return std::string(reinterpret_cast<const char *>(here.u8string().c_str()));
  }
  if (const Ref g = global()) {
    const auto orig = std::filesystem::u8path(g.str("filepath")).parent_path();
    const auto o = (orig / std::filesystem::u8path(p.substr(2))).lexically_normal();
    if (std::filesystem::exists(o)) {
      return std::string(reinterpret_cast<const char *>(o.u8string().c_str()));
    }
  }
  return std::string(reinterpret_cast<const char *>(here.u8string().c_str()));
}

/* ---- Ref ---- */

const SdnaStruct &Ref::sdna() const { return file_->structs()[size_t(s_)]; }

const std::string &Ref::type() const
{
  static const std::string none;
  return p_ ? sdna().name : none;
}

const SdnaMember *Ref::member(const std::string &name) const
{
  if (!p_) {
    return nullptr;
  }
  const SdnaStruct &s = sdna();
  const auto it = s.index.find(name);
  return it == s.index.end() ? nullptr : &s.members[size_t(it->second)];
}

Ref Ref::sub(const std::string &name, int idx) const
{
  const SdnaMember *m = member(name);
  if (!m || m->pointer || m->structIndex < 0 || idx >= m->count) {
    return {};
  }
  return Ref(file_, p_ + m->offset + idx * m->elemSize, m->structIndex, scope_, old_);
}

uint64_t Ref::rawPtr(const std::string &name, int idx) const
{
  const SdnaMember *m = member(name);
  return (m && m->pointer && idx < m->count) ? rd64(p_ + m->offset + idx * 8) : 0;
}

Ref Ref::ptr(const std::string &name, int64_t idx) const
{
  const SdnaMember *m = member(name);
  if (!m || !m->pointer) {
    return {};
  }
  const uint64_t old = rd64(p_ + m->offset);
  const Block *b = file_->find(old, scope_);
  if (!b) {
    return {};
  }
  // Blocks written without type information take the type of the pointer.
  if (b->sdna == 0 || file_->structs()[size_t(b->sdna)].name == "raw_data") {
    if (m->structIndex < 0) {
      return {};
    }
    const int64_t size = file_->structs()[size_t(m->structIndex)].size;
    if (size == 0 || (idx + 1) * size > b->len) {
      return {};
    }
    return Ref(file_, b->data + idx * size, m->structIndex, b->scope, old);
  }
  return file_->resolve(old, scope_, idx);
}

Ref Ref::ptrArray(const std::string &name, int64_t idx) const
{
  int64_t len = 0;
  const uint8_t *p = bytes(name, &len);
  if (!p || (idx + 1) * 8 > len) {
    return {};
  }
  return file_->resolve(rd64(p + idx * 8), scope_);
}

const uint8_t *Ref::bytes(const std::string &name, int64_t *len) const
{
  const SdnaMember *m = member(name);
  const Block *b = (m && m->pointer) ? file_->find(rd64(p_ + m->offset), scope_) : nullptr;
  if (len) {
    *len = b ? b->len : 0;
  }
  return b ? b->data : nullptr;
}

int64_t Ref::blockCount(const std::string &name) const
{
  const SdnaMember *m = member(name);
  const Block *b = (m && m->pointer) ? file_->find(rd64(p_ + m->offset), scope_) : nullptr;
  return b ? b->nr : 0;
}

double Ref::num(const std::string &name, double def, int idx) const
{
  const SdnaMember *m = member(name);
  if (!m || m->pointer || idx >= m->count) {
    return def;
  }
  const uint8_t *p = p_ + m->offset + idx * m->elemSize;
  const std::string &t = m->type;
  auto as = [&](auto v) { memcpy(&v, p, sizeof(v)); return double(v); };
  if (t == "float") return as(float());
  if (t == "double") return as(double());
  if (t == "int" || t == "int32_t") return as(int32_t());
  if (t == "uint" || t == "uint32_t" || t == "unsigned int") return as(uint32_t());
  if (t == "short" || t == "int16_t") return as(int16_t());
  if (t == "ushort" || t == "uint16_t") return as(uint16_t());
  if (t == "char" || t == "int8_t") return as(int8_t());
  if (t == "uchar" || t == "uint8_t" || t == "bool") return as(uint8_t());
  if (t == "int64_t") return as(int64_t());
  if (t == "uint64_t") return as(uint64_t());
  return def;
}

std::string Ref::str(const std::string &name) const
{
  const SdnaMember *m = member(name);
  if (!m) {
    return {};
  }
  if (m->pointer) {
    int64_t len = 0;
    const char *c = reinterpret_cast<const char *>(bytes(name, &len));
    return c ? std::string(c, strnlen(c, size_t(len))) : std::string();
  }
  const char *c = reinterpret_cast<const char *>(p_ + m->offset);
  return std::string(c, strnlen(c, size_t(m->size)));
}

std::string Ref::idName() const
{
  const Ref id = has("id") ? sub("id") : *this;
  const std::string n = id.str("name");
  return n.size() > 2 ? n.substr(2) : n;
}

std::string Ref::idCode() const
{
  const Ref id = has("id") ? sub("id") : *this;
  return id.str("name").substr(0, 2);
}

std::vector<Ref> Ref::list(const std::string &name) const
{
  std::vector<Ref> r;
  const Ref lb = sub(name);
  if (!lb) {
    return r;
  }
  for (Ref e = file_->resolve(lb.rawPtr("first"), scope_); e;) {
    r.push_back(e);
    // Derived structs embed `next` in a nested base struct.
    Ref link = e;
    while (link && !link.has("next")) {
      const SdnaStruct &s = link.sdna();
      if (s.members.empty() || s.members[0].structIndex < 0 || s.members[0].pointer) {
        link = Ref();
        break;
      }
      link = link.sub(s.members[0].name);
    }
    e = link ? file_->resolve(link.rawPtr("next"), scope_) : Ref();
    if (r.size() > 10000000) {
      throw std::runtime_error("cyclic list in .blend file");
    }
  }
  return r;
}

/* ---- IDProperty ---- */

Ref idpropFind(const Ref &group, std::string_view name)
{
  if (!group) {
    return {};
  }
  for (const Ref &p : group.sub("data").list("group")) {
    if (p.str("name") == name) {
      return p;
    }
  }
  return {};
}

double idpropNum(const Ref &group, std::string_view name, double def)
{
  const Ref p = idpropFind(group, name);
  if (!p) {
    return def;
  }
  const Ref d = p.sub("data");
  const int v = d.i("val"), v2 = d.i("val2");
  switch (p.i("type")) {
    case 1:   // Int, also used for enums.
    case 10:  // Boolean.
      return v;
    case 2: {
      float f;
      memcpy(&f, &v, 4);
      return f;
    }
    case 8: {
      const uint64_t u = uint64_t(uint32_t(v)) | uint64_t(uint32_t(v2)) << 32;
      double x;
      memcpy(&x, &u, 8);
      return x;
    }
    default:
      return def;
  }
}

Ref idpropGroup(const Ref &idOwner, std::string_view name)
{
  const Ref id = idOwner.has("id") ? idOwner.sub("id") : idOwner;
  for (const char *field : {"system_properties", "properties"}) {
    if (const Ref r = idpropFind(id.ptr(field), name)) {
      return r;
    }
  }
  return {};
}

}  // namespace brw
