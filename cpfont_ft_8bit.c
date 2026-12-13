// FreeType shim for EPF2 Converter v15.3: preserve 8-bit coverage.
// Based on crosspoint-reader/crosspoint-tools cpfont_ft.c at
// f280ba82899f841917e2f72681b184655acff5d4.
#include <math.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#define MAX_FACES 32
static FT_Library g_library = NULL;
static FT_Face g_faces[MAX_FACES];
static unsigned char *g_data[MAX_FACES];
static FT_Face face_of(int id) { if (id < 0 || id >= MAX_FACES) return NULL; return g_faces[id]; }
int cp_init(void) { if (g_library) return 0; return FT_Init_FreeType(&g_library) ? -1 : 0; }
int cp_face_new(unsigned char *data, int len) {
  if (!g_library || !data || len <= 0) return -1;
  int slot = -1; for (int i=0;i<MAX_FACES;i++) if (!g_faces[i]) { slot=i; break; }
  if (slot < 0) return -1;
  FT_Face face=NULL; if (FT_New_Memory_Face(g_library,data,(FT_Long)len,0,&face)) return -2;
  g_faces[slot]=face; g_data[slot]=data; return slot;
}
void cp_face_free(int id) { FT_Face face=face_of(id); if(!face)return; FT_Done_Face(face); free(g_data[id]); g_faces[id]=NULL; g_data[id]=NULL; }
int cp_face_set_pixel_size(int id,int pixel_size) { FT_Face face=face_of(id); if(!face||pixel_size<=0)return -1; return FT_Set_Pixel_Sizes(face,0,(FT_UInt)pixel_size)?-1:0; }
int cp_coverage_range(int id,unsigned int start,unsigned int end,unsigned char *out) {
  FT_Face face=face_of(id); if(!face||!out||end<start)return -1;
  for(unsigned int cp=start;;cp++) { out[cp-start]=FT_Get_Char_Index(face,cp)>0?1:0; if(cp==end) break; }
  return 0;
}
// out_info: width, rows, left, top, advance_x(12.4), and -(raw byte count + 1).
// The always-negative encoding marks the v15.3 8-bit ABI, including empty
// glyph bitmaps (where the decoded byte count is zero). v15.1 used nonnegative
// packed 2-bit lengths and is therefore rejected by the matching JS wrapper.
int cp_render_glyph(int id,unsigned int codepoint,int load_flags,int darken_aa,
                    int *out_info,unsigned char *out_bitmap,int out_cap) {
  FT_Face face=face_of(id); if(!face||!out_info||!out_bitmap)return -1;
  FT_UInt glyph_index=FT_Get_Char_Index(face,codepoint); if(glyph_index==0)return 1;
  if(FT_Load_Glyph(face,glyph_index,load_flags))return -1;
  FT_Bitmap *bitmap=&face->glyph->bitmap;
  if(bitmap->width>(unsigned int)INT_MAX || bitmap->rows>(unsigned int)INT_MAX)return -2;
  const int width=(int)bitmap->width, rows=(int)bitmap->rows;
  const int64_t pitch64=bitmap->pitch<0?-(int64_t)bitmap->pitch:(int64_t)bitmap->pitch;
  if(pitch64>INT_MAX)return -2;
  const int abs_pitch=(int)pitch64;
  const int64_t pixels64=(int64_t)width*(int64_t)rows;
  if(out_cap<0 || pixels64>out_cap || pixels64>=INT_MAX)return -2;
  // Keep all row offsets representable by wasm32 ptrdiff_t before pointer arithmetic.
  if(rows>0 && abs_pitch>0 && (int64_t)(rows-1)*(int64_t)abs_pitch>INT_MAX)return -2;
  const int total_pixels=(int)pixels64;
  if(total_pixels>0) {
    if(!bitmap->buffer)return -3;
    if(bitmap->pixel_mode==FT_PIXEL_MODE_GRAY) {
      const int grays=bitmap->num_grays>1?(int)bitmap->num_grays:256;
      if(abs_pitch<width)return -4;
      // Validate the complete final row span, not only its starting offset.
      // This keeps row_offset + x representable by wasm32 ptrdiff_t even when
      // FreeType supplies unusually large row padding.
      if(rows>0 && (int64_t)(rows-1)*(int64_t)abs_pitch+(int64_t)width>INT_MAX)return -2;
      for(int y=0;y<rows;y++) {
        const int64_t row_offset=bitmap->pitch>=0?(int64_t)y*abs_pitch:(int64_t)(rows-1-y)*abs_pitch;
        for(int x=0;x<width;x++) {
          const unsigned int raw=bitmap->buffer[row_offset+x];
          const unsigned int cov=raw>=(unsigned int)grays? (unsigned int)(grays-1):raw;
          out_bitmap[y*width+x]=(unsigned char)((cov*255u+(unsigned int)(grays-1)/2u)/(unsigned int)(grays-1));
        }
      }
    } else if(bitmap->pixel_mode==FT_PIXEL_MODE_MONO) {
      const int64_t mono_row_bytes=((int64_t)width+7)/8;
      if((int64_t)abs_pitch<mono_row_bytes)return -4;
      if(rows>0 && (int64_t)(rows-1)*(int64_t)abs_pitch+mono_row_bytes>INT_MAX)return -2;
      for(int y=0;y<rows;y++) {
        const int64_t row_offset=bitmap->pitch>=0?(int64_t)y*abs_pitch:(int64_t)(rows-1-y)*abs_pitch;
        for(int x=0;x<width;x++) out_bitmap[y*width+x]=(bitmap->buffer[row_offset+(x>>3)]&(0x80>>(x&7)))?255:0;
      }
    } else {
      // Normal grayscale rendering should produce GRAY. Refuse other modes
      // rather than silently misreading LCD/BGRA/packed bitmap storage.
      return -4;
    }
  }
  (void)darken_aa; // v15.3 exposes unmodified coverage; global threshold is in JS.
  out_info[0]=width; out_info[1]=rows;
  out_info[2]=face->glyph->bitmap_left; out_info[3]=face->glyph->bitmap_top;
  out_info[4]=(int)((face->glyph->linearHoriAdvance+(1<<11))>>12);
  out_info[5]=-(total_pixels+1);
  return 0;
}
int cp_face_metrics(int id,int *out) {
  FT_Face face=face_of(id); if(!face||!out)return -1;
  FT_Size_Metrics m=face->size->metrics;
  out[0]=(int)ceil((double)m.height/64.0); out[1]=(int)ceil((double)m.ascender/64.0); out[2]=(int)floor((double)m.descender/64.0); return 0;
}
int cp_char_indices(int id,const unsigned int *codepoints,int count,int *out) {
  FT_Face face=face_of(id); if(!face)return -1;
  for(int i=0;i<count;i++)out[i]=(int)FT_Get_Char_Index(face,codepoints[i]); return 0;
}
int cp_charmap_dump(int id,unsigned int *out,int cap) {
  FT_Face face=face_of(id); if(!face)return -1;
  FT_UInt glyph_index=0; FT_ULong codepoint=FT_Get_First_Char(face,&glyph_index); int count=0;
  while(glyph_index!=0) { if(count<cap){out[count*2]=(unsigned int)codepoint;out[count*2+1]=glyph_index;} count++; codepoint=FT_Get_Next_Char(face,codepoint,&glyph_index); }
  return count<=cap?count:-count;
}