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

void WqyEpf2Font::end() {
  if (_file) _file.close();
  _ready = false;
  _legacyFixedSize = false;
  _sparseCount = 0;
  _path[0] = 0;
  for (uint16_t i = 0; i < BITMAP_CACHE_SIZE; ++i) _bitmapCache[i].valid = false;
  for (uint8_t i = 0; i < SIZE_CACHE_COUNT; ++i) {
    _sparseValidBySize[i] = false;
    _sparseCountBySize[i] = 0;
    _cachedBlockBySize[i] = 0xFFFF;
    _cachedCountBySize[i] = 0;
  }
}

bool WqyEpf2Font::begin(const char *path, uint8_t requestedSize) {
  if (!path || strlen(path) >= sizeof(_path)) {
    Serial.println("[WQY EPF2] invalid font path");
    return false;
  }
  const bool samePath = _path[0] && strcmp(_path, path) == 0;
  const bool reuseOpenFile = samePath && (bool)_file;
  _ready = false;
  _legacyFixedSize = false;
  _sparseCount = 0;
  _fileBaseOffset = 0;
  _selectedSize = requestedSize;
  if (!samePath) {
    _legacyFallbackWarnMask = 0;
    _bitmapCacheClock = 0;
    for (uint16_t i = 0; i < BITMAP_CACHE_SIZE; ++i) _bitmapCache[i].valid = false;
    for (uint8_t i = 0; i < SIZE_CACHE_COUNT; ++i) {
      _sparseValidBySize[i] = false;
      _sparseCountBySize[i] = 0;
      _cachedBlockBySize[i] = 0xFFFF;
      _cachedCountBySize[i] = 0;
    }
  }
  strncpy(_path, path, sizeof(_path) - 1);
  _path[sizeof(_path) - 1] = 0;
  // Reuse the same SD File handle when selecting another EPF2M size.
  if (!reuseOpenFile) {
    if (_file) _file.close();
    _file = SD.open(path, FILE_READ);
  }
  if (!_file) { Serial.printf("[WQY EPF2] missing: %s\n", path); return false; }

  uint8_t magic[5] = {};
  if (_file.size() < HEADER_SIZE || !_file.seek(0) || _file.read(magic, 5) != 5) {
    Serial.println("[WQY EPF2] header read failed"); _file.close(); return false;
  }
  uint32_t count = BASE_GLYPH_COUNT;
  uint16_t entrySize = ENTRY_SIZE;
  bool legacySingleSize = false;
  if (memcmp(magic, "E2MF", 4) == 0) {
    // EPF2M v1 container header: 16-byte E2MF header + 16-byte size entries.
    uint8_t mh[16];
    if (!_file.seek(0) || _file.read(mh, sizeof(mh)) != sizeof(mh) ||
        le16(mh + 4) != 1 || le16(mh + 6) != 16) {
      Serial.println("[WQY EPF2M] invalid container header"); _file.close(); return false;
    }
    const uint16_t sizeCount = le16(mh + 8);
    const uint16_t dirEntrySize = le16(mh + 10);
    const uint32_t dirOffset = le32(mh + 12);
    if (!sizeCount || dirEntrySize != 16 || dirOffset != 16 ||
        dirOffset + (uint32_t)sizeCount * dirEntrySize > _file.size()) {
      Serial.println("[WQY EPF2M] invalid directory"); _file.close(); return false;
    }
    bool found = false;
    uint16_t availableWidths[16] = {};
    uint16_t availableHeights[16] = {};
    uint8_t availableCount = 0;
    for (uint16_t i = 0; i < sizeCount; ++i) {
      uint8_t d[16], eh[32];
      if (!_file.seek(dirOffset + (uint32_t)i * dirEntrySize) ||
          _file.read(d, sizeof(d)) != sizeof(d)) {
        _file.close(); return false;
      }
      // EPF2M v1 directory entry is <size_px, flags, offset, length, glyph_count>.
      // The second 16-bit field is flags (zero), NOT a font height.
      const uint16_t fw = le16(d);
      const uint16_t flags = le16(d + 2);
      const uint16_t fh = fw;  // EPF2M v1 stores square font size once.
      if (availableCount < 16) {
        availableWidths[availableCount] = fw;
        availableHeights[availableCount] = fh;
        ++availableCount;
      }
      const uint32_t off = le32(d + 4), len = le32(d + 8);
      const uint32_t glyphCount = le32(d + 12);
      if (flags != 0 || fw < 12 || fw > 16) {
        Serial.println("[WQY EPF2M] invalid size directory entry");
        _file.close(); return false;
      }
      if (fw != requestedSize || fh != requestedSize) continue;
      if (glyphCount < BASE_GLYPH_COUNT || glyphCount > MAX_GLYPH_COUNT ||
          off < dirOffset + (uint32_t)sizeCount * dirEntrySize ||
          len < HEADER_SIZE + glyphCount * ENTRY_SIZE ||
          off > _file.size() || len > _file.size() - off ||
          !_file.seek(off) || _file.read(eh, sizeof(eh)) != sizeof(eh) ||
          memcmp(eh, "EPF2", 4) != 0 || le16(eh + 4) != 1 ||
          le16(eh + 6) != HEADER_SIZE || le32(eh + 8) != 0 ||
          le32(eh + 12) != glyphCount || le32(eh + 16) != HEADER_SIZE ||
          le16(eh + 24) != ENTRY_SIZE || le16(eh + 26) != fw ||
          le16(eh + 28) != fh || le16(eh + 30) != 0) {
        Serial.println("[WQY EPF2M] selected section invalid"); _file.close(); return false;
      }
      _fileBaseOffset = off;
      _sectionEnd = off + len;
      _indexOffset = off + le32(eh + 16);
      _dataOffset = off + le32(eh + 20);
      _fontWidth = fw; _fontHeight = fh; count = glyphCount;
      entrySize = le16(eh + 24);
      if (_indexOffset != off + HEADER_SIZE ||
          _dataOffset != _indexOffset + glyphCount * ENTRY_SIZE ||
          _dataOffset > _sectionEnd) {
        Serial.println("[WQY EPF2M] embedded offsets invalid"); _file.close(); return false;
      }
      found = true;
      break;
    }
    if (!found) {
      Serial.printf("[WQY EPF2M] size %u not found; available=", requestedSize);
      for (uint8_t i = 0; i < availableCount; ++i)
        Serial.printf("%s%ux%u", i ? "," : "", availableWidths[i], availableHeights[i]);
      Serial.println();
      _file.close(); return false;
    }
  } else if (memcmp(magic, "EPF2", 4) == 0) {
    legacySingleSize = true;
    uint8_t eh[32];
    if (!_file.seek(0) || _file.read(eh, 32) != 32) { _file.close(); return false; }
    _fontWidth = le16(eh + 26); _fontHeight = le16(eh + 28);
    if (_fontWidth != requestedSize || _fontHeight != requestedSize) {
      Serial.printf("[WQY EPF2] legacy font is %ux%u, requested %u\n",
                    _fontWidth, _fontHeight, requestedSize);
      _file.close(); return false;
    }
    count = le32(eh + 12); entrySize = le16(eh + 24);
    _indexOffset = le32(eh + 16); _dataOffset = le32(eh + 20);
    _sectionEnd = _file.size();
  } else {
    Serial.println("[WQY EPF2] unknown magic"); _file.close(); return false;
  }

  if (count < BASE_GLYPH_COUNT || count > MAX_GLYPH_COUNT || entrySize != ENTRY_SIZE ||
      !_fontWidth || !_fontHeight || _fontWidth > 24 || _fontHeight > 24 ||
      _indexOffset < _fileBaseOffset ||
      _dataOffset != _indexOffset + count * ENTRY_SIZE ||
      _dataOffset > _sectionEnd) {
    Serial.println("[WQY EPF2] unsupported/corrupt header"); _file.close(); return false;
  }

  _legacyFixedSize = legacySingleSize;
  _glyphCount = (uint16_t)count;

  // Cache sparse index checkpoints independently for each font size.
  // A size switch still validates and selects its own EPF2M section, but avoids
  // rereading all 6,763 index entries when that size was already initialized.
  const int8_t sizeSlot = (requestedSize >= 12 && requestedSize <= 16)
                            ? (int8_t)(requestedSize - 12) : -1;
  const bool sparseWasCached = samePath && sizeSlot >= 0 &&
                               _sparseValidBySize[(uint8_t)sizeSlot];
  if (sparseWasCached) {
    _sparseCount = _sparseCountBySize[(uint8_t)sizeSlot];
    memcpy(_sparse, _sparseBySize[(uint8_t)sizeSlot],
           (size_t)_sparseCount * sizeof(SparseEntry));
  } else {
    // Sparse index: one checkpoint for every 32 glyphs; no full index in RAM.
    if (!_file.seek(_indexOffset)) { _file.close(); return false; }
    constexpr uint16_t ENTRIES_PER_READ = 16;
    uint8_t raw[ENTRY_SIZE * ENTRIES_PER_READ];
    uint16_t parsed = 0;
    while (parsed < _glyphCount) {
      const uint16_t batchCount = min((uint16_t)ENTRIES_PER_READ,
                                      (uint16_t)(_glyphCount - parsed));
      const size_t batchBytes = (size_t)batchCount * ENTRY_SIZE;
      if (_file.read(raw, batchBytes) != batchBytes) {
        Serial.println("[WQY EPF2] truncated index"); _file.close(); return false;
      }
      for (uint16_t k = 0; k < batchCount; ++k) {
        const uint16_t entryIndex = parsed + k;
        if ((entryIndex % BLOCK_SIZE) == 0) {
          if (_sparseCount >= MAX_BLOCKS) { _file.close(); return false; }
          _sparse[_sparseCount++] = { le32(raw + (size_t)k * ENTRY_SIZE), entryIndex };
        }
      }
      parsed += batchCount;
    }
    if (sizeSlot >= 0) {
      const uint8_t slot = (uint8_t)sizeSlot;
      memcpy(_sparseBySize[slot], _sparse, (size_t)_sparseCount * sizeof(SparseEntry));
      _sparseCountBySize[slot] = _sparseCount;
      _sparseValidBySize[slot] = true;
    }
  }
  _ready = true;
  if (!reuseOpenFile || !sparseWasCached) {
    Serial.printf("[WQY EPF2] ready: %u glyphs, %u sparse points, font=%ux%u, cache=%u slots\n",
                    (unsigned)_glyphCount, (unsigned)_sparseCount,
                    (unsigned)_fontWidth, (unsigned)_fontHeight, (unsigned)BITMAP_CACHE_SIZE);
  }
  return true;
}

