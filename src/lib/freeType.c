
#include "freeType.h"
#include "dystring.h"
#include "iconv.h"
#include <pthread.h>

static struct ftTuning ftTune = {1.0, 0, 1.0, 1.3, ftHintDefault, ftAaNormal};
/* The knobs the configure page can turn when hg.conf freeTypeTuneUI is on.  These values
 * are the stock rendering, so an untouched tuning changes nothing. */

void ftTuningDefaults(struct ftTuning *tuning)
/* Fill in the stock values. */
{
tuning->sizeScale = 1.0;
tuning->baselineDelta = 0;
tuning->gamma = 1.0;
tuning->boxScale = 1.3;
tuning->hinting = ftHintDefault;
tuning->antiAlias = ftAaNormal;
}

void ftSetTuning(struct ftTuning *tuning)
/* Set the FreeType knobs.  Call it before anything is drawn: a glyph is cached once per
 * pixel size, so a hinting change after a glyph is rendered does not reach that glyph. */
{
ftTune = *tuning;
}

static iconv_t ourIconv; // convert context UTF-8 > 16-bit Unicode
static pthread_mutex_t ourIconvMutex = PTHREAD_MUTEX_INITIALIZER;   // guards ourIconv

/* 16-bit Unicode in the machine's own byte order.  Plain "UNICODE" puts a byte order mark
 * in front of the first character it converts, which is in the middle of the result when
 * the label starts with bytes that are not UTF-8. */
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define UNICODE_16 "UCS-2BE"
#else
#define UNICODE_16 "UCS-2LE"
#endif

size_t ftUtf8ToUnicode(char *text, unsigned short *buffer, size_t bufSize)
/* Convert the UTF-8 string text to 16-bit Unicode in buffer, which holds bufSize bytes.
 * A byte that is not valid UTF-8, a character cut off at the end of text, or a character
 * beyond U+FFFF becomes one '?' per byte.  The result is cut short if buffer is full;
 * strlen(text) units always fit.  Returns the number of 16-bit units written.  Safe to
 * call from several threads. */
{
pthread_mutex_lock(&ourIconvMutex);
if (ourIconv == NULL)
    {
    ourIconv = iconv_open(UNICODE_16, "UTF-8");
    if (ourIconv == (iconv_t)-1)
        errAbort("iconv problem errno %d\n",errno);
    }
iconv(ourIconv, NULL, NULL, NULL, NULL);   // start from the initial state

size_t length = strlen(text);
char *newText = (char *)buffer;
while (iconv(ourIconv, &text, &length, &newText, &bufSize) == (size_t)-1)
    {
    // EILSEQ is an illegal character, EINVAL a character cut off at the end of text.
    // Either way skip one byte, put a '?' there, and go on.
    if ((errno == EILSEQ) || (errno == EINVAL))
        {
        if (bufSize < sizeof(unsigned short))
            break;
        text++;
        length--;
        *(unsigned short *)newText = '?';
        newText += sizeof(unsigned short);
        bufSize -= sizeof(unsigned short);
        }
    else if (errno == E2BIG)   // buffer is full: keep what fits
        break;
    else
        errAbort("iconv problem errno %d\n",errno);
    }
pthread_mutex_unlock(&ourIconvMutex);

return (newText - (char *)buffer) / sizeof(unsigned short);
}

#ifndef USE_FREETYPE
int ftInitialize()
{
errAbort("FreeType not enabled. Install FreeType and recompile, or add freeType=off to hg.conf");
return 0;
}

int ftWidth(MgFont *font, unsigned char *chars, int charCount)
{
errAbort("FreeType not enabled. Install FreeType and recompile, or add freeType=off to hg.conf");
return 0;
}

void ftText(struct memGfx *mg, int x, int y, Color color,
	MgFont *font, char *text)
{
errAbort("FreeType not enabled. Install FreeType and recompile, or add freeType=off to hg.conf");
}

void ftSetFallbackFonts(char **fontFiles, int count)
{
}

int ftFallbackCharWidth(MgFont *font, unsigned long ch)
{
return -1;
}

void ftFallbackChar(struct memGfx *mg, int x, int y, Color color, MgFont *font,
        unsigned long ch)
{
}

char *ftFallbackGlyphPs(unsigned long ch, int *retAdvance)
{
return NULL;
}

#else

FT_Library    library;
FT_Face       face;
static char *loadedFile = NULL;  /* Font file the current face was built from. */

/* Fallback fonts.  A character the chosen font has no glyph for, e.g. a Chinese character
 * or a math symbol in Arimo or Helvetica, is drawn and measured with the first of these
 * that has it.  A face is opened only when a character first needs it. */
