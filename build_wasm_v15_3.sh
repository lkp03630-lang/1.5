#!/usr/bin/env bash
# Build a self-contained EPF2 Converter v15.3 HTML with embedded 8-bit FreeType.
# Requires Emscripten SDK (emcc/emcmake), CMake, curl, tar, shasum.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="$HERE/.build-v15.3"
PREFIX="$WORK/prefix"
mkdir -p "$WORK" "$PREFIX"
FT_VERSION=2.13.2
FT_SHA256=12991c4e55c506dd7f9b765933e62fd2be2e06d421505d7950a132e4f1bb484d
HB_VERSION=14.5.0
HB_SHA256=b7132e148358a45185c9feafd049dbaf243649d3c44414b3534d9c95d18592b9
JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
fetch(){ local url="$1" file="$2" sha="$3" dir="$4"; if [ ! -d "$dir" ]; then [ -f "$file" ] || curl -fL "$url" -o "$file"; echo "$sha  $file" | shasum -a 256 -c -; tar -xf "$file" -C "$WORK"; fi; }
FT_SRC="$WORK/freetype-$FT_VERSION"; HB_SRC="$WORK/harfbuzz-$HB_VERSION"
fetch "https://download.savannah.gnu.org/releases/freetype/freetype-$FT_VERSION.tar.xz" "$WORK/freetype-$FT_VERSION.tar.xz" "$FT_SHA256" "$FT_SRC"
fetch "https://github.com/harfbuzz/harfbuzz/releases/download/$HB_VERSION/harfbuzz-$HB_VERSION.tar.xz" "$WORK/harfbuzz-$HB_VERSION.tar.xz" "$HB_SHA256" "$HB_SRC"
COMMON=(-DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DCMAKE_INSTALL_PREFIX="$PREFIX" -DFT_DISABLE_ZLIB=TRUE -DFT_DISABLE_BZIP2=TRUE -DFT_DISABLE_PNG=TRUE -DFT_DISABLE_BROTLI=TRUE)
if [ ! -f "$PREFIX/lib/libharfbuzz.a" ]; then
  emcmake cmake -S "$FT_SRC" -B "$WORK/ft-pass1" "${COMMON[@]}" -DFT_DISABLE_HARFBUZZ=TRUE
  cmake --build "$WORK/ft-pass1" -j "$JOBS"; cmake --install "$WORK/ft-pass1"
  emcmake cmake -S "$HB_SRC" -B "$WORK/hb" -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_FIND_ROOT_PATH="$PREFIX" -DCMAKE_PREFIX_PATH="$PREFIX" -DHB_HAVE_FREETYPE=ON -DHB_HAVE_GLIB=OFF -DHB_HAVE_ICU=OFF -DHB_BUILD_SUBSET=OFF -DHB_BUILD_TESTS=OFF -DHB_BUILD_UTILS=OFF
  cmake --build "$WORK/hb" -j "$JOBS"; cmake --install "$WORK/hb"
fi
if [ ! -f "$WORK/ft/libfreetype.a" ]; then
  emcmake cmake -S "$FT_SRC" -B "$WORK/ft" "${COMMON[@]}" -DFT_REQUIRE_HARFBUZZ=TRUE -DFT_DYNAMIC_HARFBUZZ=FALSE -DCMAKE_FIND_ROOT_PATH="$PREFIX" -DCMAKE_PREFIX_PATH="$PREFIX" -DHarfBuzz_INCLUDE_DIR="$PREFIX/include/harfbuzz" -DHarfBuzz_LIBRARY="$PREFIX/lib/libharfbuzz.a"
  cmake --build "$WORK/ft" -j "$JOBS"
  grep -q '^#define FT_CONFIG_OPTION_USE_HARFBUZZ$' "$WORK/ft/include/freetype/config/ftoption.h"
  if grep -q '^#define FT_CONFIG_OPTION_USE_HARFBUZZ_DYNAMIC$' "$WORK/ft/include/freetype/config/ftoption.h"; then
    echo 'FreeType unexpectedly enabled dynamic HarfBuzz loading' >&2; exit 1
  fi
fi
# FreeType's HarfBuzz integration and HarfBuzz's FreeType backend can
# reference each other. Use an archive group so wasm-ld resolves both sides
# regardless of which object is pulled in first. Prefer generated FreeType
# config headers from this exact build over the source-tree fallback headers.
emcc "$HERE/cpfont_ft_8bit.c" \
  -Wl,--start-group "$WORK/ft/libfreetype.a" "$PREFIX/lib/libharfbuzz.a" -Wl,--end-group \
  -I "$WORK/ft/include" -I "$FT_SRC/include" -I "$PREFIX/include/harfbuzz" \
  -O3 -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createFreeTypeModule -sENVIRONMENT=web,worker -sALLOW_MEMORY_GROWTH=1 -sFILESYSTEM=0 -sSINGLE_FILE=1 -sEXPORTED_FUNCTIONS='["_cp_init","_cp_face_new","_cp_face_free","_cp_face_set_pixel_size","_cp_coverage_range","_cp_render_glyph","_cp_face_metrics","_cp_char_indices","_cp_charmap_dump","_malloc","_free"]' -sEXPORTED_RUNTIME_METHODS='["HEAPU8","HEAP32","HEAPU32"]' -o "$HERE/freetype_8bit.mjs"
python3 "$HERE/pack_v15_3.py" "$HERE/EPF2_Converter_v15_3.html" "$HERE/freetype_8bit.mjs" "$HERE/EPF2_Converter_v15_3_ready.html"
if [ ! -s "$HERE/EPF2_Converter_v15_3_ready.html" ]; then
  echo "Standalone HTML packaging failed" >&2
  exit 1
fi
echo "Built self-contained page: $HERE/EPF2_Converter_v15_3_ready.html"