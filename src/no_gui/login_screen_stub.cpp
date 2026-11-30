// Server (no-gui) build stub for login_screen relogin hooks.
//
// The graphical login screen lives in zanop-desktop-os/login and depends
// on the compositor and input drivers, none of which are linked into the
// text-only zanop-server.iso. legacy_shell.cpp and shell.cpp still call
// the relogin request/clear hooks, so this stub supplies no-op versions:
// the ECMXS text shell simply keeps running instead of cycling back
// through a (nonexistent) graphical login screen.
#include "../../zanop-desktop-os/login/src/login_screen.hpp"

namespace login_screen {

void run() {}

void open_users() {}

void request_relogin() {}

bool relogin_requested() { return false; }

void clear_relogin_request() {}

} // namespace login_screen