#define ftMaxFallbacks 8
struct ftFallback
    {
    char *file;              /* Font file. */
    FT_Face face;            /* NULL until first needed. */
    boolean failed;          /* The file could not be opened, do not try again. */
    FT_UInt width, height;   /* Pixel sizes last set on face. */
    FT_Matrix matrix;        /* Transform last set on face. */
    FT_Vector pen;
    FT_Face psFace;          /* A second face for PostScript outlines, NULL until needed. */
    boolean psFailed;        /* That face could not be opened. */
    };
static struct ftFallback ftFallbacks[ftMaxFallbacks];
static int ftFallbackCount = 0;

/* What was last asked of the chosen face, so a fallback face is set up the same way. */
static FT_UInt ftCurWidth, ftCurHeight;
static FT_Matrix ftCurMatrix = {0x10000L, 0, 0, 0x10000L};
static FT_Vector ftCurPen = {0, 0};

void ftSetFallbackFonts(char **fontFiles, int count)
/* Set the font files tried, in order, for a character the chosen font lacks.  Call it
 * after ftInitialize.  Files that do not exist are skipped when first needed. */
{
int i;
for (i = 0; i < ftFallbackCount; i++)
    {
    if (ftFallbacks[i].face != NULL)
        FT_Done_Face(ftFallbacks[i].face);
    if (ftFallbacks[i].psFace != NULL)
        FT_Done_Face(ftFallbacks[i].psFace);
    }
for (i = 0; i < ftFallbackCount; i++)
    freeMem(ftFallbacks[i].file);
ZeroVar(&ftFallbacks);
ftFallbackCount = 0;
for (i = 0; i < count && ftFallbackCount < ftMaxFallbacks; i++)
    ftFallbacks[ftFallbackCount++].file = cloneString(fontFiles[i]);
}

static void ftSetPixelSizes(FT_UInt width, FT_UInt height)
/* Set the pixel size of the chosen face and remember it for the fallback faces. */
{
ftCurWidth = width;
ftCurHeight = height;
FT_Set_Pixel_Sizes(face, width, height);
}

static void ftSetTransform(FT_Matrix *matrix, FT_Vector *pen)
/* Set the transform of the chosen face and remember it for the fallback faces. */
{
ftCurMatrix = *matrix;
ftCurPen = *pen;
FT_Set_Transform(face, matrix, pen);
}

static boolean ftLibraryInit()
/* Start FreeType once.  A bitmap font loads no face, but its fallback fonts need this. */
{
static boolean tried = FALSE, ok = FALSE;
if (!tried)
    {
    tried = TRUE;
    ok = (FT_Init_FreeType(&library) == 0);
    }
return ok;
}

static FT_Face ftFallbackFaceAt(struct ftFallback *fb, FT_UInt width, FT_UInt height,
                                FT_Matrix *matrix, FT_Vector *pen)
/* Open the fallback face on first use and give it this size and transform.  NULL if the
 * file cannot be opened. */
{
if (fb->failed)
    return NULL;
if (fb->face == NULL)
    {
    if ((FT_New_Face(library, fb->file, 0, &fb->face) != 0) || (fb->face == NULL)
        || (FT_Select_Charmap(fb->face, FT_ENCODING_UNICODE) != 0))
        {
        if (fb->face != NULL)
            FT_Done_Face(fb->face);
        fb->face = NULL;
        fb->failed = TRUE;
        return NULL;
        }
    fb->width = fb->height = 0;
    }
if ((fb->width != width) || (fb->height != height))
    {
    FT_Set_Pixel_Sizes(fb->face, width, height);
    fb->width = width;
    fb->height = height;
    }
if (memcmp(&fb->matrix, matrix, sizeof *matrix) || memcmp(&fb->pen, pen, sizeof *pen))
    {
    FT_Set_Transform(fb->face, matrix, pen);
    fb->matrix = *matrix;
    fb->pen = *pen;
    }
return fb->face;
}

static FT_Face ftFallbackFace(struct ftFallback *fb)
/* The fallback face set up like the chosen face. */
{
return ftFallbackFaceAt(fb, ftCurWidth, ftCurHeight, &ftCurMatrix, &ftCurPen);
}

static FT_Face ftFaceForChar(unsigned long ch)
/* The face that has a glyph for ch: the chosen one, else the first fallback that has it,
 * else the chosen one again, which then draws its missing-glyph box or nothing. */
{
if ((ftFallbackCount == 0) || (FT_Get_Char_Index(face, ch) != 0))
    return face;
int i;
for (i = 0; i < ftFallbackCount; i++)
    {
    FT_Face fbFace = ftFallbackFace(&ftFallbacks[i]);
    if ((fbFace != NULL) && (FT_Get_Char_Index(fbFace, ch) != 0))
        return fbFace;
    }
return face;
}

