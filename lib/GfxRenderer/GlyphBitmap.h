#pragma once

#include <algorithm>
#include <cstdint>

// Glyph rasterizer that resolves orientation, clipping and framebuffer
// addressing once per glyph instead of once per pixel. It has no dependency
// on GfxRenderer so it can be unit-tested on the host.
namespace glyphBitmap {

// Framebuffer plane a glyph is painted into.
enum class Plane : uint8_t { BW, GrayLSB, GrayMSB, AbsoluteLSB, AbsoluteMSB };

// Position of glyph pixel (0, 0) plus the step for one move along the glyph's
// x and y axes, all in one coordinate space. The axes must describe an
// orthogonal unit rotation: each is +/-1 on exactly one component.
struct Frame {
  int x;
  int y;
  int dxX;
  int dxY;
  int dyX;
  int dyY;
};

// Where a glyph lands in physical framebuffer space.
struct Target {
  uint8_t* buffer;  // First byte of row originY (framebuffer or strip scratch)
  int width;        // Physical panel width in pixels
  int stride;       // Bytes per physical row
  int originY;      // First physical row held by buffer
  int rows;         // Number of physical rows held by buffer
  Frame frame;      // Physical placement of the glyph
};

// Half-open rectangle in glyph-local pixel coordinates.
struct Clip {
  int left;
  int top;
  int right;
  int bottom;
};

// Narrow [start, end) on one glyph axis so that base + i * step stays within
// [lower, upper). step is +1 or -1 because the transform is orthogonal.
inline void clipAxis(int base, int step, int lower, int upper, int& start, int& end) {
  if (step > 0) {
    start = std::max(start, lower - base);
    end = std::min(end, upper - base);
  } else {
    start = std::max(start, base - upper + 1);
    end = std::min(end, base - lower + 1);
  }
}

// Narrow a glyph-local clip so every kept pixel maps inside the half-open
// rectangle [left, right) x [top, bottom) of the space frame is expressed in.
// Which glyph axis runs along that space's x depends on the rotation:
// dxX != 0 means glyph x does. Runs twice per glyph, so it stays inline
// under -Os.
__attribute__((always_inline)) inline void clipToRect(const Frame& frame, int left, int top, int right, int bottom,
                                                      Clip& clip) {
  if (frame.dxX != 0) {
    clipAxis(frame.x, frame.dxX, left, right, clip.left, clip.right);
    clipAxis(frame.y, frame.dyY, top, bottom, clip.top, clip.bottom);
  } else {
    clipAxis(frame.x, frame.dyX, left, right, clip.top, clip.bottom);
    clipAxis(frame.y, frame.dxY, top, bottom, clip.left, clip.right);
  }
}

// Each mask indexes the source ink coverage (0..3). Transparent pixels keep the background.
struct Paint {
  uint8_t writes;
  uint8_t clears;
};

constexpr Paint paintForPlane(Plane plane, bool twoBit, bool black) {
  if (!twoBit) return {0x02, static_cast<uint8_t>(black ? 0x02 : 0)};
  switch (plane) {
    case Plane::BW:
      return {0x0e, static_cast<uint8_t>(black ? 0x0e : 0)};
    case Plane::GrayLSB:
      return {0x04, 0};
    case Plane::GrayMSB:
      return {0x06, 0};
    case Plane::AbsoluteLSB:
      return {0x0e, static_cast<uint8_t>(black ? 0x0a : 0x04)};
    case Plane::AbsoluteMSB:
      return {0x0e, static_cast<uint8_t>(black ? 0x0c : 0x02)};
  }
  return {};
}

__attribute__((always_inline)) inline void paint(uint8_t* buffer, int destination, uint8_t coverage, Paint plan) {
  const unsigned ink = 1u << coverage;
  if (!(plan.writes & ink)) return;
  const uint8_t mask = 0x80u >> (destination & 7);
  if (plan.clears & ink)
    buffer[destination >> 3] &= static_cast<uint8_t>(~mask);
  else
    buffer[destination >> 3] |= mask;
}

// Packed 1-bit or 2-bit glyphs have contiguous rows, including non-byte-aligned widths.
// Absolute grayscale stores both bits of each nontransparent pixel's target tone.
template <bool paired>
inline void drawImpl(const uint8_t* bitmap, int width, int height, bool twoBit, Plane plane, bool state,
                     const Target& target, Clip clip, uint8_t* secondBuffer) {
  const Paint first = paintForPlane(plane, twoBit, state);
  const Plane secondPlane = plane == Plane::GrayLSB       ? Plane::GrayMSB
                            : plane == Plane::AbsoluteLSB ? Plane::AbsoluteMSB
                                                          : plane;
  const Paint second = paintForPlane(secondPlane, twoBit, state);
  const auto paintPixel = [&](int destination, uint8_t ink) __attribute__((always_inline)) {
    paint(target.buffer, destination, ink, first);
    if constexpr (paired) paint(secondBuffer, destination, ink, second);
  };

  // Intersect with the glyph bounds, then with the panel width and the
  // buffered row band.
  clip.left = std::max(clip.left, 0);
  clip.top = std::max(clip.top, 0);
  clip.right = std::min(clip.right, width);
  clip.bottom = std::min(clip.bottom, height);
  clipToRect(target.frame, 0, target.originY, target.width, target.originY + target.rows, clip);
  if (clip.left >= clip.right || clip.top >= clip.bottom) return;

  // Walk the framebuffer as a flat bit index. One glyph column advances
  // stepX bits and one glyph row advances stepY bits; each is +/-1 for the
  // axis that maps to physical x, or +/-strideBits for physical y.
  const Frame& frame = target.frame;
  const int strideBits = target.stride * 8;
  const int stepX = frame.dxY * strideBits + frame.dxX;
  const int stepY = frame.dyY * strideBits + frame.dyX;
  int rowBit = (frame.y - target.originY) * strideBits + frame.x + clip.left * stepX + clip.top * stepY;
  for (int y = clip.top; y < clip.bottom; ++y, rowBit += stepY) {
    int source = y * width + clip.left;
    int destination = rowBit;
    int remaining = clip.right - clip.left;
    if (twoBit) {
      // Rows are bit-contiguous, not byte-padded. Align after any clipped prefix.
      while (remaining && (source & 3)) {
        paintPixel(destination, (bitmap[source >> 2] >> (6 - (source & 3) * 2)) & 3);
        ++source;
        destination += stepX;
        --remaining;
      }
      while (remaining >= 4) {
        const uint8_t packed = bitmap[source >> 2];
        paintPixel(destination, packed >> 6);
        paintPixel(destination + stepX, (packed >> 4) & 3);
        paintPixel(destination + 2 * stepX, (packed >> 2) & 3);
        paintPixel(destination + 3 * stepX, packed & 3);
        source += 4;
        destination += 4 * stepX;
        remaining -= 4;
      }
    }
    // One-bit glyphs and the clipped tail use scalar decoding.
    while (remaining--) {
      const uint8_t ink = twoBit ? ((bitmap[source >> 2] >> (6 - (source & 3) * 2)) & 3)
                                 : ((bitmap[source >> 3] >> (7 - (source & 7))) & 1);
      paintPixel(destination, ink);
      ++source;
      destination += stepX;
    }
  }
}

inline void draw(const uint8_t* bitmap, int width, int height, bool twoBit, Plane plane, bool state,
                 const Target& target, Clip clip) {
  drawImpl<false>(bitmap, width, height, twoBit, plane, state, target, clip, nullptr);
}

// Identical geometry and clipping for both planes; decode each source pixel once.
inline void drawGrayPair(const uint8_t* bitmap, int width, int height, bool twoBit, Plane lsbPlane, bool state,
                         const Target& lsb, uint8_t* msb, Clip clip) {
  drawImpl<true>(bitmap, width, height, twoBit, lsbPlane, state, lsb, clip, msb);
}

}  // namespace glyphBitmap
