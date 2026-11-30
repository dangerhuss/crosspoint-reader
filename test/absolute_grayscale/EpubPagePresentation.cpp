#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <memory>
#include <vector>

#include "GrayscaleCapabilities.h"

using freeink::GrayscaleBase;
using freeink::GrayscaleCapabilities;
using freeink::GrayscaleEncoding;
using freeink::GrayscaleMode;

enum class Presentation { Monochrome, Gray };

struct HalDisplay {
  using GrayscaleMode = freeink::GrayscaleMode;
  using GrayscaleBase = freeink::GrayscaleBase;
  using GrayscaleEncoding = freeink::GrayscaleEncoding;
  enum RefreshMode { HALF_REFRESH, FAST_REFRESH };
  enum class Controller { SSD1677, UC8279 };
  Controller controller = Controller::SSD1677;
  Controller getController() const { return controller; }
  void setOverlayFullTone(bool) {}
} display;

struct BoardConfig {
  static inline bool picco = false;
  static bool isPicco() { return picco; }
  static bool isEegoA4() { return false; }
};
struct {
  bool deviceIsX3() const { return false; }
} gpio;
struct CrossPointSettings {
  enum { IMAGES_DISPLAY_BW, IMAGES_DISPLAY_GRAY };
  int imageRendering = IMAGES_DISPLAY_GRAY;
  bool textAntiAliasing = true;
  int getRefreshFrequency() const { return 12; }
  int getReaderFontId() const { return 0; }
} SETTINGS;

struct GfxRenderer {
  static constexpr int height = 161;  // The final 80-row strip is short.
  enum RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB };
  GrayscaleCapabilities overlay, absolute;
  RenderMode mode = BW;
  bool paired = false;
  std::array<bool, 2> textDrawn{};
  bool allowBwStorage = true;
  bool allowGraySession = true;
  mutable bool deferred = false;
  mutable bool absoluteTextAa = false;
  mutable std::vector<Presentation> presentations;
  std::array<int, 2> rows{};

  GrayscaleCapabilities grayscaleCapabilities(GrayscaleMode mode = GrayscaleMode::Overlay) const {
    if (mode == GrayscaleMode::Overlay) return overlay;
    return mode == GrayscaleMode::Absolute ? absolute : GrayscaleCapabilities{};
  }
  void displayBuffer(HalDisplay::RefreshMode) const { presentations.push_back(Presentation::Monochrome); }
  void displayBufferAsync(HalDisplay::RefreshMode refresh) const { displayBuffer(refresh); }
  bool displayGrayscaleBase(GrayscaleMode mode, HalDisplay::RefreshMode refresh, bool antialias = false) const {
    const auto caps = grayscaleCapabilities(mode);
    if (!allowGraySession || !caps.supported()) return false;
    deferred = caps.base == GrayscaleBase::Combined;
    if (!deferred) displayBuffer(refresh);
    absoluteTextAa = antialias;
    return true;
  }
  void displayGrayscaleBase(HalDisplay::RefreshMode refresh) const {
    displayGrayscaleBase(GrayscaleMode::Overlay, refresh);
  }
  void writeGrayscalePlaneStrip(bool lsb, const uint8_t*, int y, int count) {
    int& staged = rows[lsb ? 0 : 1];
    assert(staged == y && count > 0 && count <= height - y);
    staged += count;
  }
  void copyGrayscaleLsbBuffers() { writeGrayscalePlaneStrip(true, nullptr, 0, height); }
  void copyGrayscaleMsbBuffers() { writeGrayscalePlaneStrip(false, nullptr, 0, height); }
  void displayGrayBuffer() {
    assert(rows[0] == height && rows[1] == height);
    presentations.push_back(Presentation::Gray);
    deferred = false;
  }

  struct Prewarm {
    Prewarm createPrewarmScope() { return {}; }
    void endScanAndPrewarm() {}
  } prewarm;
  Prewarm* getFontCacheManager() { return &prewarm; }
  int getDisplayHeight() const { return height; }
  int getDisplayWidthBytes() const { return 1; }
  bool storeBwBuffer() { return allowBwStorage; }
  void restoreBwBuffer() {}
  void beginStripTarget(uint8_t*, int, int) {}
  void beginGrayPairTarget(uint8_t*, uint8_t*, int) { paired = true; }
  void endStripTarget() { paired = false; }
  void setDitherImagesInBw(bool) {}
  void setRenderMode(RenderMode nextMode) { mode = nextMode; }
  void clearScreen(uint8_t = 0xff) {}
  void preconditionGrayscale() {}
  void waitRefreshComplete() {}
  void cleanupGrayscaleWithFrameBuffer() {
    if (deferred) displayBuffer(HalDisplay::FAST_REFRESH);
    deferred = false;
  }
};