bool WqyEpf2Font::setSize(uint8_t requestedSize) {
  if (requestedSize == _selectedSize && _ready) return true;
  if (!_path[0]) return false;
  // A legacy EPF2 file contains exactly one physical size. Do not reopen it
  // for every 12/14px UI draw: keep its 16px reader glyphs ready and let the
  // caller use the built-in U8g2 fallback for unsupported sizes.
  if (_ready && _legacyFixedSize &&
      (requestedSize != _fontWidth || requestedSize != _fontHeight)) {
    const uint8_t warningBit = (requestedSize >= 12 && requestedSize <= 16)
        ? (uint8_t)(1U << (requestedSize - 12)) : 0x80;
    if (!(_legacyFallbackWarnMask & warningBit)) {
      Serial.printf("[WQY EPF2] legacy %ux%u font retained; %upx uses U8g2 fallback\n",
                    _fontWidth, _fontHeight, requestedSize);
      _legacyFallbackWarnMask |= warningBit;
    }
    return false;
  }
  return begin(_path, requestedSize);
}

bool WqyEpf2Font::loadBlock(uint16_t block) {
  if (_selectedSize < 12 || _selectedSize > 16) return false;
  const uint8_t slot = (uint8_t)(_selectedSize - 12);
  if (block == _cachedBlockBySize[slot]) return true;
  if (block >= _sparseCount) return false;
  const uint16_t first = _sparse[block].firstIndex;
  const uint16_t count = min((uint16_t)BLOCK_SIZE, (uint16_t)(_glyphCount - first));
  uint8_t raw[ENTRY_SIZE * BLOCK_SIZE];
  const size_t blockBytes = (size_t)count * ENTRY_SIZE;
  const uint32_t ioStarted = micros();
  const bool ioOk = _file.seek(_indexOffset + (uint32_t)first * ENTRY_SIZE) &&
                    _file.read(raw, blockBytes) == blockBytes;
  _timingSdReadUs += (uint32_t)(micros() - ioStarted);
  if (!ioOk) return false;
  for (uint16_t i = 0; i < count; ++i) {
    const uint8_t *entry = raw + (size_t)i * ENTRY_SIZE;
    GlyphEntry &g = _blockBySize[slot][i];
    g.codepoint = le32(entry);
    g.offset = _fileBaseOffset + le32(entry + 4);
    g.length = le32(entry + 8);
    g.width = le16(entry + 12);
    g.height = le16(entry + 14);
    g.advance = (int16_t)le16(entry + 16);
    g.bx = (int16_t)le16(entry + 18);
    g.by = (int16_t)le16(entry + 20);
    if (g.width == 0 || g.height == 0 || g.width > 24 || g.height > 24 ||
        g.length != ((g.width + 7) / 8) * g.height ||
        g.offset < _dataOffset || g.offset + g.length > _sectionEnd || g.length > 72) return false;
  }
  _cachedBlockBySize[slot] = block;
  _cachedCountBySize[slot] = (uint8_t)count;
  return true;
}

