// Prints any struct in a .blend file. Debugging aid for the reader.
//   blend_dump file.blend                     block summary
//   blend_dump file.blend OB [name] [depth]   IDs of a type
#include "BlendFile.h"
#include <cstdio>
#include <map>
using namespace brw;

static void dump(const Ref &r, int depth, int ind)
{
  for (const SdnaMember &m : r.sdna().members) {
    if (m.name.rfind("_pad", 0) == 0 || m.name == "next" || m.name == "prev" || m.name == "runtime") continue;
    printf("%*s%s %s%s", ind, "", m.type.c_str(), m.pointer ? "*" : "", m.name.c_str());
    if (m.count > 1) printf("[%d]", m.count);
    if (m.pointer) {
      const uint64_t p = r.rawPtr(m.name);
      const Block *b = r.file()->find(p, r.scope());
      printf(" = %s", p ? (b ? "" : "(dangling)") : "null");
      if (b) {
        const Ref t = r.ptr(m.name);
        printf("block len=%lld nr=%lld %s", (long long)b->len, (long long)b->nr, t ? t.type().c_str() : "raw");
        if (m.type == "char") printf(" \"%s\"", r.str(m.name).c_str());
        if (t && (t.has("id") || t.type() == "ID")) printf(" -> %s", t.idName().c_str());
        else if (t && depth > 0) { printf("\n"); for (int64_t i = 0; i < std::min<int64_t>(b->nr, 4); i++) if (const Ref e = r.ptr(m.name, i)) dump(e, depth - 1, ind + 4); continue; }
      }
      printf("\n");
    }
    else if (m.type == "ListBase" || m.type == "ListBaseT") {
      const auto l = r.list(m.name);
      printf(" list n=%zu\n", l.size());
      if (depth > 0) for (const Ref &e : l) { printf("%*s- %s\n", ind + 2, "", e.type().c_str()); dump(e, depth - 1, ind + 4); }
    }
    else if (m.type == "char" && m.count > 1) printf(" = \"%s\"\n", r.str(m.name).c_str());
    else if (m.structIndex >= 0) { printf(" {\n"); if (const Ref s = r.sub(m.name)) if (m.type != "ID" || depth > 1) dump(s, depth, ind + 4); printf("%*s}\n", ind, ""); }
    else { printf(" ="); for (int i = 0; i < std::min(m.count, 16); i++) printf(" %g", r.num(m.name, 0, i)); printf("\n"); }
  }
}

int main(int argc, char **argv)
{
  try {
    BlendFile f;
    f.open(argv[1]);
    printf("version %d.%d, %zu blocks, %zu structs\n", f.version(), f.subversion(), f.blocks().size(), f.structs().size());
    if (argc < 3) {
      std::map<std::string, int> n;
      for (const Block &b : f.blocks()) n[std::string((const char *)&b.code, strnlen((const char *)&b.code, 4))]++;
      for (auto &[k, v] : n) printf("%-5s %d\n", k.c_str(), v);
      return 0;
    }
    for (const Ref &r : f.ids(argv[2])) {
      if (argc > 3 && *argv[3] && r.idName() != argv[3]) continue;
      printf("== %s\n", r.idName().c_str());
      if (argc > 3) dump(r, argc > 4 ? atoi(argv[4]) : 0, 2);
    }
  }
  catch (const std::exception &e) { fprintf(stderr, "%s\n", e.what()); return 1; }
}
