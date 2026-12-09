#pragma once
#include "../types.hpp"
#include "multiboot.hpp"

namespace Framebuffer {

// Call once at boot with the multiboot info pointer RDI carried in
// from boot.asm. Returns false if no usable framebuffer was found
// (caller should fall back to VGA text mode in that case).
bool init(std::uint64_t multiboot_info_addr);
// Allocate the back buffer and point the drawing surface at it. Call once
// after init(). Returns false if no usable buffer can be obtained, in which
// case the driver keeps drawing straight to the display (still correct,
// just flicker-prone).
bool enable_double_buffer();
bool is_double_buffered();
// Copy the finished back buffer out to the display in one pass. A no-op
// when double buffering is unavailable. This is what stops the desktop from
// flickering: callers draw a whole frame invisible, then flip it.
void present();
// Same as present() but copies only the given rectangle (clipped to the
// screen). Used to flip a small changed area, such as the mouse pointer,
// without moving the whole frame.
void present_rect(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h);

bool is_available();

void put_pixel(std::uint32_t x, std::uint32_t y, std::uint8_t r, std::uint8_t g, std::uint8_t b);
std::uint32_t read_pixel_raw(std::uint32_t x, std::uint32_t y);
void put_pixel_raw(std::uint32_t x, std::uint32_t y, std::uint32_t pixel);
// Copies a block of raw pixels (stride = pixels per source row) onto the drawing
// surface, or off it, a whole row at a time. Clipped to the screen on the right
// and bottom; x and y must already be on the screen.
void write_pixels(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h,
                  const std::uint32_t* src, std::size_t stride);
void read_pixels(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h,
                 std::uint32_t* dst, std::size_t stride);
void fill_rect(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h,
                std::uint8_t r, std::uint8_t g, std::uint8_t b);

// Draws a packed RGB888 (3 bytes per pixel, row-major, no padding)
// bitmap at (x, y). Used for embedded photo data -- see
// tools/photo_to_bitmap.py for how that data gets generated.
void draw_rgb_bitmap(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h,
                       const std::uint8_t* rgb_data);

std::uint32_t width();
std::uint32_t height();

} // namespace Framebuffer