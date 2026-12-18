#include "WqyEpf2Font.h"

WqyEpf2Font wqyEpf2;

uint16_t WqyEpf2Font::le16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
uint32_t WqyEpf2Font::le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int32_t WqyEpf2Font::decodeUtf8(const uint8_t *s, uint8_t &bytes) {
  bytes = 1;
  if (!s || s[0] == 0) return -1;
  if (s[0] < 0x80) return s[0];

  // Check each continuation byte only after confirming the preceding byte
  // exists. This keeps truncated UTF-8 at the end of a C string in bounds.
  if (s[0] >= 0xC2 && s[0] <= 0xDF) {
    if (s[1] == 0 || (s[1] & 0xC0) != 0x80) return -1;
    bytes = 2;
    return ((s[0] & 0x1F) << 6) | (s[1] & 0x3F);
  }
  if (s[0] >= 0xE0 && s[0] <= 0xEF) {
    if (s[1] == 0 || (s[1] & 0xC0) != 0x80 ||
        s[2] == 0 || (s[2] & 0xC0) != 0x80) return -1;
    const uint32_t cp = ((uint32_t)(s[0] & 0x0F) << 12) |
                        ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
    if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return -1;
    bytes = 3;
    return (int32_t)cp;
  }
  if (s[0] >= 0xF0 && s[0] <= 0xF4) {
    if (s[1] == 0 || (s[1] & 0xC0) != 0x80 ||
        s[2] == 0 || (s[2] & 0xC0) != 0x80 ||
        s[3] == 0 || (s[3] & 0xC0) != 0x80) return -1;
    const uint32_t cp = ((uint32_t)(s[0] & 0x07) << 18) |
                        ((uint32_t)(s[1] & 0x3F) << 12) |
                        ((uint32_t)(s[2] & 0x3F) << 6) | (s[3] & 0x3F);
    if (cp < 0x10000 || cp > 0x10FFFF) return -1;
    bytes = 4;
    return (int32_t)cp;
  }
  return -1;
}

bool WqyEpf2Font::begin(const char *path) {
  _ready = false;
  _sparseCount = 0;
  _cachedBlock = 0xFFFF;
  _bitmapCacheClock = 0;
  for (uint16_t i = 0; i < BITMAP_CACHE_SIZE; ++i) _bitmapCache[i].valid = false;
  if (_file) _file.close();
  _file = SD.open(path, FILE_READ);
  if (!_file) {
    Serial.printf("[WQY EPF2] missing: %s (copy font to SD card)\n", path);
    return false;
  }

  uint8_t h[HEADER_SIZE];
  if (_file.size() < HEADER_SIZE || !_file.seek(0) ||
      _file.read(h, sizeof(h)) != sizeof(h)) {
    Serial.println("[WQY EPF2] header read failed");
    _file.close(); return false;
  }
  const uint32_t count = le32(h + 12);
  _indexOffset = le32(h + 16);
  _dataOffset = le32(h + 20);
  const uint16_t entrySize = le16(h + 24);
  _fontWidth = le16(h + 26);
  _fontHeight = le16(h + 28);
  if (memcmp(h, "EPF2", 4) != 0 || le16(h + 4) != 1 ||
      le16(h + 6) != HEADER_SIZE || count != GLYPH_COUNT ||
      entrySize != ENTRY_SIZE || _fontWidth == 0 || _fontHeight == 0 ||
      _fontWidth > 32 || _fontHeight > 32 ||
      _indexOffset != HEADER_SIZE ||
      _dataOffset != HEADER_SIZE + GLYPH_COUNT * ENTRY_SIZE ||
      _file.size() < _dataOffset) {
    Serial.println("[WQY EPF2] unsupported/corrupt header");
    _file.close(); return false;
  }

  // 单次顺序扫描索引，仅保存每32字一个检查点；不把162KB索引载入RAM。
  if (!_file.seek(_indexOffset)) { _file.close(); return false; }
  // 16条索引一批读取，避免逐条调用 SD 文件接口。
  constexpr uint16_t ENTRIES_PER_READ = 16;
  uint8_t raw[ENTRY_SIZE * ENTRIES_PER_READ];
  uint16_t parsed = 0;
  while (parsed < GLYPH_COUNT) {
    const uint16_t batchCount = min((uint16_t)ENTRIES_PER_READ,
                                    (uint16_t)(GLYPH_COUNT - parsed));
    const size_t batchBytes = (size_t)batchCount * ENTRY_SIZE;
    if (_file.read(raw, batchBytes) != batchBytes) {
      Serial.println("[WQY EPF2] truncated index");
      _file.close(); return false;
    }
    for (uint16_t j = 0; j < batchCount; ++j) {
      const uint16_t i = parsed + j;
      if ((i % BLOCK_SIZE) == 0) {
        if (_sparseCount >= MAX_BLOCKS) { _file.close(); return false; }
        _sparse[_sparseCount++] = { le32(raw + (size_t)j * ENTRY_SIZE), i };
      }
    }
    parsed += batchCount;
  }
  _ready = true;
  Serial.printf("[WQY EPF2] ready: %u glyphs, %u sparse points, font=%ux%u, bitmap cache=%u slots (%u bytes)\n",
                (unsigned)GLYPH_COUNT, (unsigned)_sparseCount,
                (unsigned)_fontWidth, (unsigned)_fontHeight,
                (unsigned)BITMAP_CACHE_SIZE,
                (unsigned)(sizeof(_bitmapCache) + sizeof(_bitmapCacheClock)));
  return true;
}

