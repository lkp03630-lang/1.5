import java.nio.*;
import java.nio.charset.*;
import java.util.*;

// Processing sketch: Create_NotoSerifCJKtc_16_GB2312
// Put NotoSerifCJKtc-Regular.otf in this sketch's data/ folder.

final String FONT_FILE = "NotoSerifCJKtc-Regular.otf";
final String OUTPUT_FILE = "NotoSerifCJKtc_16_GB2312.vlw";
final int FONT_SIZE = 16;

void setup() {
  size(520, 220);
  background(250);
  fill(20);
  textSize(14);
  text("Building GB2312 + ASCII VLW font...", 20, 35);

  try {
    char[] charset = buildCharset();
    println("Requested unique characters: " + charset.length);
    println("Expected: 7540 (GB2312 7445 + ASCII 95)");

    PFont font = createFont(FONT_FILE, FONT_SIZE, true, charset);
    if (font == null) throw new RuntimeException("Processing could not load " + FONT_FILE);

    int missing = 0;
    StringBuilder missingList = new StringBuilder();
    for (int i = 0; i < charset.length; i++) {
      if (font.getGlyph(charset[i]) == null) {
        missing++;
        if (missingList.length() < 1500) {
          missingList.append(String.format("U+%04X ", (int)charset[i]));
        }
      }
    }

    saveFont(font, OUTPUT_FILE);
    PrintWriter report = createWriter("font_build_report.txt");
    report.println("Font file: " + FONT_FILE);
    report.println("Font size: " + FONT_SIZE);
    report.println("GB2312 decoded characters: 7445 (6763 Han + 682 symbols)");
    report.println("ASCII characters: 95 (U+0020..U+007E)");
    report.println("Unique requested characters: " + charset.length);
    report.println("Missing glyphs reported by Processing PFont: " + missing);
    report.println("Missing code points (first portion): " + missingList.toString());
    report.println("Output: " + OUTPUT_FILE);
    report.flush();
    report.close();

    background(250);
    fill(20);
    text("Finished: " + OUTPUT_FILE, 20, 40);
    text("Requested chars: " + charset.length, 20, 70);
    text("Missing glyphs: " + missing, 20, 100);
    text("See font_build_report.txt in the sketch folder.", 20, 130);
    println("Saved " + OUTPUT_FILE);
    println("Missing glyphs: " + missing);
  } catch (Exception e) {
    e.printStackTrace();
    background(255, 230, 230);
    fill(150, 0, 0);
    text("Build failed. See Processing console.", 20, 50);
    text(e.toString(), 20, 80);
  }
  noLoop();
}

char[] buildCharset() throws Exception {
  LinkedHashSet<Character> chars = new LinkedHashSet<Character>();

  // ASCII printable characters, including space.
  for (int c = 0x20; c <= 0x7E; c++) chars.add((char)c);

  Charset gb = Charset.forName("GB2312");
  CharsetDecoder decoder = gb.newDecoder()
    .onMalformedInput(CodingErrorAction.REPORT)
    .onUnmappableCharacter(CodingErrorAction.REPORT);

  // GB2312 two-byte area. Invalid byte pairs are ignored by strict decoding.
  for (int lead = 0xA1; lead <= 0xF7; lead++) {
    for (int trail = 0xA1; trail <= 0xFE; trail++) {
      byte[] pair = {(byte)lead, (byte)trail};
      try {
        decoder.reset();
        CharBuffer decoded = decoder.decode(ByteBuffer.wrap(pair));
        if (decoded.length() == 1) chars.add(decoded.charAt(0));
      } catch (CharacterCodingException ignored) {
        // Not an assigned GB2312 code point.
      }
    }
  }

  char[] result = new char[chars.size()];
  int i = 0;
  for (Character c : chars) result[i++] = c;
  return result;
}
