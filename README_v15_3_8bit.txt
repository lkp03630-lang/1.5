EPF2 Converter v15.3 — 8-bit FreeType build source

WHAT THIS FIXES
- v15.1's C shim reduced FreeType coverage to 2 bits per pixel before JavaScript
  received it. The page could only reconstruct four gray levels.
- v15.3 preserves FreeType's grayscale coverage as one byte per pixel (0..255).
- JavaScript resizes that 8-bit coverage and applies one global threshold to
  produce the final 1-bit EPF2 glyph bitmap. There are no per-character overrides.
- NORMAL, LIGHT and NO_HINTING are retained. EPF2 v1's file format is unchanged.

IMPORTANT: THIS IS A BUILD SOURCE PACKAGE, NOT A READY-TO-RUN CONVERTER.
The current ChatGPT build environment has no Emscripten compiler and no network
access to download the pinned upstream libraries. The generated WASM has NOT
been compiled or runtime-tested here. Do not use the HTML template as the final
converter until the build below succeeds.

CONTENTS
- EPF2_Converter_v15_3.html : HTML template; engine source marker is intentional
- cpfont_ft_8bit.c           : FreeType C shim with 8-bit grayscale output
- build_wasm_v15_3.sh        : builds FreeType + HarfBuzz + single-file WASM glue
- pack_v15_3.py              : embeds the generated module into a standalone HTML

BUILD REQUIREMENTS
- Emscripten SDK activated (emcc and emcmake available in PATH)
- CMake, Python 3, curl, tar, shasum
- Network access for pinned FreeType 2.13.2 and HarfBuzz 14.5.0 source archives

BUILD
1. Extract this ZIP into a writable folder.
2. Activate Emscripten SDK in a terminal.
3. Run: bash build_wasm_v15_3.sh
4. On success, the script creates:
     EPF2_Converter_v15_3_ready.html
   The FreeType module is compiled in SINGLE_FILE mode and embedded in that HTML.
5. Open the *_ready.html file. There is no engine file picker; only select your
   TTF/OTF font, then preview 中 and 测 before generating an EPF2 file.

ABI NOTE
C out_info[5] is -(pixel_count + 1), so it is negative even for an empty glyph.
The HTML decodes the byte count as -out_info[5] - 1. The old v15.1 2-bit module
returns a nonnegative packed length and is rejected.

VALIDATION STATUS
- HTML JavaScript syntax check: passed (Node.js).
- Packer Python syntax check: passed.
- Build shell syntax check: passed (bash -n).
- C shim syntax check: passed against a minimal FreeType API declaration stub;
  this checks C syntax only, not ABI compatibility with a real FreeType build.
- Build script links FreeType/HarfBuzz in a linker archive group to resolve
  their mutual static-library references, and compiles the shim against the
  generated FreeType configuration headers from the same build.
- Row-span bounds checks include the final byte accessed in each padded GRAY or
  MONO row, preventing wasm32 pointer-offset overflow with pathological pitch.
- Mocked JavaScript ABI tests: passed for 8-bit byte extraction, empty glyphs,
  threshold conversion, and rejection of the old 2-bit ABI.
- Actual Emscripten compilation, real FreeType linkage, browser execution, and
  rendering comparisons using real CJK fonts are NOT verified. This environment
  has no emcc/emcmake and cannot fetch the pinned upstream sources.

OPTIONAL CLOUD BUILD (GitHub Actions)
A manual workflow is included at:
  .github/workflows/build-v15-3.yml

To use it without installing Emscripten on Windows:
1. Create an empty GitHub repository that you control.
2. Extract this ZIP into the repository root, preserving the .github folder.
3. Commit and push the files to the repository's default branch.
4. Open the repository's Actions tab.
5. Select "Build EPF2 Converter v15.3 (FreeType 8-bit)" and choose "Run workflow".
6. Wait for the job to finish, open its run, and download the artifact
   "EPF2_Converter_v15_3_ready". It contains the standalone HTML file.

The workflow is manual-only (workflow_dispatch); it does not run on every push.
It builds on GitHub-hosted Ubuntu runners, pins Emscripten 4.0.23 and downloads
FreeType 2.13.2 / HarfBuzz 14.5.0 with SHA-256 verification. No font file is
uploaded by this workflow. The font is selected locally after downloading and
opening the generated HTML.

This workflow file has been authored and syntax-reviewed locally but has NOT
been executed in GitHub Actions. A successful run is still required before the
resulting HTML can be called a verified working converter.