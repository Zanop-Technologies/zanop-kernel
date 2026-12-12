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
// Bytes one pixel occupies in the granted mode (1..4). Callers that walk the
// framebuffer themselves (pointer save/restore, fade effects) must stride by
// this instead of assuming 4 -- that assumption is what locked the kernel to
// 32bpp modes before.
std::uint8_t bytes_per_pixel();
// Decodes a raw display word (from read_pixel_raw) into 8-bit RGB using the
// mode's real channel layout, so blending/tinting stays correct at any depth.
// Channels come back in the Color struct's red/green/blue fields.
struct PixelColor { std::uint8_t red; std::uint8_t green; std::uint8_t blue; };
PixelColor unpack_pixel(std::uint32_t raw);
// Packs 8-bit RGB into a raw display word for put_pixel_raw (mode layout).
std::uint32_t pack_pixel(std::uint8_t r, std::uint8_t g, std::uint8_t b);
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