bool WqyEpf2Font::loadBlock(uint16_t block) {
  if (block == _cachedBlock) return true;
  if (block >= _sparseCount) return false;
  const uint16_t first = _sparse[block].firstIndex;
  const uint16_t count = min((uint16_t)BLOCK_SIZE, (uint16_t)(GLYPH_COUNT - first));
  uint8_t raw[ENTRY_SIZE * BLOCK_SIZE];
  const size_t blockBytes = (size_t)count * ENTRY_SIZE;
  if (!_file.seek(_indexOffset + (uint32_t)first * ENTRY_SIZE) ||
      _file.read(raw, blockBytes) != blockBytes) return false;
  for (uint16_t i = 0; i < count; ++i) {
    const uint8_t *entry = raw + (size_t)i * ENTRY_SIZE;
    GlyphEntry &g = _block[i];
    g.codepoint = le32(entry);
    g.offset = le32(entry + 4);
    g.length = le32(entry + 8);
    g.width = le16(entry + 12);
    g.height = le16(entry + 14);
    g.advance = (int16_t)le16(entry + 16);
    g.bx = (int16_t)le16(entry + 18);
    g.by = (int16_t)le16(entry + 20);
    if (g.width == 0 || g.height == 0 || g.width > 16 || g.height > 16 ||
        g.length != ((g.width + 7) / 8) * g.height ||
        g.offset < _dataOffset || g.offset + g.length > _file.size()) return false;
  }
  _cachedBlock = block;
  _cachedCount = count;
  return true;
}

bool WqyEpf2Font::findGlyph(uint32_t cp, GlyphEntry &glyph) {
  if (!_ready || !_sparseCount || cp < _sparse[0].codepoint) return false;
  uint16_t lo = 0, hi = _sparseCount;
  while (lo + 1 < hi) {
    uint16_t mid = lo + (hi - lo) / 2;
    if (_sparse[mid].codepoint <= cp) lo = mid;
    else hi = mid;
  }
  if (!loadBlock(lo)) return false;
  uint16_t left = 0, right = _cachedCount;
  while (left < right) {
    uint16_t mid = left + (right - left) / 2;
    if (_block[mid].codepoint < cp) left = mid + 1;
    else right = mid;
  }
  if (left >= _cachedCount || _block[left].codepoint != cp) return false;
  glyph = _block[left];
  return true;
}

