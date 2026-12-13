#!/usr/bin/env python3
"""Embed a SINGLE_FILE Emscripten ES module into the EPF2 HTML template."""
import json, pathlib, sys
if len(sys.argv) != 4:
    raise SystemExit('Usage: python3 pack_v15_3.py TEMPLATE.html freetype_8bit.mjs OUTPUT.html')
template = pathlib.Path(sys.argv[1]).read_text(encoding='utf-8')
module = pathlib.Path(sys.argv[2]).read_text(encoding='utf-8')
marker = '"__EPF2_FREETYPE_MODULE_SOURCE__"'
if template.count(marker) != 1:
    raise SystemExit('Template marker missing or duplicated')
# Avoid terminating the containing HTML script element if the generated glue
# ever contains this byte sequence.
encoded = json.dumps(module, ensure_ascii=True).replace('</', '<\\/')
out = template.replace(marker, encoded)
pathlib.Path(sys.argv[3]).write_text(out, encoding='utf-8')
print(f'Wrote {sys.argv[3]} ({len(out.encode("utf-8")):,} bytes)')