int ftInitialize(char *fontFile)
{
FT_Error error;

// Keep the face we already have if it is the one being asked for.  The glyph
// cache hangs off the face, so reloading would quietly throw it away, and every
// image in a page asks for the same font.
if (face != NULL && loadedFile != NULL && sameString(loadedFile, fontFile))
    return 0;

// One library for every face, so the fallback faces stay valid when the chosen font changes.
if (!ftLibraryInit())
    return 1;

error = FT_New_Face( library, fontFile, 0, &face );
if ((error !=0) || (face == NULL))
    errAbort("Cannot open font file '%s'.  Does it exist?", fontFile);

error = FT_Select_Charmap(face, FT_ENCODING_UNICODE);
if ((error !=0) || (face == NULL))
    errAbort("Cannot select Unicode character map");

freeMem(loadedFile);
loadedFile = cloneString(fontFile);
return 0;
}

static void mixSubPixel(struct memGfx *mg, int x, int y, double covR, double covG,
                        double covB, Color color)
/* Mix one pixel whose three channels are covered by different amounts, which is what an
 * LCD render gives.  mixDot takes a single coverage, so this does the blend itself.  It
 * composites against the pixel as it stands and lifts the alpha to the heaviest of the
 * three coverages, which is right over an opaque background and an approximation over a
 * transparent one. */
{
if ((x < mg->clipMinX) || (x >= mg->clipMaxX) || (y < mg->clipMinY) || (y >= mg->clipMaxY))
    return;
double alpha = COLOR_32_ALPHA(color)/255.0;
covR *= alpha;
covG *= alpha;
covB *= alpha;
Color *pt = _mgPixAdr(mg, x, y);
int rOut = COLOR_32_RED(color)   * covR + COLOR_32_RED(*pt)   * (1.0 - covR);
int gOut = COLOR_32_GREEN(color) * covG + COLOR_32_GREEN(*pt) * (1.0 - covG);
int bOut = COLOR_32_BLUE(color)  * covB + COLOR_32_BLUE(*pt)  * (1.0 - covB);
double covMax = max(covR, max(covG, covB));
int aOut = COLOR_32_ALPHA(*pt) + (255 - COLOR_32_ALPHA(*pt)) * covMax;
*pt = MAKECOLOR_32_A(rOut, gOut, bOut, aOut);
}

static double ftCoverage(unsigned char raw)
/* One coverage value, with the gamma knob applied. */
{
double coverage = raw/255.0;
if (ftTune.gamma != 1.0)
    coverage = pow(coverage, ftTune.gamma);
return coverage;
}

static void drawLcdBitmap(struct memGfx *mg, FT_Bitmap *bitmap, Color color, FT_Int x,
                          FT_Int y, boolean vertical, boolean bgr)
/* Draw a glyph whose coverage came back three values to the pixel.  Horizontally that is
 * three bytes across per pixel, vertically three rows down per pixel. */
{
int cols = (vertical ? bitmap->width : bitmap->width / 3);
int rows = (vertical ? bitmap->rows / 3 : bitmap->rows);
int col, row;
for (row = 0; row < rows; row++)
    {
    for (col = 0; col < cols; col++)
        {
        unsigned char *triple;
        double c[3];
        int ii;
        if (vertical)
            {
            for (ii = 0; ii < 3; ii++)
                {
                triple = bitmap->buffer + (size_t)(row * 3 + ii) * bitmap->width + col;
                c[ii] = ftCoverage(*triple);
                }
            }
        else
            {
            triple = bitmap->buffer + (size_t)row * bitmap->width + col * 3;
            for (ii = 0; ii < 3; ii++)
                c[ii] = ftCoverage(triple[ii]);
            }
        if ((c[0] > 0) || (c[1] > 0) || (c[2] > 0))
            {
            if (bgr)
                mixSubPixel(mg, x + col, y + row, c[2], c[1], c[0], color);
            else
                mixSubPixel(mg, x + col, y + row, c[0], c[1], c[2], color);
            }
        }
    }
}

void
draw_bitmap( struct memGfx *mg, FT_Bitmap*  bitmap, Color color,
             FT_Int      x,
             FT_Int      y,
            Color *image, int width)
{
  FT_Int  i, j, p, q;
  FT_Int  x_max = x + bitmap->width;
  FT_Int  y_max = y + bitmap->rows;


  /* An LCD render carries three coverages per pixel and is mixed per channel. */
  if ((bitmap->pixel_mode == FT_PIXEL_MODE_LCD) || (bitmap->pixel_mode == FT_PIXEL_MODE_LCD_V))
      {
      boolean vertical = (bitmap->pixel_mode == FT_PIXEL_MODE_LCD_V);
      boolean bgr = ((ftTune.antiAlias == ftAaLcdBgr) || (ftTune.antiAlias == ftAaLcdVbgr));
      drawLcdBitmap(mg, bitmap, color, x, y, vertical, bgr);
      return;
      }

  /* otherwise `bitmap->pixel_mode' is `FT_PIXEL_MODE_GRAY' */

  for ( i = x, p = 0; i < x_max; i++, p++ )
  {
    for ( j = y, q = 0; j < y_max; j++, q++ )
    {
    unsigned long src =  bitmap->buffer[q * bitmap->width + p];
    if (src)
        {
        // have to combine any alpha in the color with the partial intensity
        // specified in the bitmap, since mixDot assumes you're specifying alpha
        // separately
        double alpha = ftCoverage(src) * (COLOR_32_ALPHA(color)/255.0);
        mixDot(mg, i, j, alpha, color); 
        }
    }
  }
}

