/* chromSizes - read sequence sizes from a chrom.sizes, 2bit or bigBed file. */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "hash.h"
#include "linefile.h"
#include "localmem.h"
#include "twoBit.h"
#include "bigBed.h"
#include "sig.h"
#include "udc.h"
#include "net.h"
#include "portable.h"
#include "chromSizes.h"

static void addSize(struct hash *hash, char *fileName, char *name, long long size)
/* Add one size to the hash.  A name listed twice with the same size is fine; with a
 * different size it is an error. */
{
long long *pSize = hashFindVal(hash, name);
if (pSize != NULL)
    {
    if (*pSize != size)
        errAbort("%s lists %s twice, with sizes %lld and %lld", fileName, name, *pSize, size);
    return;
    }
lmAllocVar(hash->lm, pSize);
*pSize = size;
hashAdd(hash, name, pSize);
}

static boolean parseSize(char *s, long long *ret)
/* Parse a size, which is all digits, at most 18 of them so that it fits a long long.
 * Return FALSE if s is not one. */
{
long long val = 0;
int digits = 0;
for (; *s != 0; s++)
    {
    if (*s < '0' || *s > '9' || ++digits > 18)
        return FALSE;
    val = val * 10 + (*s - '0');
    }
*ret = val;
return digits > 0;
}

static bits32 readMagic(char *fileName)
/* Return the first four bytes of a local regular file or a URL, or 0 if there are fewer
 * than four or it is neither, such as a pipe, which must not be read from here. */
{
bits32 magic = 0;
if (hasProtocol(fileName))
    {
    struct udcFile *udc = udcFileMayOpen(fileName, NULL);
    if (udc == NULL)
        return 0;
    if (udcRead(udc, &magic, sizeof magic) != sizeof magic)
        magic = 0;
    udcFileClose(&udc);
    }
else if (isRegularFile(fileName))
    {
    FILE *f = mustOpen(fileName, "r");
    if (fread(&magic, sizeof magic, 1, f) != 1)
        magic = 0;
    carefulClose(&f);
    }
return magic;
}

static boolean isMagic(bits32 magic, bits32 sig)
/* Return TRUE if magic is sig in either byte order. */
{
return magic == sig || byteSwap32(magic) == sig;
}

struct hash *chromSizesRead(char *fileName)
/* Read sequence sizes into a hash keyed by sequence name, whose values are long long *.
 * The file may be a 2bit file, a bigBed file, or a chrom.sizes text file (possibly gzipped)
 * with a name and a size on each line; further columns, blank lines and # comments are
 * ignored.  It may be a local file or a URL.  A bigBed lists only the sequences that have
 * items.  Aborts on a size that is not a number, or on a name listed twice with two
 * different sizes.  Free with hashFree. */
{
struct hash *hash = hashNew(16);
bits32 magic = readMagic(fileName);
if (isMagic(magic, twoBitSig))
    {
    struct twoBitFile *tbf = twoBitOpen(fileName);
    struct twoBitIndex *index;
    for (index = tbf->indexList; index != NULL; index = index->next)
        {
        /* twoBitSeqSize returns an int, but the file holds an unsigned 32-bit size. */
        bits32 size = twoBitSeqSize(tbf, index->name);
        addSize(hash, fileName, index->name, size);
        }
    twoBitClose(&tbf);
    }
else if (isMagic(magic, bigBedSig))
    {
    struct bbiFile *bbi = bigBedFileOpen(fileName);
    struct bbiChromInfo *chrom, *chromList = bbiChromList(bbi);
    for (chrom = chromList; chrom != NULL; chrom = chrom->next)
        addSize(hash, fileName, chrom->name, chrom->size);
    bbiChromInfoFreeList(&chromList);
    bigBedFileClose(&bbi);
    }
else
    {
    /* Not netLineFileOpen() for a local name: it does not know the name "stdin". */
    struct lineFile *lf = hasProtocol(fileName) ? netLineFileOpen(fileName) :
                                                  lineFileOpen(fileName, TRUE);
    char *line, *row[2];
    while (lineFileNextReal(lf, &line))
        {
        long long size;
        if (chopByWhite(line, row, ArraySize(row)) < 2)
            errAbort("%s line %d: expecting a name and a size", fileName, lf->lineIx);
        if (!parseSize(row[1], &size))
            errAbort("%s line %d: size '%s' is not a number", fileName, lf->lineIx, row[1]);
        addSize(hash, fileName, row[0], size);
        }
    lineFileClose(&lf);
    }
return hash;
}

long long chromSizesFind(struct hash *sizes, char *name)
/* Return the size of name from a chromSizesRead hash, or -1 if it is not there. */
{
long long *size = hashFindVal(sizes, name);
return (size == NULL) ? -1 : *size;
}