bool WqyEpf2Font::findGlyph(uint32_t cp, GlyphEntry &glyph) {
  if (!_ready || !_sparseCount || cp < _sparse[0].codepoint ||
      _selectedSize < 12 || _selectedSize > 16) return false;
  const uint8_t slot = (uint8_t)(_selectedSize - 12);
  const uint32_t lookupStarted = micros();
  const uint32_t sdBefore = _timingSdReadUs;
  uint16_t lo = 0, hi = _sparseCount;
  while (lo + 1 < hi) {
    uint16_t mid = lo + (hi - lo) / 2;
    if (_sparse[mid].codepoint <= cp) lo = mid;
    else hi = mid;
  }
  if (!loadBlock(lo)) {
    const uint32_t elapsed = (uint32_t)(micros() - lookupStarted);
    const uint32_t sdElapsed = _timingSdReadUs - sdBefore;
    _timingGlyphLookupUs += elapsed > sdElapsed ? elapsed - sdElapsed : 0;
    return false;
  }
  GlyphEntry *activeBlock = _blockBySize[slot];
  const uint8_t activeCount = _cachedCountBySize[slot];
  uint16_t left = 0, right = activeCount;
  while (left < right) {
    uint16_t mid = left + (right - left) / 2;
    if (activeBlock[mid].codepoint < cp) left = mid + 1;
    else right = mid;
  }
  const uint32_t elapsed = (uint32_t)(micros() - lookupStarted);
  const uint32_t sdElapsed = _timingSdReadUs - sdBefore;
  _timingGlyphLookupUs += elapsed > sdElapsed ? elapsed - sdElapsed : 0;
  if (left >= activeCount || activeBlock[left].codepoint != cp) return false;
  glyph = activeBlock[left];
  return true;
}

