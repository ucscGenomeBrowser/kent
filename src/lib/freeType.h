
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

size_t ftUtf8ToUnicode(char *text, unsigned short *buffer, size_t bufSize);
/* Convert the UTF-8 string text to 16-bit Unicode in buffer, which holds bufSize bytes.
 * A byte that is not valid UTF-8, a character cut off at the end of text, or a character
 * beyond U+FFFF becomes one '?' per byte.  The result is cut short if buffer is full;
 * strlen(text) units always fit.  Returns the number of 16-bit units written.  Safe to
 * call from several threads. */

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
