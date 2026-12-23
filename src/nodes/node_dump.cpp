// Lists nodes, sockets and links of all material trees, for debugging the node compiler.
#include <cstdio>
#include "blend/BlendFile.h"
using namespace brw;
static void tree(const Ref &t)
{
  for (const Ref &n : t.list("nodes")) {
    printf("  %s '%s' c1=%d c2=%d storage=%s flag=%d\n", n.str("idname").c_str(), n.str("name").c_str(), n.i("custom1"), n.i("custom2"), n.ptr("storage") ? n.ptr("storage").type().c_str() : "-", n.i("flag"));
    for (const char *l : {"inputs", "outputs"}) {
      printf("    %s:", l);
      for (const Ref &s : n.list(l)) printf(" [%s t%d %g]", s.str("identifier").c_str(), s.i("type"), s.ptr("default_value").num("value", 0, 0));
      printf("\n");
    }
  }
}
int main(int argc, char **argv)
{
  BlendFile f;
  f.open(argv[1]);
  for (const Ref &m : f.ids(argc > 3 ? argv[3] : "MA")) {
    if (argc > 2 && *argv[2] && m.idName() != argv[2]) continue;
    printf("%s nodetree=%d\n", m.idName().c_str(), bool(m.ptr("nodetree")));
    tree(m.idCode() == "NT" ? m : m.ptr("nodetree"));
  }
}
