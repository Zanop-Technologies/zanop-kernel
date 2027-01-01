// legacy_shell shim for distros NOT based on Zanop Desktop OS (ZDOS).
//
// src/main.cpp falls back to legacy_shell::run() whenever the graphical
// desktop stack is not linked (no framebuffer, or no boot payload). Upstream
// that function lives in ../zanop-desktop-os/shell/src/legacy_shell.cpp,
// which a non-ZDOS checkout does not have. This shim provides the same
// entry point backed by the in-kernel ECMXS shell, so the kernel links and
// boots standalone.
//
// Template.makefile (non-ZDOS distros) and the upstream Makefile's server
// (no-gui) build use this file. The upstream GUI build does NOT -- there the
// real ZDOS legacy shell takes its place, since the Terminal app needs it.
#include "../shell/shell.hpp"

namespace legacy_shell {

void run() {
    Shell::run();
}

} // namespace legacy_shell
