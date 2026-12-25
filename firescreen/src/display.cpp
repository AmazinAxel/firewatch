#include "display.h"

#include <GxEPD2_BW.h>
#include <LittleFS.h>
#include <SPI.h>

#include "config.h"
#include "render.h"

namespace display {
namespace {

constexpr size_t FRAME_BYTES = SCREEN_W / 8 * SCREEN_H;
constexpr const char* FRAME_FILE = "/frame.rle";

GxEPD2_750_T7 epd(PIN_EPD_CS, PIN_EPD_DC, PIN_EPD_RST, PIN_EPD_BUSY);
GFXcanvas1 gfx(SCREEN_W, SCREEN_H);
bool sHasContent = false;

// --- BUSY line as an event ---------------------------------------------------
// The panel holds BUSY low while it works (a full refresh is seconds) and
// GxEPD2 waits on it by sampling the pin every 1 ms. Its busy callback is
// called on every turn of that wait, so we make the callback sleep until
// BUSY's rising edge (GPIO interrupt) instead: the driver's own loop then
// turns about once per panel operation. GxEPD2 re-reads the pin and keeps
// its 10 s timeout after each call, so a missed edge can only cost one
// kBusySliceMs nap, never a hang.
constexpr uint32_t kBusySliceMs = 500;
SemaphoreHandle_t sPanelIdle = nullptr;

void ARDUINO_ISR_ATTR onPanelIdle() {
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(sPanelIdle, &woken);
  if (woken) portYIELD_FROM_ISR();
}

void waitForPanelIdle(const void*) {
  // An edge between GxEPD2's pin read and this call has already given the
  // semaphore, so this returns at once; a stale give from an earlier
  // operation only costs one extra pin read in the driver.
  xSemaphoreTake(sPanelIdle, pdMS_TO_TICKS(kBusySliceMs));
}

void armBusyEvent() {
  if (!sPanelIdle) sPanelIdle = xSemaphoreCreateBinary();
  if (!sPanelIdle) return;  // keep the driver's own 1 ms polling
  attachInterrupt(PIN_EPD_BUSY, onPanelIdle, RISING);
  epd.setBusyCallback(waitForPanelIdle);
}

// --- frame persistence -----------------------------------------------------
// Each 100-byte row is XORed with the row above (so repeated rows, vertical
// strokes and the white background all become 0x00), then coded as tokens:
//   0x80|n  -> n+1 zero bytes          (n = 0..127)
//   n       -> n+1 literal bytes follow (n = 0..127)
// Typical dashboards store as 6-9 KB (the plain [count][value] RLE this
// replaced took 15-22 KB), i.e. two LittleFS blocks erased per wake
// instead of four to six. Files start with FRAME_MAGIC; anything else
// (including the old format) fails to load and forces one full refresh.

constexpr size_t ROW_BYTES = SCREEN_W / 8;
constexpr uint8_t FRAME_MAGIC[4] = {'F', 'R', 'M', '2'};

// Byte i of the row-delta image.
inline uint8_t delta(const uint8_t* buf, size_t i) {
  return i < ROW_BYTES ? buf[i] : buf[i] ^ buf[i - ROW_BYTES];
}

bool saveFrame(const uint8_t* buf) {
  File f = LittleFS.open("/frame.tmp", "w");
  // On any failure drop the saved frame: a stale one would make the next
  // partial refresh diff against the wrong image; none forces a full one.
  if (!f) {
    LittleFS.remove(FRAME_FILE);
    return false;
  }
  uint8_t out[512];
  memcpy(out, FRAME_MAGIC, sizeof(FRAME_MAGIC));
  size_t o = sizeof(FRAME_MAGIC);
  bool ok = true;
  size_t i = 0;
  while (i < FRAME_BYTES) {
    size_t j = i;
    if (delta(buf, i) == 0) {
      while (j < FRAME_BYTES && j - i < 128 && delta(buf, j) == 0) ++j;
      out[o++] = static_cast<uint8_t>(0x80 | (j - i - 1));
    } else {
      // Literal up to the next run of >= 2 zeros (a lone zero is cheaper
      // inline than as its own token).
      while (j < FRAME_BYTES && j - i < 128 &&
             !(delta(buf, j) == 0 && j + 1 < FRAME_BYTES &&
               delta(buf, j + 1) == 0))
        ++j;
      out[o++] = static_cast<uint8_t>(j - i - 1);
      for (size_t k = i; k < j; ++k) out[o++] = delta(buf, k);
    }
    i = j;
    if (o > sizeof(out) - 129) {  // room for the next token + 128 literals
      ok &= f.write(out, o) == o;
      o = 0;
    }
  }
  if (o) ok &= f.write(out, o) == o;
  f.close();
  // lfs_rename replaces an existing target atomically, so no remove first:
  // one metadata commit less, and a power cut leaves the old or new frame.
  if (ok && LittleFS.rename("/frame.tmp", FRAME_FILE)) return true;
  LittleFS.remove(FRAME_FILE);
  return false;
}

bool loadFrame(uint8_t* buf) {
  File f = LittleFS.open(FRAME_FILE, "r");
  if (!f) return false;
  uint8_t chunk[512];
  bool ok = f.read(chunk, sizeof(FRAME_MAGIC)) ==
                static_cast<int>(sizeof(FRAME_MAGIC)) &&
            memcmp(chunk, FRAME_MAGIC, sizeof(FRAME_MAGIC)) == 0;
  size_t pos = 0;
  size_t literal = 0;  // literal bytes still to copy from the stream
  int n;
  while (ok && (n = f.read(chunk, sizeof(chunk))) > 0) {
    for (int i = 0; i < n && ok; ++i) {
      uint8_t b = chunk[i];
      if (literal) {
        ok = pos < FRAME_BYTES;
        if (ok) buf[pos++] = b;
        --literal;
      } else if (b & 0x80) {
        size_t run = (b & 0x7f) + 1u;
        ok = pos + run <= FRAME_BYTES;
        if (ok) memset(buf + pos, 0, run);
        pos += run;
      } else {
        literal = b + 1u;
      }
    }
  }
  f.close();
  if (!ok || literal || pos != FRAME_BYTES) return false;
  for (size_t i = ROW_BYTES; i < FRAME_BYTES; ++i) buf[i] ^= buf[i - ROW_BYTES];
  return true;
}

// Write `buf` into both controller planes so the next partial refresh diffs
// against the frame that is actually on the glass. The UC8179 keeps OLD data
// in register 0x10 and NEW in 0x13; writeImageToPrevious is the only call
// that touches 0x10 (the generic writeImageAgain would write 0x13 twice and
// leave 0x10 as post-reset garbage -> full-screen noise on partial refresh).
void restoreControllerBuffers(const uint8_t* buf) {
  epd.writeImageToPrevious(buf, 0, 0, SCREEN_W, SCREEN_H);
  epd.writeImage(buf, 0, 0, SCREEN_W, SCREEN_H);
}

}  // namespace

bool begin() {
  SPI.begin(PIN_EPD_SCK, -1, PIN_EPD_MOSI, PIN_EPD_CS);
  LittleFS.begin(true);

  bool restored = loadFrame(gfx.getBuffer());
  epd.init(0, !restored /*initial*/, 10 /*reset ms, driver default*/, false);
  armBusyEvent();  // after init(), which sets the BUSY pin's mode
  if (restored) {
    restoreControllerBuffers(gfx.getBuffer());
    sHasContent = true;
  } else {
    gfx.fillScreen(1);  // white
  }
  return restored;
}

GFXcanvas1& canvas() { return gfx; }

bool hasContent() { return sHasContent; }

// After a refresh the controller copies NEW->OLD itself (N2OCP, set by
// GxEPD2's init), so OLD always matches the glass. NEW is never rewritten
// after a refresh: every refresh below is preceded by writing the full frame
// to NEW (begin() for the spinner, push() for itself), and hibernate() loses
// both planes anyway. GxEPD2_750_T7::writeImageAgain is empty for the same
// reason.

void showSpinner() {
  if (!sHasContent) return;
  render::drawSpinnerBox(gfx);
  // GxEPD2 rounds the window's x down to a byte boundary but does not round
  // x+w up, so widen the window to whole bytes ourselves; otherwise the
  // box's rightmost columns (616..617) never reach the panel.
  constexpr int16_t bx = CROSS_X - SPINNER_BOX / 2;
  constexpr int16_t by = CROSS_Y - SPINNER_BOX / 2;
  constexpr int16_t wx = bx & ~7;
  constexpr int16_t ww = ((bx + SPINNER_BOX + 7) & ~7) - wx;
  epd.writeImagePart(gfx.getBuffer(), wx, by, SCREEN_W, SCREEN_H, wx, by, ww,
                     SPINNER_BOX);
  epd.refresh(wx, by, ww, SPINNER_BOX);
}

void push(bool full) {
  epd.writeImage(gfx.getBuffer(), 0, 0, SCREEN_W, SCREEN_H);
  epd.refresh(!full /*partial_update_mode*/);
  sHasContent = true;
}

void finish() {
  saveFrame(gfx.getBuffer());
  epd.hibernate();
}

}  // namespace display
