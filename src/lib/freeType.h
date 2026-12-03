
#include "common.h"
#include "memgfx.h"

#ifdef USE_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

extern FT_Library    library;
extern FT_Face       face;
#endif /*USE_FREETYPE*/

int ftInitialize();

void ftText(struct memGfx *mg, int x, int y, Color color, 
	MgFont *font, char *text);

void ftTextInBox(struct memGfx *mg, int x, int y, int width, int height, Color color, 
	MgFont *font, char *text);

int ftWidth(MgFont *font, unsigned char *chars, int charCount);

int ftFallbackCharWidth(MgFont *font, unsigned long ch);
/* For text in a bitmap font: the width in pixels of character ch drawn by the first
 * fallback font that has it, at the size that matches font.  -1 if none has it, or
 * FreeType is not compiled in. */

void ftFallbackChar(struct memGfx *mg, int x, int y, Color color, MgFont *font,
        unsigned long ch);
/* For text in a bitmap font: draw character ch with the first fallback font that has it,
 * upper left corner x,y as in mgText, without anti-aliasing so it matches the bitmap
 * letters around it. */
