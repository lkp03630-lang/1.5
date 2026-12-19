#pragma once
#include <Arduino.h>
#include <SD.h>
#include <U8g2_for_Adafruit_GFX.h>
#include "DisplayAdapter.h"

class WqyEpf2Font {
public:
  struct TimingStats { uint32_t sdReadUs = 0; uint32_t glyphLookupUs = 0; uint32_t pixelDrawUs = 0; };
  bool begin(const char *path = "/fonts/WQY_GB2312_MultiSize.epf", uint8_t requestedSize = 16);
  void end();
  bool setSize(uint8_t requestedSize);
  void resetTimingStats();
  TimingStats timingStats() const;
  uint8_t size() const { return _selectedSize; }
  bool ready() const { return _ready; }
  int drawUtf8(DisplayAdapter &display, U8G2_FOR_ADAFRUIT_GFX &fallback,
               const char *text, int16_t x, int16_t baseline);
  int measureUtf8(U8G2_FOR_ADAFRUIT_GFX &fallback, const char *text);

private:
  static constexpr uint32_t HEADER_SIZE = 32;
  static constexpr uint32_t ENTRY_SIZE = 24;
  static constexpr uint32_t BASE_GLYPH_COUNT = 6763;
  static constexpr uint32_t MAX_GLYPH_COUNT = 6858;
  static constexpr uint8_t BLOCK_SIZE = 32;
  static constexpr uint16_t MAX_BLOCKS = (MAX_GLYPH_COUNT + BLOCK_SIZE - 1) / BLOCK_SIZE;

  struct SparseEntry { uint32_t codepoint; uint16_t firstIndex; };
  struct GlyphEntry {
    uint32_t codepoint, offset, length;
    uint16_t width, height;
    int16_t advance, bx, by;
  };
  // 512-entry glyph bitmap cache. The size fields are part of the key so
  // a future multi-size EPF2 container cannot mix bitmaps from different sizes.
  static constexpr uint16_t BITMAP_CACHE_SIZE = 512;
  struct BitmapCacheEntry {
    uint32_t codepoint;
    uint32_t lastUse;
    uint8_t fontWidth, fontHeight, fontSize;
    uint8_t length;
    bool valid;
    uint8_t bits[72];
  };

  File _file;
  bool _ready = false;
  bool _legacyFixedSize = false;
  uint8_t _legacyFallbackWarnMask = 0;
  uint32_t _indexOffset = 0, _dataOffset = 0, _fileBaseOffset = 0, _sectionEnd = 0;
  SparseEntry _sparse[MAX_BLOCKS];
  // Keep the sparse checkpoints for each supported size (12–16px).
  // Switching UI sizes then avoids rescanning the 6,858-entry SD index.
  static constexpr uint8_t SIZE_CACHE_COUNT = 5;
  SparseEntry _sparseBySize[SIZE_CACHE_COUNT][MAX_BLOCKS];
  uint16_t _sparseCountBySize[SIZE_CACHE_COUNT] = {};
  bool _sparseValidBySize[SIZE_CACHE_COUNT] = {};
  uint16_t _sparseCount = 0;
  uint16_t _glyphCount = BASE_GLYPH_COUNT;
  GlyphEntry _blockBySize[SIZE_CACHE_COUNT][BLOCK_SIZE];
  uint16_t _cachedBlockBySize[SIZE_CACHE_COUNT] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
  uint8_t _cachedCountBySize[SIZE_CACHE_COUNT] = {};
  uint32_t _timingSdReadUs = 0, _timingGlyphLookupUs = 0, _timingPixelDrawUs = 0;
  BitmapCacheEntry _bitmapCache[BITMAP_CACHE_SIZE] = {};
  uint32_t _bitmapCacheClock = 0;
  uint16_t _fontWidth = 16, _fontHeight = 16;
  uint8_t _selectedSize = 16;
  char _path[96] = {0};

  bool loadBlock(uint16_t block);
  bool findGlyph(uint32_t codepoint, GlyphEntry &glyph);
  static uint16_t le16(const uint8_t *p);
  static uint32_t le32(const uint8_t *p);
  static int32_t decodeUtf8(const uint8_t *s, uint8_t &bytes);
  bool drawGlyph(DisplayAdapter &display, const GlyphEntry &glyph,
                 int16_t cursorX, int16_t baseline);
};

extern WqyEpf2Font wqyEpf2;
