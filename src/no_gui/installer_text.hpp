#ifndef NO_GUI_INSTALLER_TEXT_HPP
#define NO_GUI_INSTALLER_TEXT_HPP

namespace no_gui_installer {

// Runs the full text-mode Setup flow (Welcome, License, Setup Type, User
// Information, Installing, Finish) on the VGA text screen. Blocks until the
// user finishes or cancels, then returns to the shell.
void run_text_installer();

} // namespace no_gui_installer

#endif