void getFontCorrection(unsigned int requestSize, unsigned int *actualSize, unsigned int *baseline)
{
switch(requestSize)
    {
    // the constants herein were determine empirically by comparing the freeType font drawing
    // with the GEM font drawing for each text size in the hgTracks configure menu
    case 6:  // text size number from menu: 6
        *actualSize = 6;
        *baseline = 5;
        break;
    case 7:  // text size number from menu: 8
        *actualSize = 8;
        *baseline = 5;
        break;
    case 13:  // text size number from menu: 10
        *actualSize = 11;
        *baseline = 11;
        break;
    case 15:  // text size number from menu: 12
        *actualSize = 13;
        *baseline = 12;
        break;
    case 17:  // text size number from menu: 14
        *actualSize = 15;
        *baseline = 14;
        break;
    case 22:  // text size number from menu: 18
        *actualSize = 19;
        *baseline = 18;
        break;
    case 29:  // text size number from menu: 24
        *actualSize = 26;
        *baseline = 24;
        break;
    case 38:  // text size number from menu: 34
        *actualSize = 34;
        *baseline = 31;
        break;
    default:  // some other use not from configure memory
        *actualSize = (double)requestSize * 0.9;
        *baseline = (double)requestSize / 1.2;
        break;
    }

/* The tuning knobs, no-ops at their defaults.  A size of zero is not a size FreeType
 * will take, so keep at least one pixel. */
if (ftTune.sizeScale != 1.0)
    {
    int scaled = (double)*actualSize * ftTune.sizeScale + 0.5;
    *actualSize = (scaled < 1 ? 1 : scaled);
    }
if (ftTune.baselineDelta != 0)
    {
    int moved = (int)*baseline + ftTune.baselineDelta;
    *baseline = (moved < 0 ? 0 : moved);
    }
}

static FT_Int32 ftLoadFlags()
/* The FT_LOAD_* bits the hinting and anti-aliasing knobs ask for, on top of whatever the
 * caller wants.  The hinting bits and the render target are separate fields of the same
 * flag word, so the two knobs do not fight over it. */
{
FT_Int32 flags = 0;
switch (ftTune.hinting)
    {
    case ftHintNone:
        flags |= FT_LOAD_NO_HINTING;
        break;
    case ftHintAuto:
        flags |= FT_LOAD_FORCE_AUTOHINT;
        break;
    default:
        break;
    }
switch (ftTune.antiAlias)
    {
    case ftAaLight:
    case ftAaLightSubpixel:
        flags |= FT_LOAD_TARGET_LIGHT;
        break;
    case ftAaLcdRgb:
    case ftAaLcdBgr:
        flags |= FT_LOAD_TARGET_LCD;
        break;
    case ftAaLcdVrgb:
    case ftAaLcdVbgr:
        flags |= FT_LOAD_TARGET_LCD_V;
        break;
    default:
        flags |= FT_LOAD_TARGET_NORMAL;
        break;
    }
return flags;
}

static unsigned char *ftCoverageCopy(FT_Bitmap *bitmap)
/* The glyph's coverage packed width*rows, which is the shape the blitters read.  A
 * memcpy will not do: FreeType pads each row out to pitch.  An LCD render has three
 * bytes per pixel, so width is already three times the pixel count and this copies them
 * all. */
{
size_t size = (size_t)bitmap->width * bitmap->rows;
if (size == 0)
    return NULL;
unsigned char *buf = needMem(size);
int row;
for (row = 0; row < bitmap->rows; row++)
    memcpy(buf + (size_t)row * bitmap->width,
           bitmap->buffer + (size_t)row * bitmap->pitch, bitmap->width);
return buf;
}

// Drawing many long labels was dominated by FreeType reinterpreting each glyph
// outline (FT_Load_Char) every time, both to measure widths (ftWidth) and to
// render (ftTextHelper).  A glyph's advance and rendered bitmap are constant for
// a given face and pixel size, so cache them per (pixel size, character) and
// load each glyph only once.
//
// The cache hangs off face->generic.data, FreeType's per-face client-data slot,
// so it is automatically private to each FT_Face.  The multi-threaded draw gives
// every thread its own face, so a thread only ever touches its own face's cache
// and no locking is needed.  Caching covers single-byte chars on the default
// (identity-transform) text path; everything else falls back to a direct
// FT_Load_Char.
#define ftCacheChars 256   // we only cache single-byte (ASCII/Latin-1) chars