bool WqyEpf2Font::drawGlyph(DisplayAdapter &display, const GlyphEntry &g,
                            int16_t cursorX, int16_t baseline) {
  if (g.length > 32) return false;
  const uint8_t *bits = nullptr;
  uint8_t localBits[32];
  BitmapCacheEntry *cacheSlot = nullptr;
  BitmapCacheEntry *oldestSlot = &_bitmapCache[0];
  for (uint16_t i = 0; i < BITMAP_CACHE_SIZE; ++i) {
    BitmapCacheEntry &entry = _bitmapCache[i];
    if (entry.valid && entry.codepoint == g.codepoint &&
        entry.fontWidth == _fontWidth && entry.fontHeight == _fontHeight) {
      bits = entry.bits;
      cacheSlot = &entry;
      break;
    }
    if (!entry.valid) {
      if (!cacheSlot) cacheSlot = &entry;
    } else if (entry.lastUse < oldestSlot->lastUse) {
      oldestSlot = &entry;
    }
  }

  // Wrap safely after billions of cache accesses; validity and bitmap data remain intact.
  if (++_bitmapCacheClock == 0) {
    _bitmapCacheClock = 1;
    for (uint16_t i = 0; i < BITMAP_CACHE_SIZE; ++i)
      if (_bitmapCache[i].valid) _bitmapCache[i].lastUse = 0;
  }

  if (bits) {
    cacheSlot->lastUse = _bitmapCacheClock;
  } else {
    if (!_file.seek(g.offset) || _file.read(localBits, g.length) != g.length) return false;
    if (!cacheSlot) cacheSlot = oldestSlot;
    cacheSlot->codepoint = g.codepoint;
    cacheSlot->fontWidth = _fontWidth;
    cacheSlot->fontHeight = _fontHeight;
    cacheSlot->length = (uint8_t)g.length;
    cacheSlot->lastUse = _bitmapCacheClock;
    memcpy(cacheSlot->bits, localBits, g.length);
    cacheSlot->valid = true;
    bits = cacheSlot->bits;
  }
  const uint8_t stride = (g.width + 7) / 8;
  const int16_t left = cursorX + g.bx;
  // EPF2 by is the glyph's baseline-relative vertical offset; include glyph height.
  const int16_t top = baseline - g.height + g.by;
  for (uint16_t y = 0; y < g.height; ++y) {
    uint16_t x = 0;
    while (x < g.width) {
      while (x < g.width &&
             !(bits[y * stride + (x >> 3)] & (0x80 >> (x & 7)))) ++x;
      const uint16_t runStart = x;
      while (x < g.width &&
             (bits[y * stride + (x >> 3)] & (0x80 >> (x & 7)))) ++x;
      if (x > runStart) {
        const int16_t px = left + runStart, py = top + y;
        if (py >= 0 && py < display.height() && px < display.width() && px + (x - runStart) > 0) {
          const int16_t clippedX = max((int16_t)0, px);
          const int16_t clippedRight = min((int16_t)display.width(), (int16_t)(px + (x - runStart)));
          if (clippedRight > clippedX)
            display.drawFastHLine(clippedX, py, clippedRight - clippedX, GxEPD_BLACK);
        }
      }
    }
  }
  return true;
}

int WqyEpf2Font::measureUtf8(U8G2_FOR_ADAFRUIT_GFX &fallback, const char *text) {
  if (!text) return 0;
  const uint8_t *p = (const uint8_t *)text;
  int width = 0;
  while (*p) {
    uint8_t bytes = 1;
    const int32_t cp = decodeUtf8(p, bytes);
    if (cp >= 0 && cp < 0x80) {
      char ascii[2] = { (char)*p, 0 };
      const int glyphWidth = fallback.getUTF8Width(ascii);
      width += glyphWidth > 0 ? glyphWidth : 8;
    } else {
      GlyphEntry glyph;
      if (cp >= 0 && findGlyph((uint32_t)cp, glyph)) {
        width += glyph.advance;
      } else {
        char fallbackText[5] = { 0, 0, 0, 0, 0 };
        for (uint8_t i = 0; i < bytes && i < 4; ++i) fallbackText[i] = (char)p[i];
        const int fallbackWidth = fallback.getUTF8Width(fallbackText);
        width += fallbackWidth > 0 ? fallbackWidth : 16;
      }
    }
    p += bytes;
  }
  return width;
}

int WqyEpf2Font::drawUtf8(DisplayAdapter &display, U8G2_FOR_ADAFRUIT_GFX &fallback,
                          const char *text, int16_t x, int16_t baseline) {
  if (!text) return x;
  const uint8_t *p = (const uint8_t *)text;
  int16_t cursor = x;
  while (*p) {
    uint8_t bytes = 1;
    int32_t cp = decodeUtf8(p, bytes);
    if (cp >= 0 && cp < 0x80) {
      char ascii[2] = { (char)*p, 0 };
      fallback.setCursor(cursor, baseline);
      fallback.print(ascii);
      const int16_t asciiWidth = fallback.getUTF8Width(ascii);
      cursor += (asciiWidth > 0) ? asciiWidth : 8;
    } else {
      GlyphEntry glyph;
      if (cp >= 0 && findGlyph((uint32_t)cp, glyph)) {
        if (!drawGlyph(display, glyph, cursor, baseline)) {
          Serial.printf("[WQY EPF2] bitmap read failed U+%04lX\n", (unsigned long)cp);
          cursor += glyph.advance;
        } else cursor += glyph.advance;
      } else {
        // WQY EPF2 字库只含6763个汉字；中文标点、拉丁扩展符号等交给原 U8g2 字体补齐。
        char fallbackText[5] = { 0, 0, 0, 0, 0 };
        for (uint8_t i = 0; i < bytes && i < 4; ++i) fallbackText[i] = (char)p[i];
        fallback.setCursor(cursor, baseline);
        fallback.print(fallbackText);
        int16_t fallbackWidth = fallback.getUTF8Width(fallbackText);
        cursor += (fallbackWidth > 0) ? fallbackWidth : 16;
      }
    }
    p += bytes;
  }
  return cursor;
}
