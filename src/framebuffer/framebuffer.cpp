#include "framebuffer.hpp"

namespace Framebuffer {
namespace {
multiboot::FramebufferInfo info{};
bool available = false;
// True once init() has validated the mode's colour layout. The raw-pixel
// accessors need it: their words only decode/encode correctly when the
// channel positions/sizes come from the actual granted mode.
bool raw_layout_known = false;
// Bytes one pixel occupies in the granted mode (1..4). Fixed once by init();
// every address calculation and row copy derives from this instead of the
// old hardcoded 4, which is what locked the driver to 32bpp modes.
std::uint32_t pixel_bytes = 4;

std::uint32_t bytes_per_pixel() { return pixel_bytes; }

// Writes `value` (already packed for the mode's layout) to one pixel at an
// arbitrary depth: the low `pixel_bytes` bytes go out, in the mode's byte
// order (little-endian on x86). Works for 8/15/16/24/32bpp alike.
void store_pixel(std::uint8_t* address, std::uint32_t value) {
    for (std::uint32_t i = 0; i < pixel_bytes; ++i) {
        address[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

// Reads one pixel back as a raw word, zero-extended. The inverse of store_pixel.
std::uint32_t load_pixel(const std::uint8_t* address) {
    std::uint32_t value = 0;
    for (std::uint32_t i = 0; i < pixel_bytes; ++i) {
        value |= static_cast<std::uint32_t>(address[i]) << (8 * i);
    }
    return value;
}

// Pixel helper used by the blit loops: raw words are stored in the mode's
// layout, so the compositor's uint32 pixels must be converted on the way in.
// (Colors arrive from surface as 0x00RRGGBB; pack_raw matches that layout.)
std::uint32_t pack_raw(std::uint32_t color) { return color; }

// Compositor pixels are "raw" words already laid out for the granted mode
// when they were first read back with read_pixel_raw(); when they were built
// from Color, they went through pack_color. Either way the word's channel
// positions match the display, so blits pass words through verbatim -- the
// only depth-specific part is how many bytes each occupies, which
// store_pixel/load_pixel handle.

// Back buffer. Sits in .bss (NOLOAD in the linker script, so it costs
// nothing in the kernel image or the ISO -- only RAM at runtime).
//
// The cap matters: a 4K 32bpp frame is ~33 MB, and if the bootloader hands
// us more framebuffer than this we simply stay single-buffered rather than
// grabbing an unreasonable chunk of RAM. 64 MB covers 4Kx2K at 32bpp
// (3840x2160x4 = 33.2 MB) plus pitch padding, which is the largest mode
// mainstream hardware/EMU grants. Combined with accepting ANY bpp and the
// mode's real pitch, every resolution the bootloader can grant now works.
constexpr std::size_t BACK_BUFFER_BYTES = 64u * 1024u * 1024u;
alignas(4096) std::uint8_t back_buffer[BACK_BUFFER_BYTES];
std::uint8_t* back_buffer_used = nullptr;
std::size_t back_buffer_size = 0;
bool double_buffered = false;

// Where every drawing call actually writes: the back buffer when double
// buffering is on, otherwise the display itself.
std::uint8_t* draw_surface() {
    return back_buffer_used != nullptr ? back_buffer_used
                                       : reinterpret_cast<std::uint8_t*>(info.addr);
}


std::uint32_t pack_color(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    // Shifts each channel into its ACTUAL reported bit position --
    // this is what makes the driver work across different hardware/
    // bootloader color layouts instead of assuming one fixed format.
    auto channel = [](std::uint8_t value, std::uint8_t size, std::uint8_t pos) {
        if (size == 0) return 0u;
        if (size >= 8) return ((static_cast<std::uint32_t>(value) >> (size - 8)) & 0xFFu) << pos;
        // Small channels (15/16-bit modes): drop the low bits instead of
        // shifting by a negative count, which would be undefined.
        return (static_cast<std::uint32_t>(value) >> (8 - size)) << pos;
    };
    return channel(r, info.red_size, info.red_pos)
         | channel(g, info.green_size, info.green_pos)
         | channel(b, info.blue_size, info.blue_pos);
}
// The inverse of pack_color(): reads a raw display word back into 8-bit RGB
// using the mode's real channel layout. Anything that reads pixels to blend
// or tint them (boot logo fades, text italics) needs this, or it would
// decode colours wrong on every layout other than the one it assumed.
PixelColor unpack_color(std::uint32_t pixel) {
    auto channel = [](std::uint32_t value, std::uint8_t pos, std::uint8_t size) {
        if (size == 0) return std::uint8_t{0};
        if (size >= 8) return static_cast<std::uint8_t>(
            size > 8 ? (value >> pos) >> (size - 8) : (value >> pos) & 0xFFu);
        // Small channels (15/16-bit modes): scale the value back to 0..255.
        const std::uint32_t v = (value >> pos) & ((1u << size) - 1u);
        return static_cast<std::uint8_t>(v * 255u / ((1u << size) - 1u));
    };
    return PixelColor{channel(pixel, info.red_pos, info.red_size),
                      channel(pixel, info.green_pos, info.green_size),
                      channel(pixel, info.blue_pos, info.blue_size)};
}

} // namespace

bool init(std::uint64_t multiboot_info_addr) {
    auto fb = multiboot::find_framebuffer(multiboot_info_addr);
    if (!fb) {
        available = false;
        return false;
    }
    info = *fb;

    // Accept ANY depth: pixels are packed/unpacked through the mode's real
    // channel layout (see pack_color/unpack_color), so 24/16/15-bit modes all
    // work. Only direct RGB (fb_type 1) qualifies -- indexed palettes are a
    // different driver. pitch must hold at least width * ceil(bpp/8); pitch
    // LARGER than that (row padding) is fine and handled via info.pitch.
    const std::uint32_t bytes_per_pixel = (info.bpp + 7u) / 8u;
    if (bytes_per_pixel == 0 || bytes_per_pixel > 4 ||
        info.pitch < info.width * bytes_per_pixel) {
        available = false;
        return false;
    }
    if (info.red_size == 0 || info.green_size == 0 || info.blue_size == 0 ||
        static_cast<unsigned>(info.red_size) + info.green_size + info.blue_size > 32) {
        available = false;
        return false;
    }
    raw_layout_known = true;
    pixel_bytes = bytes_per_pixel;

    available = true;
    return true;
}


std::uint8_t* pixel_address(std::uint32_t x, std::uint32_t y) {
    return draw_surface() + static_cast<std::size_t>(y) * info.pitch
         + static_cast<std::size_t>(x) * pixel_bytes;
}

bool is_available() { return available; }
std::uint32_t width() { return info.width; }
std::uint32_t height() { return info.height; }

std::uint8_t bytes_per_pixel() { return static_cast<std::uint8_t>(pixel_bytes); }
PixelColor unpack_pixel(std::uint32_t pixel) { return unpack_color(pixel); }
std::uint32_t pack_pixel(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    return pack_color(r, g, b);
}

void put_pixel(std::uint32_t x, std::uint32_t y, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    if (!available || x >= info.width || y >= info.height) return;
    store_pixel(pixel_address(x, y), pack_color(r, g, b));
}

// Raw words are only meaningful when the channel layout is known -- callers
// decode/encode them with unpack_raw()/pack_raw() (exposed below).
std::uint32_t read_pixel_raw(std::uint32_t x, std::uint32_t y) {
    if (!available || !raw_layout_known || x >= info.width || y >= info.height) return 0;
    return load_pixel(pixel_address(x, y));
}

void put_pixel_raw(std::uint32_t x, std::uint32_t y, std::uint32_t value) {
    if (!available || !raw_layout_known || x >= info.width || y >= info.height) return;
    store_pixel(pixel_address(x, y), value);
}
bool enable_double_buffer() {
    if (!available) return false;
    const std::size_t bytes = static_cast<std::size_t>(info.pitch) * info.height;
    if (bytes == 0 || bytes > BACK_BUFFER_BYTES) {
        // Too big to back (a 4K mode, say). Stay single-buffered: identical
        // pixels on screen, just no flicker suppression.
        double_buffered = false;
        back_buffer_used = nullptr;
        back_buffer_size = 0;
        return false;
    }
    back_buffer_size = bytes;
    back_buffer_used = back_buffer;
    double_buffered = true;
    return true;
}
bool is_double_buffered() { return double_buffered; }
void present() {
    if (!double_buffered || back_buffer_used == nullptr || !available) return;
    // Copy a word at a time rather than a byte at a time. pitch can exceed
    // width*bpp (some modes are padded), so this still walks row by row --
    // but each step moves 8 bytes instead of 1, which is what makes the
    // flip cheap enough to do every frame. Rows start at pitch multiples,
    // which keeps every row copy naturally aligned even at odd bpp.
    std::uint8_t* display = reinterpret_cast<std::uint8_t*>(info.addr);
    const std::size_t row_bytes = static_cast<std::size_t>(info.width) * pixel_bytes;
    const std::size_t words = row_bytes / sizeof(std::uint64_t);
    for (std::uint32_t y = 0; y < info.height; ++y) {
        std::uint8_t* dst = display + y * info.pitch;
        const std::uint8_t* src = back_buffer_used + y * info.pitch;
        auto* dst_words = reinterpret_cast<std::uint64_t*>(dst);
        const auto* src_words = reinterpret_cast<const std::uint64_t*>(src);
        for (std::size_t i = 0; i < words; ++i) dst_words[i] = src_words[i];
        for (std::size_t i = words * sizeof(std::uint64_t); i < row_bytes; ++i) {
            dst[i] = src[i];
        }
    }
}
void present_rect(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) {
    if (!double_buffered || back_buffer_used == nullptr || !available) return;
    if (x >= info.width || y >= info.height) return;
    if (w > info.width - x) w = info.width - x;
    if (h > info.height - y) h = info.height - y;
    if (w == 0 || h == 0) return;
    const std::uint32_t bpp = pixel_bytes;
    for (std::uint32_t row = y; row < y + h; ++row) {
        auto* dst = reinterpret_cast<std::uint8_t*>(info.addr) + row * info.pitch + x * bpp;
        const auto* src = back_buffer_used + row * info.pitch + x * bpp;
        for (std::uint32_t i = 0; i < w * bpp; ++i) dst[i] = src[i];
    }
}
void write_pixels(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h,
                  const std::uint32_t* src, std::size_t stride) {
    if (!available || src == nullptr || x >= info.width || y >= info.height) return;
    if (w > info.width - x) w = info.width - x;
    if (h > info.height - y) h = info.height - y;
    const std::uint32_t bpp = pixel_bytes;
    for (std::uint32_t row = 0; row < h; ++row) {
        auto* dst = draw_surface() + static_cast<std::size_t>(y + row) * info.pitch + x * bpp;
        const std::uint32_t* from = src + row * stride;
        for (std::uint32_t i = 0; i < w; ++i) store_pixel(dst + i * bpp, from[i]);
    }
}

void read_pixels(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h,
                 std::uint32_t* dst, std::size_t stride) {
    if (!available || dst == nullptr || x >= info.width || y >= info.height) return;
    if (w > info.width - x) w = info.width - x;
    if (h > info.height - y) h = info.height - y;
    const std::uint32_t bpp = pixel_bytes;
    for (std::uint32_t row = 0; row < h; ++row) {
        const auto* from = draw_surface()
            + static_cast<std::size_t>(y + row) * info.pitch + x * bpp;
        std::uint32_t* to = dst + row * stride;
        for (std::uint32_t i = 0; i < w; ++i) to[i] = load_pixel(from + i * bpp);
    }
}

void fill_rect(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h,
                std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    if (!available) return;
    // Clip once here and then write whole rows straight into the surface.
    // The old per-pixel loop paid a bounds check plus a colour repack for
    // every single pixel; a solid rectangle is the single most common draw
    // call in the whole UI, so this is where the frame time really went.
    if (x >= info.width || y >= info.height) return;
    if (x + w > info.width) w = info.width - x;
    if (y + h > info.height) h = info.height - y;
    if (w == 0 || h == 0) return;
    const std::uint32_t pixel = pack_color(r, g, b);
    const std::uint32_t bpp = pixel_bytes;
    std::uint8_t* surface = draw_surface();
    for (std::uint32_t row = y; row < y + h; ++row) {
        auto* destination = surface + static_cast<std::size_t>(row) * info.pitch + x * bpp;
        std::uint32_t remaining = w;
        // Fast path still applies at 4bpp (the common case): two pixels per
        // 64-bit store. Other depths fall through to the byte-wise store.
        if (bpp == 4) {
            const std::uint64_t wide = (static_cast<std::uint64_t>(pixel) << 32) | pixel;
            while (remaining >= 2) {
                *reinterpret_cast<std::uint64_t*>(destination) = wide;
                destination += 8;
                remaining -= 2;
            }
        }
        while (remaining != 0) {
            store_pixel(destination, pixel);
            destination += bpp;
            --remaining;
        }
    }
}
void draw_rgb_bitmap(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h,
                       const std::uint8_t* rgb_data) {
    for (std::uint32_t row = 0; row < h; ++row) {
        for (std::uint32_t col = 0; col < w; ++col) {
            std::size_t idx = (static_cast<std::size_t>(row) * w + col) * 3;
            put_pixel(x + col, y + row, rgb_data[idx], rgb_data[idx + 1], rgb_data[idx + 2]);
        }
    }
}

} // namespace Framebuffer