struct ftGlyph
/* One rendered glyph: its GRAY coverage bitmap plus placement and advance. */
    {
    boolean rendered;           /* Has this glyph been rendered yet? */
    unsigned int width;         /* Bitmap width in pixels. */
    unsigned int rows;          /* Bitmap height in pixels. */
    int left;                   /* slot->bitmap_left. */
    int top;                    /* slot->bitmap_top. */
    long advance;               /* advance.x in 26.6 fixed point. */
    unsigned char *buffer;      /* width*rows coverage bytes, NULL if empty glyph. */
    unsigned char pixelMode;    /* the FT_PIXEL_MODE_ the coverage came from. */
    };

struct ftSizeTable
/* Cached advances and rendered glyphs for one face at one pixel size. */
    {
    struct ftSizeTable *next;             /* Next pixel size for this face. */
    unsigned int pixelSize;               /* FT pixel size this table is for. */
    long advance[ftCacheChars];           /* advance.x in 26.6 fixed point. */
    boolean advanceCached[ftCacheChars];  /* Has advance[ch] been loaded yet? */
    struct ftGlyph glyph[ftCacheChars];   /* Rendered glyphs (lazy). */
    };

static void ftCacheFree(void *data)
/* face->generic.finalizer: free the per-face cache when FreeType destroys the
 * face (FT_Done_Face). */
{
struct ftSizeTable *tbl, *next;
for (tbl = (struct ftSizeTable *)data; tbl != NULL; tbl = next)
    {
    next = tbl->next;
    int i;
    for (i = 0; i < ftCacheChars; i++)
        freeMem(tbl->glyph[i].buffer);
    freeMem(tbl);
    }
}

static struct ftSizeTable *ftSizeTableFor(unsigned int pixelSize)
/* Return the cache table for the current face at pixelSize, creating it on the
 * first use.  The table list lives on face->generic.data, private to this
 * (per-thread) face, so no locking is needed. */
{
struct ftSizeTable *tbl;
for (tbl = (struct ftSizeTable *)face->generic.data; tbl != NULL; tbl = tbl->next)
    if (tbl->pixelSize == pixelSize)
        return tbl;
AllocVar(tbl);
tbl->pixelSize = pixelSize;
tbl->next = (struct ftSizeTable *)face->generic.data;
face->generic.data = tbl;
face->generic.finalizer = ftCacheFree;
return tbl;
}

static long ftAdvanceForChar(unsigned int pixelSize, unsigned short ch)
/* Return advance.x (26.6 fixed) for ch at the current face and pixelSize,
 * loading the glyph only on the first miss.  The caller must already have
 * done FT_Set_Pixel_Sizes(face, pixelSize, pixelSize). */
{
struct ftSizeTable *tbl = ftSizeTableFor(pixelSize);
if (ch < ftCacheChars && tbl->advanceCached[ch])
    return tbl->advance[ch];

FT_Face chFace = ftFaceForChar(ch);
FT_Load_Char( chFace, ch, ftLoadFlags() );
long advance = chFace->glyph->advance.x;
if (ch < ftCacheChars)
    {
    tbl->advance[ch] = advance;
    tbl->advanceCached[ch] = TRUE;
    }
return advance;
}

static struct ftGlyph *ftRenderChar(unsigned int pixelSize, unsigned short ch)
/* Return a cached rendered glyph for ch at the current face and pixelSize,
 * rendering it only on the first miss.  Returns NULL for chars we don't cache
 * (>= ftCacheChars) or that fail to load, so the caller falls back to a direct
 * render.  Caller must have set the pixel size and an identity transform
 * (i.e. the ftText path). */
{
if (ch >= ftCacheChars)
    return NULL;

struct ftSizeTable *tbl = ftSizeTableFor(pixelSize);
struct ftGlyph *g = &tbl->glyph[ch];
if (g->rendered)
    return g;

FT_Face chFace = ftFaceForChar(ch);
if (FT_Load_Char( chFace, ch, FT_LOAD_RENDER | ftLoadFlags() ) != 0)
    return NULL;
FT_GlyphSlot slot = chFace->glyph;
g->width = slot->bitmap.width;
g->rows = slot->bitmap.rows;
g->left = slot->bitmap_left;
g->top = slot->bitmap_top;
g->advance = slot->advance.x;
g->buffer = ftCoverageCopy(&slot->bitmap);
g->pixelMode = slot->bitmap.pixel_mode;
g->rendered = TRUE;
return g;
}

