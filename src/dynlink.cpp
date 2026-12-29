// Stage 1 of dynamic ELF support: stubs. See src/dynlink.hpp and
// docs/sys/dynlink.md.
#include "dynlink.hpp"

namespace DynLink {

int link_image(const DynImageInfo& info) {
    if (!info.dynamic) return 0;      // static image: nothing to link
    return -38;                       // -ENOSYS: no interpreter yet
}

} // namespace DynLink