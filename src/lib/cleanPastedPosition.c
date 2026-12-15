/* Copyright (C) 2017 The Regents of the University of California
 *  * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "dystring.h"
#include "cleanPastedPosition.h"

static unsigned short cp1252High[32] =
/* Code points of windows-1252 bytes 0x80-0x9F, 0 where the byte is unassigned.  Bytes
 * 0xA0-0xFF are the same code point as their value. */
    {
    0x20ac, 0, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
    0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017d, 0,
    0, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
    0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0, 0x017e, 0x0178,
    };

static boolean isUtf8(unsigned char *u, int n)
/* True if every byte beyond ASCII is part of a well-formed UTF-8 character. */
{
int i = 0;
while (i < n)
    {
    if (u[i] < 0x80)
        i++;
    else
        {
        unsigned long code;
        int len = utf8CharLen(u + i, n - i, &code);
        if (len <= 0)
            return FALSE;
        i += len;
        }
    }
return TRUE;
}

static void appendUtf8(struct dyString *dy, unsigned long code)
/* Append code point code (below U+10000) as UTF-8. */
{
if (code < 0x80)
    dyStringAppendC(dy, code);
else if (code < 0x800)
    {
    dyStringAppendC(dy, 0xc0 | (code >> 6));
    dyStringAppendC(dy, 0x80 | (code & 0x3f));
    }
else
    {
    dyStringAppendC(dy, 0xe0 | (code >> 12));
    dyStringAppendC(dy, 0x80 | ((code >> 6) & 0x3f));
    dyStringAppendC(dy, 0x80 | (code & 0x3f));
    }
}

static char *asciiForCode(unsigned long code)
/* Return the ASCII stand-in for a dash, space or quote that word processors and spreadsheets
 * put into copied text, "" for an invisible character, or NULL to keep the character. */
{
if (code == 0xa0 || (code >= 0x2000 && code <= 0x200a) || code == 0x202f || code == 0x205f
    || code == 0x3000)
    return " ";
if (code == 0xad || code == 0x200b || code == 0x2060 || code == 0xfeff)
    return "";
if ((code >= 0x2010 && code <= 0x2015) || code == 0x2212 || code == 0xfe58 || code == 0xfe63
    || code == 0xff0d)
    return "-";
if ((code >= 0x2018 && code <= 0x201b) || code == 0x2032)
    return "'";
if ((code >= 0x201c && code <= 0x201f) || code == 0x2033)
    return "\"";
return NULL;
}

char *cleanPastedPosition(char *input)
/* Clean up text typed or pasted into a position box.  Dashes, unusual spaces and curly quotes
 * become their ASCII equivalents and every other character, e.g. a Greek or accented letter,
 * is kept.  Input is read as UTF-8, which is what browsers send, or as windows-1252 (latin1)
 * if it is not well-formed UTF-8.  Returns a newly allocated UTF-8 string. */
{
if (input == NULL)
    return NULL;

unsigned char *u = (unsigned char *)input;
int n = strlen(input);
boolean utf8 = isUtf8(u, n);
struct dyString *dy = dyStringNew(n);
int i = 0;
while (i < n)
    {
    unsigned long code = u[i];
    int len = 1;
    if (code < 0x80)
        {
        dyStringAppendC(dy, input[i]);
        i++;
        continue;
        }
    if (utf8)
        len = utf8CharLen(u + i, n - i, &code);
    else if (code < 0xa0)
        code = cp1252High[code - 0x80];
    char *ascii = asciiForCode(code);
    if (ascii != NULL)
        dyStringAppend(dy, ascii);
    else if (utf8)
        dyStringAppendN(dy, input + i, len);
    else if (code == 0)
        dyStringAppendC(dy, '?');
    else
        appendUtf8(dy, code);
    i += len;
    }
return dyStringCannibalize(&dy);
}

char *windows1252ToUtf8(char *input)
/* If input is not well-formed UTF-8, return a newly allocated copy converted from windows-1252
 * to UTF-8, the way MySQL's latin1 reads it: a byte that windows-1252 leaves unassigned becomes
 * the code point of the same value.  Return NULL if input is NULL or already UTF-8 (or ASCII). */
{
if (input == NULL)
    return NULL;
unsigned char *u = (unsigned char *)input;
int n = strlen(input);
if (isUtf8(u, n))
    return NULL;
struct dyString *dy = dyStringNew(n + n/2);
int i;
for (i = 0; i < n; i++)
    {
    unsigned long code = u[i];
    if (code >= 0x80 && code < 0xa0 && cp1252High[code - 0x80] != 0)
        code = cp1252High[code - 0x80];
    appendUtf8(dy, code);
    }
return dyStringCannibalize(&dy);
}
