#pragma once
#include <Arduino.h>
#include <SD.h>
#include <U8g2_for_Adafruit_GFX.h>
#include "DisplayAdapter.h"

class WqyEpf2Font {
public:
  bool begin(const char *path = "/fonts/U8G2_WQY_GB2312_16px.epf");
  bool ready() const { return _ready; }
  int drawUtf8(DisplayAdapter &display, U8G2_FOR_ADAFRUIT_GFX &fallback,
               const char *text, int16_t x, int16_t baseline);
  int measureUtf8(U8G2_FOR_ADAFRUIT_GFX &fallback, const char *text);

private:
  static constexpr uint32_t HEADER_SIZE = 32;
  static constexpr uint32_t ENTRY_SIZE = 24;
  static constexpr uint32_t GLYPH_COUNT = 6763;
  static constexpr uint8_t BLOCK_SIZE = 32;
  static constexpr uint16_t MAX_BLOCKS = (GLYPH_COUNT + BLOCK_SIZE - 1) / BLOCK_SIZE;

  struct SparseEntry { uint32_t codepoint; uint16_t firstIndex; };
  struct GlyphEntry {
    uint32_t codepoint, offset, length;
    uint16_t width, height;
    int16_t advance, bx, by;
  };
  struct BitmapCacheEntry {
    uint32_t codepoint;
    uint8_t length;
    bool valid;
    uint8_t bits[32];
  };

  File _file;
  bool _ready = false;
  uint32_t _indexOffset = 0, _dataOffset = 0;
  SparseEntry _sparse[MAX_BLOCKS];
  uint16_t _sparseCount = 0;
  GlyphEntry _block[BLOCK_SIZE];
  uint16_t _cachedBlock = 0xFFFF;
  uint8_t _cachedCount = 0;
  BitmapCacheEntry _bitmapCache[32] = {};
  uint8_t _bitmapCacheNext = 0;

  bool loadBlock(uint16_t block);
  bool findGlyph(uint32_t codepoint, GlyphEntry &glyph);
  static uint16_t le16(const uint8_t *p);
  static uint32_t le32(const uint8_t *p);
  static int32_t decodeUtf8(const uint8_t *s, uint8_t &bytes);
  bool drawGlyph(DisplayAdapter &display, const GlyphEntry &glyph,
                 int16_t cursorX, int16_t baseline);
};

extern WqyEpf2Font wqyEpf2;
