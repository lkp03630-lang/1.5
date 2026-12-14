import processing.core.PFont;
import java.awt.Font;
import java.io.*;
import java.nio.*;
import java.nio.charset.*;
import java.nio.file.*;
import java.util.*;

public class BuildVlw {
  public static void main(String[] args) throws Exception {
    Path fontPath = Paths.get("epf2-font-debug/NotoSerifCJKtc-Regular.otf");
    if (!Files.isRegularFile(fontPath)) throw new FileNotFoundException(fontPath.toString());

    Font base;
    try (InputStream in = Files.newInputStream(fontPath)) {
      base = Font.createFont(Font.TRUETYPE_FONT, in).deriveFont(16.0f);
    }

    LinkedHashSet<Character> set = new LinkedHashSet<>();
    for (int c=0x20; c<=0x7E; c++) set.add((char)c);
    Charset gb = Charset.forName("GB2312");
    CharsetDecoder decoder = gb.newDecoder()
      .onMalformedInput(CodingErrorAction.REPORT)
      .onUnmappableCharacter(CodingErrorAction.REPORT);
    int decoded = 0;
    for (int lead=0xA1; lead<=0xF7; lead++) {
      for (int trail=0xA1; trail<=0xFE; trail++) {
        byte[] pair={(byte)lead,(byte)trail};
        try {
          decoder.reset();
          CharBuffer cb=decoder.decode(ByteBuffer.wrap(pair));
          if (cb.length()==1) { set.add(cb.charAt(0)); decoded++; }
        } catch (CharacterCodingException ignored) {}
      }
    }
    char[] chars = new char[set.size()];
    int i=0; for (char c:set) chars[i++]=c;

    PFont pf = new PFont(base, true, chars);
    Path out=Paths.get("epf2-font-debug/NotoSerifCJKtc_16_GB2312.vlw");
    try (OutputStream os=Files.newOutputStream(out)) { pf.save(os); }

    int glyphCount;
    try (InputStream is=Files.newInputStream(out)) {
      PFont check=new PFont(is);
      glyphCount=check.getGlyphCount();
    }
    String report =
      "Source font: NotoSerifCJKtc-Regular.otf\n"+
      "Requested size: 16 px\n"+
      "GB2312 decoded code points: "+decoded+"\n"+
      "ASCII printable code points: 95\n"+
      "Unique requested code points: "+chars.length+"\n"+
      "VLW glyph records after reload: "+glyphCount+"\n"+
      "VLW bytes: "+Files.size(out)+"\n"+
      "Note: PFont serialization/reload verified; glyph coverage must still be audited visually.\n";
    Files.write(Paths.get("epf2-font-debug/NotoSerifCJKtc_16_GB2312_report.txt"), report.getBytes("UTF-8"));
    if (glyphCount != chars.length) throw new IllegalStateException("Glyph record count mismatch: "+glyphCount+" != "+chars.length);
    System.out.println(report);
  }
}