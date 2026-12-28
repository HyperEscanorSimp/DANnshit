// The subset of FreeType DAN uses, implemented with GDI in windows/font.cpp.
#pragma once

typedef long FT_Pos;
struct FT_LibraryRec_;
typedef FT_LibraryRec_ *FT_Library;
struct FT_Outline {
  int bold;
};
struct FT_Bitmap {
  unsigned rows, width;
  int pitch;
  unsigned char *buffer;
  unsigned char pixel_mode;
};
struct FT_Vector {
  FT_Pos x, y;
};
struct FT_GlyphSlotRec_ {
  FT_Bitmap bitmap;
  int bitmap_left, bitmap_top;
  FT_Vector advance;
  int format;
  FT_Outline outline;
  unsigned cp;
  void *face;
};
typedef FT_GlyphSlotRec_ *FT_GlyphSlot;
struct FT_Size_Metrics {
  unsigned short y_ppem;
  FT_Pos ascender, height;
};
struct FT_SizeRec_ {
  FT_Size_Metrics metrics;
};
struct FT_FaceRec_ {
  FT_GlyphSlot glyph;
  FT_SizeRec_ *size;
  bool fixed;
};
typedef FT_FaceRec_ *FT_Face;

#define FT_LOAD_DEFAULT 0
#define FT_LOAD_RENDER 4
#define FT_GLYPH_FORMAT_OUTLINE 1
#define FT_RENDER_MODE_NORMAL 0
#define FT_PIXEL_MODE_MONO 1
#define FT_PIXEL_MODE_GRAY 2
#define FT_IS_SCALABLE(f) true
#define FT_IS_FIXED_WIDTH(f) ((f)->fixed)

int FT_Init_FreeType(FT_Library *);
int FT_New_Face(FT_Library, const char *, long, FT_Face *);
int FT_Done_Face(FT_Face);
int FT_Set_Pixel_Sizes(FT_Face, unsigned, unsigned);
unsigned FT_Get_Char_Index(FT_Face, unsigned long);
int FT_Load_Char(FT_Face, unsigned long, int);
int FT_Render_Glyph(FT_GlyphSlot, int);
int FT_Outline_Embolden(FT_Outline *, FT_Pos);
