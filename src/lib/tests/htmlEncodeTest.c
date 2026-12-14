/* htmlEncodeTest - check the html encoders and tag strippers on edge-case input.
 *
 * htmlEncode and attributeEncode are called on item names and tooltips, and some items
 * have no name, so they must return an empty string for a NULL input.  refs #38226
 *
 * htmlTextStripTags and htmlTextStripJavascriptCssAndTags must return a terminated string.
 * They relied on zeroed memory past the text and allocated no byte for it, so a label with
 * no tags in it read whatever followed the allocation.  The careful allocator puts a marker
 * straight after every block, so under it that mistake shows up on every run instead of
 * only sometimes.  refs #37617
 *
 * javascriptEncode writes a UTF-8 character as one \uHHHH escape.  Escaping it byte by byte
 * made the warning box show a Greek Psi as two Latin-1 letters.  cleanPastedPosition keeps
 * such a character in a position and turns only dashes, spaces and quotes into ASCII; a
 * windows-1252 (latin1) position comes back as UTF-8.  refs #38894 */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "memalloc.h"
#include "htmshell.h"
#include "cleanPastedPosition.h"

static void showEncode(char *label, char *(*encode)(char *s), char *s)
/* Print what one encoder makes of s. */
{
char *out = encode(s);
printf("  %-19s %-12s -> ", label, (s == NULL) ? "NULL" : ((*s == 0) ? "(empty)" : s));
if (out == NULL)
    printf("NULL\n");
else
    printf("\"%s\" (%d chars)\n", out, (int)strlen(out));
freeMem(out);
}

static void showStrip(char *label, char *(*strip)(char *s), char *s)
/* Print what one tag stripper makes of s, with its length, so trailing bytes show. */
{
char *out = strip(s);
printf("  %-12s %-40s -> ", label, (s == NULL) ? "NULL" : ((*s == 0) ? "(empty)" : s));
if (out == NULL)
    printf("NULL\n");
else
    printf("\"%s\" (%d chars)\n", out, (int)strlen(out));
freeMem(out);
}

int main(int argc, char *argv[])
{
pushCarefulMemHandler(100000000);

printf("encoders\n");
showEncode("htmlEncode", htmlEncode, NULL);
showEncode("htmlEncode", htmlEncode, "");
showEncode("htmlEncode", htmlEncode, "a<b>&'\"");
showEncode("attributeEncode", attributeEncode, NULL);
showEncode("attributeEncode", attributeEncode, "");
showEncode("attributeEncode", attributeEncode, "a b'c");
showEncode("javascriptEncode", javascriptEncode, NULL);
showEncode("javascriptEncode", javascriptEncode, "a<b>'\"");
showEncode("javascriptEncode", javascriptEncode, "TP53\xce\xa8");      // Greek Psi
showEncode("javascriptEncode", javascriptEncode, "x\xf0\x9f\x98\x80y"); // beyond U+FFFF
showEncode("javascriptEncode", javascriptEncode, "bad\xce");          // not UTF-8
showEncode("cleanPastedPosition", cleanPastedPosition, "TP53\xce\xa8");
showEncode("cleanPastedPosition", cleanPastedPosition, "chr1:1\xe2\x80\x93" "9");    // en dash
showEncode("cleanPastedPosition", cleanPastedPosition, "chr1:1\xc2\xa0" "9");        // no-break space
showEncode("cleanPastedPosition", cleanPastedPosition, "chr1:1\x96" "9");            // Windows en dash
showEncode("cleanPastedPosition", cleanPastedPosition, "caf\xe9 \xc5ngstr\xf6m");  // Latin-1 letters
showEncode("cleanPastedPosition", cleanPastedPosition, "\x93TP53\x94\x81");     // Windows quotes, unassigned

printf("\ntag strippers\n");
char *inputs[] = {"plain label", "x", "<b>bold</b> label", "<i>all tag</i>",
                  "unclosed <b", "a<script>x()</script>b", "a<style>p{}</style>b"};
int i;
for (i = 0; i < ArraySize(inputs); i++)
    showStrip("tags", htmlTextStripTags, inputs[i]);
for (i = 0; i < ArraySize(inputs); i++)
    showStrip("js+css+tags", htmlTextStripJavascriptCssAndTags, inputs[i]);
showStrip("tags", htmlTextStripTags, "");
showStrip("js+css+tags", htmlTextStripJavascriptCssAndTags, "");
showStrip("tags", htmlTextStripTags, NULL);
showStrip("js+css+tags", htmlTextStripJavascriptCssAndTags, NULL);

carefulCheckHeap();
printf("\nheap markers intact\n");
return 0;
}
