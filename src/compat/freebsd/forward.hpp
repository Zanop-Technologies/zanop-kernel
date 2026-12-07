// Normally-complete types as opaque handles. FreeBSD driver sources include
// <sys/param.h> before <sys/mbuf.h>/<net/if_var.h>, so the first forward
// declaration of these names in a translation unit is here, at global scope.
// The full definitions in mbuf.hpp/ifnet.hpp then use these same tags; the
// other handle types (callout, task, bus_dma_tag, ...) are defined only in
// freebsd:: so that their names do not collide at global scope.
struct mbuf;
struct ifnet;
struct device;
struct if_ctx_s;