void ftTextHelper(struct memGfx *mg, int x, int y, int baseline, Color color,
        MgFont *font, char *text, unsigned int pixelSize, boolean cacheable)
{
size_t length = strlen(text);
int n;
FT_Error error;
unsigned long offset = 0;
y +=  baseline;

unsigned short buff[length + 1];
length = ftUtf8ToUnicode(text, buff, sizeof(buff));
unsigned short *sBuf = (unsigned short *)buff;

boolean subPixel = (ftTune.antiAlias == ftAaLightSubpixel);
for(n = 0; n < length; n++)
    {
    int dx;
    dx = x + offset / 64;
    // Fast path: reuse the cached rendered glyph for default text.  Subpixel positioning
    // renders each glyph where it really falls, so there is nothing to cache.
    if (cacheable && !subPixel)
        {
        struct ftGlyph *g = ftRenderChar(pixelSize, sBuf[n]);
        if (g != NULL)
            {
            if (g->buffer != NULL)
                {
                FT_Bitmap bm;
                ZeroVar(&bm);
                bm.width = g->width;
                bm.rows = g->rows;
                bm.buffer = g->buffer;
                bm.pixel_mode = g->pixelMode;
                draw_bitmap( mg, &bm, color,
                    dx + g->left, y - g->top, mg->pixels, mg->width );
                }
            offset += g->advance;
            continue;
            }
        }
    FT_Face chFace = ftFaceForChar(sBuf[n]);
    FT_GlyphSlot  slot = chFace->glyph;
    if (subPixel)
        {
        /* Load the outline without rasterizing, shift it by the part of a pixel the pen is
         * standing on, then rasterize, so the glyph lands where it really falls rather than
         * at the rounded position.  Shifting the outline rather than calling
         * FT_Set_Transform leaves the matrix ftTextInBox set alone. */
        error = FT_Load_Char( chFace, sBuf[n], ftLoadFlags() );
        if (!error)
            {
            if (slot->format == FT_GLYPH_FORMAT_OUTLINE)
                FT_Outline_Translate(&slot->outline, offset % 64, 0);
            error = FT_Render_Glyph(slot, FT_RENDER_MODE_LIGHT);
            }
        }
    else
        error = FT_Load_Char( chFace, sBuf[n], FT_LOAD_RENDER | ftLoadFlags() );
    if (!error)
        {
        /* The blitters read the rows packed.  FreeType usually hands them over that way
         * already, and then the bitmap is drawn where it lies. */
        FT_Bitmap bm = slot->bitmap;
        unsigned char *packed = NULL;
        if (bm.pitch != (int)bm.width)
            bm.buffer = packed = ftCoverageCopy(&slot->bitmap);
        if (bm.buffer != NULL)
            draw_bitmap( mg,  &bm, color,
             dx + slot->bitmap_left, y - slot->bitmap_top, mg->pixels, mg->width ); 
        freeMem(packed);
        }
    /* The hinted advance is rounded to a whole pixel, which would leave the pen fraction
     * above always zero.  Subpixel positioning needs the unhinted advance, 16.16 here. */
    offset += subPixel ? (slot->linearHoriAdvance >> 10) : slot->advance.x;
    }
}

void ftTextInBox(struct memGfx *mg, int x, int y, int width, int height, Color color, 
	MgFont *font, char *text)
/* Draw a line of text with upper left corner x,y. */
{
FT_Matrix     matrix;
FT_Vector     pen;  

if (height > 0)
    {
    matrix.xx = (FT_Fixed)(1 * 0x10000L);
    matrix.xy = (FT_Fixed)0;
    matrix.yx = (FT_Fixed)0;
    matrix.yy = (FT_Fixed)(1 * 0x10000L) ;
    pen.x = 0;
    pen.y = 0;
    ftSetTransform( &matrix, &pen );
    ftSetPixelSizes( ftTune.boxScale*width, ftTune.boxScale * height);
    ftTextHelper(mg, x, y, height, color, font, text, 0, FALSE);
    }
else
    {
    matrix.xx = (FT_Fixed)(1 * 0x10000L);
    matrix.xy = (FT_Fixed)0;
    matrix.yx = (FT_Fixed)0;
    matrix.yy = (FT_Fixed)(-1 * 0x10000L) ;
    pen.x = 0;
    pen.y = -height * 64;
    ftSetTransform( &matrix, &pen );

    height = -height;
    ftSetPixelSizes( ftTune.boxScale*width, ftTune.boxScale * height);
    ftTextHelper(mg, x, y, height, color, font, text, 0, FALSE);

    matrix.yy = (FT_Fixed)(1 * 0x10000L) ;
    pen.x = 0;
    pen.y = 0;
    ftSetTransform( &matrix, &pen );
    }
}

void ftText(struct memGfx *mg, int x, int y, Color color, 
	MgFont *font, char *text)
/* Draw a line of text with upper left corner x,y. */
{
unsigned int fontHeight;
unsigned int baseline;
getFontCorrection(mgFontPixelHeight(font), &fontHeight, &baseline);
ftSetPixelSizes( fontHeight, fontHeight);
ftTextHelper(mg, x, y, baseline,color, font, text, fontHeight, TRUE);
}

// hgTracks measures labels inside its parallel track-load threads, which share the one
// face, and a FreeType face is not thread safe.
static pthread_mutex_t ftWidthMutex = PTHREAD_MUTEX_INITIALIZER;

