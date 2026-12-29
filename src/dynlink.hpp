#ifndef ZANOP_DYNLINK_HPP
#define ZANOP_DYNLINK_HPP

// Stage 1 of dynamic ELF support: shape and stubs only.
//
// The kernel can already load static ELF64 images (ProcessVM::load_elf).
// Dynamic images need three things beyond that: an interpreter (PT_INTERP)
// loaded as the process's entry, shared libraries mapped and relocated, and
// a dynamic linker that does that work in ring 3. This header is the seam
// those pieces will hang from; nothing here is wired up yet. See
// docs/sys/dynlink.md for the plan and what Stage 1 covers.
//
//   DynImageInfo  -- what load_elf() reports about a dynamic image: where its
//                    program headers landed, its entry, its PT_DYNAMIC and the
//                    PT_INTERP path. Static images leave interp_path empty.
//   link_image()  -- Stage 1 stub: validates the info and returns the entry
//                    it would jump to (the interpreter's, for a dynamic
//                    image). Currently refuses dynamic images with
//                    -ENOSYS until the loader below exists.
//   load_shared() -- Stage 1 stub: reserved for the shared-library map/reloc
//                    pass.

#include "types.hpp"

namespace DynLink {

// Maximum bytes of a PT_INTERP path kept by the ELF loader, including NUL.
constexpr size_t MAX_INTERP_PATH = 64;

// What a loaded dynamic image looks like, as parsed by ProcessVM::load_elf().
struct DynImageInfo {
    bool dynamic;                   // the image has PT_DYNAMIC and PT_INTERP
    uintptr_t entry;                // executable's entry point (as linked)
    uintptr_t phdr_address;         // in-memory program headers (AT_PHDR)
    uint16_t phnum;                 // AT_PHNUM
    uint16_t phentsize;             // AT_PHENT
    uintptr_t dynamic_address;      // PT_DYNAMIC in memory (0 when static)
    char interp_path[MAX_INTERP_PATH]; // PT_INTERP string (empty when static)
};

// Returns 0 when the image can be executed by the kernel as-is (static),
// or the interpreter's path needs to be loaded. Stage 1: always returns
// -ENOSYS for a dynamic image (there is no interpreter yet).
int link_image(const DynImageInfo& info);

} // namespace DynLink

#endif