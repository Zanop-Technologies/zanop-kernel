// Distro branding configuration.
//
// The kernel itself is distro-agnostic: everything user-visible that used to
// be hard-coded to "Zanop OS" / "Zanop Desktop OS" now comes from these
// macros, so a downstream distro can rebrand the same kernel binary without
// touching kernel sources. This is Zanop's own kernel -- it is not Linux and
// makes no Linux claim; the identifiers below are whatever the shipping
// distro calls its OS. Override any of them on the make command line, e.g.:
//
//     make ZANOP_DISTRO_NAME="Forkix OS" ZANOP_KERNEL_NAME="forkix"
//
// Defaults keep the upstream Zanop identity.
#pragma once

#ifndef ZANOP_DISTRO_NAME
#define ZANOP_DISTRO_NAME "Zanop OS" // product/distro name shown to users
#endif

#ifndef ZANOP_KERNEL_NAME
#define ZANOP_KERNEL_NAME "zanop" // uname -s style kernel identifier
#endif

#ifndef ZANOP_KERNEL_RELEASE
#define ZANOP_KERNEL_RELEASE "0.0.9" // uname -r style version string
#endif

#ifndef ZANOP_NODENAME
#define ZANOP_NODENAME "zanop" // default hostname reported by uname
#endif

#ifndef ZANOP_BOOT_BANNER
#define ZANOP_BOOT_BANNER ZANOP_DISTRO_NAME // text on the graphical boot splash
#endif