int ftWidth(MgFont *font, unsigned char *chars, int charCount)
{
unsigned int fontHeight;
unsigned int baseline;
getFontCorrection(mgFontPixelHeight(font), &fontHeight, &baseline);
pthread_mutex_lock(&ftWidthMutex);
ftSetPixelSizes( fontHeight, fontHeight);
int n;
unsigned long offset = 0;
boolean ascii = TRUE;
for(n = 0; n < charCount && ascii; n++)
    if (chars[n] >= 0x80)
        ascii = FALSE;
if (ascii)
    {
    for(n = 0; n < charCount; n++)
        offset += ftAdvanceForChar(fontHeight, chars[n]);
    }
else
    {
    /* Measure the characters that ftText draws, not the bytes: a UTF-8 character is
     * two to four bytes but one glyph. */
    char text[charCount + 1];
    memcpy(text, chars, charCount);
    text[charCount] = '\0';
    unsigned short buff[charCount + 1];
    size_t length = ftUtf8ToUnicode(text, buff, sizeof(buff));
    unsigned short *sBuf = buff;
    for(n = 0; n < length; n++)
        offset += ftAdvanceForChar(fontHeight, sBuf[n]);
    }
pthread_mutex_unlock(&ftWidthMutex);
offset /= 64;
return offset;
}

/* Text in a bitmap font: the bitmap fonts only have Latin-1, so a character beyond it is
 * drawn by the first fallback font that has it, at the FreeType size getFontCorrection
 * matched to the bitmap font, and in black and white like the bitmap letters.  No face is
 * set for the chosen font here, so these use the fallback faces only. */

static FT_Face ftBitmapFallbackFace(MgFont *font, unsigned long ch, unsigned int *retBaseline)
/* The first fallback face that has ch, at the size matching font.  NULL if none. */
{
if ((ftFallbackCount == 0) || !ftLibraryInit())
    return NULL;
unsigned int fontHeight, baseline;
getFontCorrection(mgFontPixelHeight(font), &fontHeight, &baseline);
*retBaseline = baseline;
FT_Matrix identity = {0x10000L, 0, 0, 0x10000L};
FT_Vector origin = {0, 0};
int i;
for (i = 0; i < ftFallbackCount; i++)
    {
    FT_Face fbFace = ftFallbackFaceAt(&ftFallbacks[i], fontHeight, fontHeight, &identity, &origin);
    if ((fbFace != NULL) && (FT_Get_Char_Index(fbFace, ch) != 0))
        return fbFace;
    }
return NULL;
}

int ftFallbackCharWidth(MgFont *font, unsigned long ch)
/* For text in a bitmap font: the width in pixels of character ch drawn by the first
 * fallback font that has it, at the size that matches font.  -1 if none has it. */
{
int width = -1;
unsigned int baseline;
pthread_mutex_lock(&ftWidthMutex);
FT_Face fbFace = ftBitmapFallbackFace(font, ch, &baseline);
if ((fbFace != NULL) && (FT_Load_Char(fbFace, ch, FT_LOAD_TARGET_MONO) == 0))
    width = fbFace->glyph->advance.x / 64;
pthread_mutex_unlock(&ftWidthMutex);
return width;
}

void ftFallbackChar(struct memGfx *mg, int x, int y, Color color, MgFont *font,
        unsigned long ch)
/* For text in a bitmap font: draw character ch with the first fallback font that has it,
 * upper left corner x,y as in mgText, without anti-aliasing so it matches the bitmap
 * letters around it. */
{
unsigned int baseline;
pthread_mutex_lock(&ftWidthMutex);
FT_Face fbFace = ftBitmapFallbackFace(font, ch, &baseline);
if ((fbFace != NULL) && (FT_Load_Char(fbFace, ch, FT_LOAD_RENDER | FT_LOAD_TARGET_MONO) == 0))
    {
    FT_GlyphSlot slot = fbFace->glyph;
    FT_Bitmap *bm = &slot->bitmap;
    int left = x + slot->bitmap_left;
    int top = y + baseline - slot->bitmap_top;
    float alpha = COLOR_32_ALPHA(color)/255.0;
    int row, col;
    for (row = 0; row < bm->rows; row++)
        {
        unsigned char *line = bm->buffer + row * bm->pitch;
        for (col = 0; col < bm->width; col++)
            {
            boolean on;
            if (bm->pixel_mode == FT_PIXEL_MODE_MONO)
                on = (line[col >> 3] & (0x80 >> (col & 7))) != 0;
            else
                on = line[col] >= 128;
            if (on)
                mixDot(mg, left + col, top + row, alpha, color);
            }
        }
    }
pthread_mutex_unlock(&ftWidthMutex);
}

