import processing.core.PFont;
import java.awt.Font;
import java.io.*;
import java.nio.*;
import java.nio.charset.*;
import java.nio.file.*;
import java.util.*;

public class BuildVlw {
  public static void main(String[] args) throws Exception {
    Path dir = Paths.get("epf2-font-debug");
    Path fontPath = dir.resolve("NotoSerifCJKtc-Regular.otf");
    if (!Files.isRegularFile(fontPath)) throw new FileNotFoundException(fontPath.toString());

    Font base;
    try (InputStream in = Files.newInputStream(fontPath)) {
      base = Font.createFont(Font.TRUETYPE_FONT, in).deriveFont(16.0f);
    }

    LinkedHashSet<Character> requested = new LinkedHashSet<>();
    for (int c = 0x20; c <= 0x7E; c++) requested.add((char)c);

    Charset gb = Charset.forName("GB2312");
    CharsetDecoder decoder = gb.newDecoder()
      .onMalformedInput(CodingErrorAction.REPORT)
      .onUnmappableCharacter(CodingErrorAction.REPORT);
    int decodedPairs = 0;
    for (int lead = 0xA1; lead <= 0xF7; lead++) {
      for (int trail = 0xA1; trail <= 0xFE; trail++) {
        byte[] pair = {(byte)lead, (byte)trail};
        try {
          decoder.reset();
          CharBuffer cb = decoder.decode(ByteBuffer.wrap(pair));
          if (cb.length() == 1) {
            requested.add(cb.charAt(0));
            decodedPairs++;
          }
        } catch (CharacterCodingException ignored) {}
      }
    }

    // Do not mistake a generated .notdef/tofu glyph for real font coverage.
    List<Character> supported = new ArrayList<>();
    List<Character> missing = new ArrayList<>();
    for (char c : requested) {
      if (base.canDisplay(c)) supported.add(c);
      else missing.add(c);
    }
    if (supported.isEmpty()) throw new IllegalStateException("Font reports zero supported requested characters.");

    char[] chars = new char[supported.size()];
    for (int i = 0; i < supported.size(); i++) chars[i] = supported.get(i);

    PFont pf = new PFont(base, true, chars);
    Path out = dir.resolve("NotoSerifCJKtc_16_GB2312.vlw");
    try (OutputStream os = Files.newOutputStream(out)) { pf.save(os); }

    int glyphCount;
    try (InputStream is = Files.newInputStream(out)) {
      PFont check = new PFont(is);
      glyphCount = check.getGlyphCount();
    }

    StringBuilder missingList = new StringBuilder();
    for (char c : missing) {
      if (missingList.length() > 0) missingList.append(", ");
      missingList.append(String.format("U+%04X", (int)c));
    }

    String report =
      "Source font: NotoSerifCJKtc-Regular.otf\n" +
      "Font family: " + base.getFamily() + "\n" +
      "Font PostScript name: " + base.getPSName() + "\n" +
      "Requested size: 16 px\n" +
      "GB2312 decoded code points: " + decodedPairs + "\n" +
      "ASCII printable code points: 95\n" +
      "Unique requested code points: " + requested.size() + "\n" +
      "Font cmap-supported code points: " + supported.size() + "\n" +
      "Missing code points (not silently replaced by .notdef): " + missing.size() + "\n" +
      "VLW glyph records after reload: " + glyphCount + "\n" +
      "VLW bytes: " + Files.size(out) + "\n" +
      "Coverage status: " + (missing.isEmpty() ? "PASS" : "INCOMPLETE") + "\n" +
      (missing.isEmpty() ? "" : "Missing list: " + missingList + "\n") +
      "Note: cmap coverage and VLW serialization/reload were checked. Visual stroke-shape inspection is still required.\n";

    Files.write(dir.resolve("NotoSerifCJKtc_16_GB2312_report.txt"), report.getBytes("UTF-8"));
    if (glyphCount != supported.size()) {
      throw new IllegalStateException("VLW glyph record count mismatch: " + glyphCount + " != " + supported.size());
    }
    if (!missing.isEmpty()) {
      throw new IllegalStateException("Font does not cover all requested code points: " + missing.size() + " missing. See report.");
    }
    System.out.println(report);
  }
}