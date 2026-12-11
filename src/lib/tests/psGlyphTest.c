/* psGlyphTest - labels with characters the PostScript fonts lack, in PostScript output.
 *
 * The PostScript fonts are set up for Windows-1252 only.  A label character outside it
 * that a fallback font has is drawn from that font's outline: psGfx writes the outline
 * once per file into the ucGlyphs dictionary and writes the label as an array of strings
 * and glyph names (mshow).  A character in Windows-1252, or one that no fallback font has,
 * stays in the string as before, and a label without such characters is written exactly as
 * before.  pscmGetFontStringWidth, through mgBitmapFontStringWidth, measures a UTF-8 label
 * by character, the way the image draws it, not byte by byte.  refs #38948
 *
 * Usage: psGlyphTest fontDir out.eps
 * fontDir must hold Arimo-Regular.ttf, DejaVuSans.ttf and NotoSansSC-Regular.ttf, the
 * fallback fonts hgTracks uses with the bitmap fonts.  The PostScript lines that draw text
 * are printed, without outline coordinates and advance widths, which change with the font
 * version. */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "linefile.h"
#include "memgfx.h"
#include "../gemfont.h"
#include "../freeType.h"
#include "psGfx.h"

static void drawLabels(char *fileName)
/* Draw labels with all the text functions. */
{
struct psGfx *ps = psOpen(fileName, 400, 200, 400, 200, 0);
psSetFont(ps, "Helvetica", 14);
psTextAt(ps, 10, 10, "plain (ASCII) \\ text");
psTextAt(ps, 10, 20, "Latin caf\xc3\xa9 \xe2\x82\xac");                 // é and the euro sign
psTextAt(ps, 10, 30, "m1\xce\xa8 x");                                    // psi
psTextAt(ps, 10, 40, "\xce\xa8\xce\xa8 again");                          // psi defined once
psTextRight(ps, 10, 50, 380, 16, "\xe3\x90\x99");                        // U+3419, Noto only
psTextCentered(ps, 10, 70, 380, 16, "to \xe2\x86\x92 (b)");              // arrow
psTextBox(ps, 10, 100, "box \xce\xb1");
psTextInBox(ps, 10, 130, 150, 20, "in\xce\xb1" "box");
psTextDown(ps, 300, 100, "down\xce\xb2");
psTextAt(ps, 10, 150, "Devanagari \xe0\xa4\x85");                        // U+0905, in no font
psClose(&ps);
}

static void printTextLines(char *fileName, boolean countOnly)
/* Print the lines of the PostScript file that define outlines or draw text, or with
 * countOnly only how many of them are plain strings.  How iconv transliterates a
 * character (psi to PS) depends on the locale, so those strings are not printed. */
{
struct lineFile *lf = lineFileOpen(fileName, TRUE);
char *line;
boolean inProlog = TRUE;
int plain = 0, other = 0;
while (lineFileNext(lf, &line, NULL))
    {
    if (startsWith("smallFont", line))
        inProlog = FALSE;
    if (inProlog)
        continue;
    boolean isText = (endsWith(line, "show") || endsWith(line, "showBefore")
                      || endsWith(line, "showMiddle") || endsWith(line, "fillTextBox"));
    if (countOnly)
        {
        if (isText && (line[0] == '(') && !endsWith(line, "mshow"))
            plain++;
        else if (isText || startsWith("ucGlyphs /", line))
            other++;
        }
    else if (startsWith("ucGlyphs /", line))
        {
        char *bracket = strchr(line, '[');
        if (bracket != NULL)
            *bracket = 0;
        printf("%s[...]\n", line);
        }
    else if (isText)
        printf("%s\n", line);
    }
if (countOnly)
    printf("labels as plain strings: %d, otherwise: %d\n", plain, other);
lineFileClose(&lf);
}

static void checkWidths()
/* A UTF-8 label is measured by character: e-acute as one Latin-1 letter, psi as wide as the
 * fallback font draws it. */
{
MgFont *font = mgSmallFont();
int a = mgBitmapFontStringWidth(font, "abc");
printf("ASCII width as bitmap font: %s\n",
       (a == fnstring_width(font, (unsigned char *)"abc", 3)) ? "yes" : "no");
int eUtf8 = mgBitmapFontStringWidth(font, "caf\xc3\xa9");
int eLatin1 = fnstring_width(font, (unsigned char *)"caf\xe9", 4);
printf("UTF-8 e-acute as one Latin-1 letter: %s\n", (eUtf8 == eLatin1) ? "yes" : "no");
int psi = ftFallbackCharWidth(font, 0x3a8);
int m1psi = mgBitmapFontStringWidth(font, "m1\xce\xa8");
printf("psi from a fallback font: %s\n",
       ((psi > 0) && (m1psi == fnstring_width(font, (unsigned char *)"m1", 2) + psi))
       ? "yes" : "no");
}

int main(int argc, char *argv[])
{
if (argc != 3)
    errAbort("usage: psGlyphTest fontDir out.eps");
char *fontDir = argv[1], *outFile = argv[2];

// Without fallback fonts nothing changes: no outlines, plain strings.
char noFallback[PATH_LEN];
safef(noFallback, sizeof noFallback, "%s.noFallback", outFile);
drawLabels(noFallback);
printf("== no fallback fonts\n");
printTextLines(noFallback, TRUE);
remove(noFallback);

char *names[] = {"Arimo-Regular.ttf", "DejaVuSans.ttf", "NotoSansSC-Regular.ttf"};
char *paths[ArraySize(names)];
int i;
for (i = 0; i < ArraySize(names); i++)
    {
    char path[PATH_LEN];
    safef(path, sizeof path, "%s/%s", fontDir, names[i]);
    if (!fileExists(path))
        errAbort("missing font %s", path);
    paths[i] = cloneString(path);
    }
ftSetFallbackFonts(paths, ArraySize(names));

printf("== fallback fonts\n");
drawLabels(outFile);
printTextLines(outFile, FALSE);

int advance;
char *outline = ftFallbackGlyphPs(0x3a8, &advance);
printf("psi outline: %s\n",
       ((outline != NULL) && (advance > 0)
        && stringIn("moveto", outline) && stringIn("closepath", outline)) ? "yes" : "no");
outline = ftFallbackGlyphPs(0x3419, &advance);
printf("U+3419 outline, one em wide: %s\n",
       ((outline != NULL) && (advance == 1000)) ? "yes" : "no");
printf("U+0905 outline: %s\n", (ftFallbackGlyphPs(0x905, &advance) == NULL) ? "none" : "found");
checkWidths();
return 0;
}