struct ftPsPath
/* An outline being written as PostScript path operators. */
    {
    struct dyString *dy;     /* The operators. */
    double scale;            /* Font units to 1/1000 em. */
    double lastX, lastY;     /* Current point in font units, to make a quadratic curve cubic. */
    boolean open;            /* A contour has been started. */
    };

static void ftPsXy(struct ftPsPath *pp, double x, double y)
/* Write a point in 1/1000 em, to a tenth. */
{
dyStringPrintf(pp->dy, "%g %g ", floor(x * pp->scale * 10 + 0.5) / 10,
               floor(y * pp->scale * 10 + 0.5) / 10);
}

static int ftPsMoveTo(const FT_Vector *to, void *user)
{
struct ftPsPath *pp = user;
if (pp->open)
    dyStringAppend(pp->dy, "closepath\n");
ftPsXy(pp, to->x, to->y);
dyStringAppend(pp->dy, "moveto\n");
pp->open = TRUE;
pp->lastX = to->x;
pp->lastY = to->y;
return 0;
}

static int ftPsLineTo(const FT_Vector *to, void *user)
{
struct ftPsPath *pp = user;
ftPsXy(pp, to->x, to->y);
dyStringAppend(pp->dy, "lineto\n");
pp->lastX = to->x;
pp->lastY = to->y;
return 0;
}

static int ftPsConicTo(const FT_Vector *control, const FT_Vector *to, void *user)
/* TrueType curves are quadratic, PostScript's are cubic: the cubic control points lie
 * two thirds of the way from each end point to the quadratic one. */
{
struct ftPsPath *pp = user;
ftPsXy(pp, pp->lastX + 2.0/3 * (control->x - pp->lastX),
           pp->lastY + 2.0/3 * (control->y - pp->lastY));
ftPsXy(pp, to->x + 2.0/3 * (control->x - to->x), to->y + 2.0/3 * (control->y - to->y));
ftPsXy(pp, to->x, to->y);
dyStringAppend(pp->dy, "curveto\n");
pp->lastX = to->x;
pp->lastY = to->y;
return 0;
}

static int ftPsCubicTo(const FT_Vector *control1, const FT_Vector *control2, const FT_Vector *to,
                       void *user)
{
struct ftPsPath *pp = user;
ftPsXy(pp, control1->x, control1->y);
ftPsXy(pp, control2->x, control2->y);
ftPsXy(pp, to->x, to->y);
dyStringAppend(pp->dy, "curveto\n");
pp->lastX = to->x;
pp->lastY = to->y;
return 0;
}

char *ftFallbackGlyphPs(unsigned long ch, int *retAdvance)
/* For PostScript output: the outline of character ch in the first fallback font that has
 * it, as PostScript path operators in 1/1000 em with y going up, the units of a Type 1
 * font program, and in retAdvance its width in the same units.  NULL if no fallback font
 * has ch.  Free the result. */
{
if (!ftLibraryInit())
    return NULL;
int i;
for (i = 0; i < ftFallbackCount; i++)
    {
    struct ftFallback *fb = &ftFallbacks[i];
    if (fb->psFailed)
        continue;
    // A face of its own, so loading an unscaled outline leaves the size and transform the
    // image code set on the other one alone.
    if (fb->psFace == NULL)
        {
        if ((FT_New_Face(library, fb->file, 0, &fb->psFace) != 0) || (fb->psFace == NULL)
            || (FT_Select_Charmap(fb->psFace, FT_ENCODING_UNICODE) != 0))
            {
            if (fb->psFace != NULL)
                FT_Done_Face(fb->psFace);
            fb->psFace = NULL;
            fb->psFailed = TRUE;
            continue;
            }
        }
    FT_Face fbFace = fb->psFace;
    if (!FT_IS_SCALABLE(fbFace) || (fbFace->units_per_EM == 0))   // a bitmap font has no outlines
        continue;
    FT_UInt glyph = FT_Get_Char_Index(fbFace, ch);
    if (glyph == 0)
        continue;
    if ((FT_Load_Glyph(fbFace, glyph, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP)
         != 0) || (fbFace->glyph->format != FT_GLYPH_FORMAT_OUTLINE))
        continue;
    FT_Outline_Funcs funcs = {ftPsMoveTo, ftPsLineTo, ftPsConicTo, ftPsCubicTo, 0, 0};
    struct ftPsPath pp = {dyStringNew(0), 1000.0 / fbFace->units_per_EM, 0, 0, FALSE};
    if (FT_Outline_Decompose(&fbFace->glyph->outline, &funcs, &pp) != 0)
        {
        dyStringFree(&pp.dy);
        continue;
        }
    if (pp.open)
        dyStringAppend(pp.dy, "closepath\n");
    *retAdvance = floor(fbFace->glyph->metrics.horiAdvance * pp.scale + 0.5);
    return dyStringCannibalize(&pp.dy);
    }
return NULL;
}
#endif /*USE_FREETYPE */
