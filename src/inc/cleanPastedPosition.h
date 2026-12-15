/* Copyright (C) 2017 The Regents of the University of California
 *  * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

char *cleanPastedPosition(char *input);
/* Clean up text typed or pasted into a position box.  Dashes, unusual spaces and curly quotes
 * become their ASCII equivalents and every other character, e.g. a Greek or accented letter,
 * is kept.  Input is read as UTF-8, which is what browsers send, or as windows-1252 (latin1)
 * if it is not well-formed UTF-8.  Returns a newly allocated UTF-8 string. */

char *windows1252ToUtf8(char *input);
/* If input is not well-formed UTF-8, return a newly allocated copy converted from windows-1252
 * to UTF-8, the way MySQL's latin1 reads it: a byte that windows-1252 leaves unassigned becomes
 * the code point of the same value.  Return NULL if input is NULL or already UTF-8 (or ASCII). */
