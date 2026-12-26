#ifndef ARCH_I386_PIC_HPP
#define ARCH_I386_PIC_HPP

namespace Arch {
namespace PIC {

void init();
void send_eoi(unsigned char irq);

} // namespace PIC
} // namespace Arch

#endif