bool WqyEpf2Font::drawGlyph(DisplayAdapter &display, const GlyphEntry &g,
                            int16_t cursorX, int16_t baseline) {
  if (g.length > 72) return false;
  const uint8_t *bits = nullptr;
  uint8_t localBits[72];
  BitmapCacheEntry *cacheSlot = nullptr;
  BitmapCacheEntry *oldestSlot = &_bitmapCache[0];
  for (uint16_t i = 0; i < BITMAP_CACHE_SIZE; ++i) {
    BitmapCacheEntry &entry = _bitmapCache[i];
    if (entry.valid && entry.codepoint == g.codepoint &&
        entry.fontWidth == _fontWidth && entry.fontHeight == _fontHeight &&
        entry.fontSize == _selectedSize) {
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
    const uint32_t ioStarted = micros();
    const bool ioOk = _file.seek(g.offset) && _file.read(localBits, g.length) == g.length;
    _timingSdReadUs += (uint32_t)(micros() - ioStarted);
    if (!ioOk) return false;
    if (!cacheSlot) cacheSlot = oldestSlot;
    cacheSlot->codepoint = g.codepoint;
    cacheSlot->fontWidth = _fontWidth;
    cacheSlot->fontHeight = _fontHeight;
    cacheSlot->fontSize = _selectedSize;
    cacheSlot->length = (uint8_t)g.length;
    cacheSlot->lastUse = _bitmapCacheClock;
    memcpy(cacheSlot->bits, localBits, g.length);
    cacheSlot->valid = true;
    bits = cacheSlot->bits;
  }
  const uint32_t pixelDrawStarted = micros();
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
  _timingPixelDrawUs += (uint32_t)(micros() - pixelDrawStarted);
  return true;
}

void WqyEpf2Font::resetTimingStats() {
  _timingSdReadUs = 0;
  _timingGlyphLookupUs = 0;
  _timingPixelDrawUs = 0;
}

WqyEpf2Font::TimingStats WqyEpf2Font::timingStats() const {
  TimingStats stats;
  stats.sdReadUs = _timingSdReadUs;
  stats.glyphLookupUs = _timingGlyphLookupUs;
  stats.pixelDrawUs = _timingPixelDrawUs;
  return stats;
}

int WqyEpf2Font::measureUtf8(U8G2_FOR_ADAFRUIT_GFX &fallback, const char *text) {
  if (!text) return 0;
  const uint8_t *p = (const uint8_t *)text;
  int width = 0;
  while (*p) {
    uint8_t bytes = 1;
    const int32_t cp = decodeUtf8(p, bytes);
    // WQY GB2312 CJK glyphs and full-width punctuation use a fixed em advance.
    // Avoid a random SD index-block lookup for every Chinese character while
    // measuring wrapped lines during background book indexing.
    const bool fullWidth =
      (cp >= 0x3000 && cp <= 0x303F) ||
      (cp >= 0x3400 && cp <= 0x9FFF) ||
      (cp >= 0xF900 && cp <= 0xFAFF) ||
      (cp >= 0xFF01 && cp <= 0xFF60);
    if (cp >= 0 && fullWidth) {
      width += _fontWidth;
      p += bytes;
      continue;
    }
    GlyphEntry glyph;
    if (cp >= 0 && findGlyph((uint32_t)cp, glyph)) {
      width += glyph.advance;
    } else {
      char fallbackText[5] = { 0, 0, 0, 0, 0 };
      for (uint8_t i = 0; i < bytes && i < 4; ++i) fallbackText[i] = (char)p[i];
      const int fallbackWidth = fallback.getUTF8Width(fallbackText);
      width += fallbackWidth > 0 ? fallbackWidth : ((cp >= 0 && cp < 0x80) ? 8 : 16);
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
    GlyphEntry glyph;
    if (cp >= 0 && findGlyph((uint32_t)cp, glyph)) {
      if (!drawGlyph(display, glyph, cursor, baseline)) {
        Serial.printf("[WQY EPF2] bitmap read failed U+%04lX\n", (unsigned long)cp);
        cursor += glyph.advance;
      } else cursor += glyph.advance;
    } else {
      // Printable ASCII and GB2312 Chinese use WQY EPF2; other Unicode falls back to U8g2.
      char fallbackText[5] = { 0, 0, 0, 0, 0 };
      for (uint8_t i = 0; i < bytes && i < 4; ++i) fallbackText[i] = (char)p[i];
      fallback.setCursor(cursor, baseline);
      fallback.print(fallbackText);
      int16_t fallbackWidth = fallback.getUTF8Width(fallbackText);
      cursor += (fallbackWidth > 0) ? fallbackWidth : ((cp >= 0 && cp < 0x80) ? 8 : 16);
    }
    p += bytes;
  }
  return cursor;
}