struct Page {
  bool images = false, cold = false;
  bool hasImages() const { return images; }
  bool hasImagesNeedingDecode() const { return cold; }
  void render(GfxRenderer& renderer, int, int, int) {
    if (renderer.mode == GfxRenderer::BW) return;
    if (renderer.mode == GfxRenderer::GRAYSCALE_LSB) renderer.textDrawn[0] = true;
    if (renderer.mode == GfxRenderer::GRAYSCALE_MSB || renderer.paired) renderer.textDrawn[1] = true;
  }
  void renderImages(GfxRenderer&, int, int, int) {}
  void renderWithImagePlaceholders(GfxRenderer&, int, int, int) {}
};

namespace ReaderUtils {
struct ReaderRefreshScope {};
#include "refresh.inc"
}  // namespace ReaderUtils

struct EpubReaderActivity {
  GfxRenderer renderer;
  bool forcedRefreshPending = false;
  int pagesUntilFullRefresh = 6;
  size_t grayPlaneCapacity = 0;
  std::unique_ptr<uint8_t[]> grayPlanes;
  bool drawClippingHighlights(const Page&, int, int, int) { return false; }
  void renderStatusBar() {}
  void renderContents(std::unique_ptr<Page>, int, int, int, int);
};

struct ImageBlock {
  static void clearRenderFailures() {}
  static void releaseRenderCache() {}
};
inline unsigned long millis() { return 0; }
#define LOG_DBG(...) ((void)0)
#define LOG_ERR(...) ((void)0)
struct {
  unsigned getFreeHeap() const { return 0; }
  unsigned getMaxAllocHeap() const { return 0; }
} ESP;
namespace HalMemory {
inline auto allocatePsram(size_t bytes) { return std::make_unique<uint8_t[]>(bytes); }
}  // namespace HalMemory
template <typename T> auto makeUniqueNoThrow(size_t bytes) { return std::make_unique<T>(bytes); }

// Record application-level presentations. Controller cleaning pulses and optical
// settling require a driver trace and a panel measurement, respectively.
#include "reader.inc"

static void expectPage(EpubReaderActivity& reader, bool images, bool cold, std::vector<Presentation> expected) {
  reader.renderContents(std::make_unique<Page>(Page{images, cold}), 0, 0, 0, 0);
  assert(reader.renderer.presentations == expected);
}

int main() {
  constexpr auto gray = Presentation::Gray;
  constexpr auto bw = Presentation::Monochrome;
  const std::array<bool, 2> bothPlanes{true, true};
  for (bool strips : {false, true}) {
    const GrayscaleCapabilities combined{GrayscaleEncoding::OverlayMasks, GrayscaleBase::Combined, strips};
    EpubReaderActivity reader;
    reader.renderer.overlay = combined;
    expectPage(reader, false, false, {gray});
    assert(reader.renderer.textDrawn == bothPlanes);

    EpubReaderActivity rejected;
    rejected.renderer.overlay = combined;
    rejected.renderer.allowGraySession = false;
    expectPage(rejected, false, false, {bw});
  }

  EpubReaderActivity separateText;
  separateText.renderer.overlay = {GrayscaleEncoding::OverlayMasks, GrayscaleBase::Separate, true, true};
  expectPage(separateText, false, false, {bw, gray});
  assert(separateText.renderer.textDrawn == bothPlanes);

  EpubReaderActivity outOfMemory;
  outOfMemory.renderer.overlay = {GrayscaleEncoding::OverlayMasks, GrayscaleBase::Combined};
  outOfMemory.renderer.allowBwStorage = false;
  expectPage(outOfMemory, false, false, {bw});

  for (bool aa : {false, true}) {
    for (bool cold : {false, true}) {
      SETTINGS.textAntiAliasing = aa;
      display.controller = HalDisplay::Controller::UC8279;
      EpubReaderActivity separate;
      separate.renderer.absolute = {GrayscaleEncoding::AbsolutePlanes, GrayscaleBase::Separate};
      expectPage(separate, true, cold, {bw, gray});
      assert(separate.renderer.absoluteTextAa == aa && separate.renderer.textDrawn == bothPlanes);

      display.controller = HalDisplay::Controller::SSD1677;
      BoardConfig::picco = true;
      EpubReaderActivity combined;
      combined.renderer.absolute = {GrayscaleEncoding::AbsolutePlanes, GrayscaleBase::Combined};
      expectPage(combined, true, cold, {gray});
      assert(combined.renderer.absoluteTextAa == aa && combined.renderer.textDrawn == bothPlanes);
      BoardConfig::picco = false;
    }
  }

  SETTINGS.textAntiAliasing = true;
  EpubReaderActivity unsupported;
  expectPage(unsupported, false, false, {bw});

  SETTINGS.textAntiAliasing = false;
  EpubReaderActivity monochrome;
  expectPage(monochrome, false, false, {bw});
}
