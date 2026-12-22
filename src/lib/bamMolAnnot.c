/* bamMolAnnot - molecular annotations on BAM reads: intervals along a single molecule, such as
 * the nucleosomes and methylation sensitive patches (MSPs) that fibertools calls on Fiber-seq
 * reads.  Ported from IGV's org.igv.alignment.fiberseq.MolecularAnnotations.
 *
 * Two tag encodings are supported.  The molecular annotation tags (Ma:Z and Aq:B:C, or the
 * all-uppercase MA and AQ) hold "readLength;type[strand][qualities]:start-length,..." sections
 * with 1-based starts, where each quality letter (P or Q) takes one Aq value per annotation.
 * FIRE qualities are carried by "fire" entries that duplicate the MSPs called as FIREs.  Other
 * types (e.g. footprints) are kept under their own names, with their first quality.  The legacy
 * tags hold 0-based parallel arrays: ns/nl (nucleosome starts and lengths) and as/al/aq (MSP
 * starts, lengths and FIRE qualities).
 *
 * In both encodings coordinates are in the original molecule's orientation, so for
 * reverse-strand alignments an interval [s, s+l) is [L-(s+l), L-s) of the stored read sequence,
 * where L is its length. */

#include "common.h"
#include "bamMolAnnot.h"
#include <limits.h>

struct maFire
/* A fire entry of an Ma tag: an MSP called as a FIRE, and its quality. */
    {
    int start, len, qual;
    };

static int maFireCmp(const void *va, const void *vb)
/* Compare two fire entries by start, then length. */
{
const struct maFire *a = va, *b = vb;
if (a->start != b->start)
    return (a->start < b->start) ? -1 : 1;
if (a->len != b->len)
    return (a->len < b->len) ? -1 : 1;
return 0;
}

static boolean parseIntStrict(char *s, int *ret)
/* Parse a whole string as a signed int, as Java's Integer.parseInt does.  Return FALSE if it is
 * empty, has a non-digit or does not fit an int. */
{
char *p = s;
if (*p == '-' || *p == '+')
    p++;
if (!isdigit(*p))
    return FALSE;
long long val = 0;
for (; *p != 0; p++)
    {
    if (!isdigit(*p))
        return FALSE;
    val = val * 10 + (*p - '0');
    if (val > INT_MAX)
        return FALSE;
    }
*ret = (s[0] == '-') ? -val : val;
return TRUE;
}

static char *cutAt(char **pS, char c)
/* Return the text up to the next c and advance *pS past it, or NULL once the string is used up.
 * Overwrites c with a 0. */
{
char *s = *pS;
if (s == NULL)
    return NULL;
char *e = strchr(s, c);
if (e != NULL)
    {
    *e = 0;
    *pS = e + 1;
    }
else
    *pS = NULL;
return s;
}

static boolean toReference(struct bamMaBlock *blocks, int blockCount, int qStart, int qEnd,
                           int *retStart, int *retEnd)
/* Lift the read interval [qStart, qEnd) to the reference using the aligned blocks, spanning
 * any deletions or insertions inside it.  Return FALSE if no aligned base falls in it. */
{
int tStart = -1, tEnd = -1;
int i;
for (i = 0; i < blockCount; i++)
    {
    struct bamMaBlock *b = &blocks[i];
    int bqEnd = b->qStart + b->size;
    if (bqEnd <= qStart || b->qStart >= qEnd)
        continue;
    if (tStart < 0)
        tStart = b->tStart + max(qStart, b->qStart) - b->qStart;
    tEnd = b->tStart + min(qEnd, bqEnd) - b->qStart;
    }
if (tStart < 0)
    return FALSE;
*retStart = tStart;
*retEnd = tEnd;
return TRUE;
}

static struct bamMaInterval *maIntervalNew(char *type)
/* Allocate an interval.  nuc and msp point at constant strings, any other type name is stored
 * in the same allocation, so slFreeList frees it with the interval. */
{
struct bamMaInterval *iv;
if (sameString(type, BAM_MA_NUC))
    {
    AllocVar(iv);
    iv->type = BAM_MA_NUC;
    }
else if (sameString(type, BAM_MA_MSP))
    {
    AllocVar(iv);
    iv->type = BAM_MA_MSP;
    }
else
    {
    iv = needMem(sizeof(*iv) + strlen(type) + 1);
    iv->type = (char *)(iv + 1);
    strcpy(iv->type, type);
    }
return iv;
}

static void liftIntervals(struct bamMaInterval **pList, char *type, int *starts, int startCount,
                          int *lens, int lenCount, int *quals, int qualCount, int readLength,
                          boolean isRc, struct bamMaBlock *blocks, int blockCount,
                          int winStart, int winEnd)
/* Lift read intervals to the reference and add the ones overlapping [winStart, winEnd) to
 * *pList.  Intervals outside the read or wholly inside a soft clip are skipped. */
{
if (starts == NULL || lens == NULL || startCount != lenCount)
    return;
int i;
for (i = 0; i < startCount; i++)
    {
    long long start = starts[i];
    long long end = start + lens[i];
    if (isRc)
        {
        long long flippedStart = readLength - end;
        end = readLength - start;
        start = flippedStart;
        }
    if (start < 0 || end > readLength || start >= end)
        continue;
    int tStart, tEnd;
    if (!toReference(blocks, blockCount, start, end, &tStart, &tEnd))
        continue;
    if (tEnd <= winStart || tStart >= winEnd)
        continue;
    struct bamMaInterval *iv = maIntervalNew(type);
    iv->start = tStart;
    iv->end = tEnd;
    iv->qual = (quals != NULL && i < qualCount) ? quals[i] : 0;
    slAddHead(pList, iv);
    }
}

static struct bamMaInterval *buildList(int *ns, int nsCount, int *nl, int nlCount,
                                       int *as, int asCount, int *al, int alCount,
                                       int *aq, int aqCount, int readLength, boolean isRc,
                                       struct bamMaBlock *blocks, int blockCount,
                                       int winStart, int winEnd)
/* Lift nucleosomes and MSPs, nucleosomes first in the list. */
{
if (readLength <= 0)
    return NULL;
struct bamMaInterval *list = NULL;
liftIntervals(&list, BAM_MA_NUC, ns, nsCount, nl, nlCount, NULL, 0, readLength, isRc,
              blocks, blockCount, winStart, winEnd);
liftIntervals(&list, BAM_MA_MSP, as, asCount, al, alCount, aq, aqCount, readLength, isRc,
              blocks, blockCount, winStart, winEnd);
slReverse(&list);
return list;
}

struct bamMaInterval *bamMaFromArrays(int *ns, int nsCount, int *nl, int nlCount,
                                      int *as, int asCount, int *al, int alCount,
                                      int *aq, int aqCount, int readLength, boolean isRc,
                                      struct bamMaBlock *blocks, int blockCount)
/* Lift the legacy ns/nl/as/al/aq arrays (0-based starts and lengths) to the reference.
 * Any array may be NULL. */
{
return buildList(ns, nsCount, nl, nlCount, as, asCount, al, alCount, aq, aqCount, readLength,
                 isRc, blocks, blockCount, INT_MIN, INT_MAX);
}

static struct bamMaInterval *maParse(char *ma, int *aq, int aqCount, int seqLength,
                                     boolean isRc, struct bamMaBlock *blocks, int blockCount,
                                     int winStart, int winEnd)
/* Parse an Ma tag value, see bamMaFromMaString. */
{
// Every annotation takes at least four characters ("1-1,"), so this bounds the counts
int maxCount = strlen(ma) / 4 + 1;
int *nucStart, *nucLen, *mspStart, *mspLen, *mspQual, *otherStart, *otherLen, *otherQual;
char **otherType;
struct maFire *fires;
AllocArray(nucStart, maxCount);
AllocArray(nucLen, maxCount);
AllocArray(mspStart, maxCount);
AllocArray(mspLen, maxCount);
AllocArray(mspQual, maxCount);
AllocArray(otherStart, maxCount);
AllocArray(otherLen, maxCount);
AllocArray(otherQual, maxCount);
AllocArray(otherType, maxCount);
AllocArray(fires, maxCount);
int nucCount = 0, mspCount = 0, fireCount = 0, otherCount = 0;
struct bamMaInterval *list = NULL;
boolean ok = FALSE;
char *dup = cloneString(ma);
char *rest = dup;
int readLength = 0;
if (!parseIntStrict(cutAt(&rest, ';'), &readLength))
    goto done;
int aqIx = 0;
char *section;
while ((section = cutAt(&rest, ';')) != NULL)
    {
    if (section[0] == 0)
        continue;
    char *colon = strchr(section, ':');
    if (colon == NULL)
        goto done;
    *colon = 0;
    int strandIx = strcspn(section, "+-.");
    if (strandIx == 0 || section[strandIx] == 0)
        goto done;
    char *qualSpec = section + strandIx + 1;
    if (qualSpec[strspn(qualSpec, "PQ")] != 0)
        goto done;
    int qualCount = strlen(qualSpec);
    section[strandIx] = 0;
    char *type = section;
    char *positions = colon + 1;
    char *pos;
    while ((pos = cutAt(&positions, ',')) != NULL)
        {
        if (pos[0] == 0)
            continue;
        char *dash = strchr(pos, '-');
        if (dash == NULL)
            goto done;
        *dash = 0;
        int start, len;
        if (!parseIntStrict(pos, &start) || !parseIntStrict(dash + 1, &len))
            goto done;
        start -= 1;
        if (start < 0 || len < 0)
            goto done;
        int qual = 0;
        if (qualCount > 0)
            {
            if (aq == NULL || aqIx + qualCount > aqCount)
                goto done;
            // fibertools types carry a single quality; use the first
            qual = aq[aqIx];
            aqIx += qualCount;
            }
        if (sameString(type, "nuc"))
            {
            nucStart[nucCount] = start;
            nucLen[nucCount++] = len;
            }
        else if (sameString(type, "msp"))
            {
            mspStart[mspCount] = start;
            mspLen[mspCount] = len;
            mspQual[mspCount++] = qual;
            }
        else if (sameString(type, "fire"))
            {
            fires[fireCount].start = start;
            fires[fireCount].len = len;
            fires[fireCount++].qual = qual;
            }
        else
            {
            otherStart[otherCount] = start;
            otherLen[otherCount] = len;
            otherQual[otherCount] = qual;
            otherType[otherCount++] = type;  // points into dup, copied when lifted
            }
        }
    }
if (seqLength > 0 && seqLength != readLength)
    goto done;
ok = TRUE;

// FIRE entries are copies of the MSPs called as FIREs; other MSPs keep their own quality
if (fireCount > 0)
    {
    qsort(fires, fireCount, sizeof(fires[0]), maFireCmp);
    int i;
    for (i = 0; i < mspCount; i++)
        {
        struct maFire key = {mspStart[i], mspLen[i], 0};
        struct maFire *fire = bsearch(&key, fires, fireCount, sizeof(fires[0]), maFireCmp);
        if (fire != NULL)
            mspQual[i] = fire->qual;
        }
    }

done:
if (ok)
    {
    list = buildList(nucStart, nucCount, nucLen, nucCount, mspStart, mspCount, mspLen, mspCount,
                     mspQual, mspCount, readLength, isRc, blocks, blockCount, winStart, winEnd);
    // other types after nucleosomes and MSPs, in tag order
    struct bamMaInterval *others = NULL;
    int i;
    for (i = 0; i < otherCount; i++)
        liftIntervals(&others, otherType[i], &otherStart[i], 1, &otherLen[i], 1, &otherQual[i], 1,
                      readLength, isRc, blocks, blockCount, winStart, winEnd);
    slReverse(&others);
    list = slCat(list, others);
    }
freeMem(dup);
freeMem(nucStart);
freeMem(nucLen);
freeMem(mspStart);
freeMem(mspLen);
freeMem(mspQual);
freeMem(otherStart);
freeMem(otherLen);
freeMem(otherQual);
freeMem(otherType);
freeMem(fires);
return list;
}

struct bamMaInterval *bamMaFromMaString(char *ma, int *aq, int aqCount, int seqLength,
                                        boolean isRc, struct bamMaBlock *blocks, int blockCount)
/* Parse an Ma tag value with its Aq qualities and lift it to the reference.  seqLength is the
 * length of the stored read sequence, 0 if absent.  Returns NULL for a malformed tag or one
 * whose read length disagrees with seqLength. */
{
return maParse(ma, aq, aqCount, seqLength, isRc, blocks, blockCount, INT_MIN, INT_MAX);
}

static char *tagString(const bam1_t *bam, char *tag)
/* Return the value of a Z tag, or NULL if it is missing or has another type. */
{
uint8_t *s = bam_aux_get(bam, tag);
if (s == NULL || *s != 'Z')
    return NULL;
return bam_aux2Z(s);
}

static int *tagIntArray(const bam1_t *bam, char *tag, int *retCount)
/* Return the values of a B array tag, or NULL if it is missing or has another type. */
{
*retCount = 0;
uint8_t *s = bam_aux_get(bam, tag);
if (s == NULL || *s != 'B')
    return NULL;
uint32_t count = bam_auxB_len(s);
int *vals;
AllocArray(vals, count + 1);
uint32_t i;
for (i = 0; i < count; i++)
    vals[i] = bam_auxB2i(s, i);
*retCount = count;
return vals;
}

boolean bamMaHasTags(const bam1_t *bam)
/* Return TRUE if the read carries molecular annotation tags in either encoding. */
{
return tagString(bam, "MA") != NULL || tagString(bam, "Ma") != NULL ||
       bam_aux_get(bam, "ns") != NULL || bam_aux_get(bam, "as") != NULL;
}

static struct bamMaBlock *blocksFromCigar(const bam1_t *bam, int *retCount)
/* Return the aligned blocks of a read, with read offsets that count soft clips. */
{
const bam1_core_t *core = &bam->core;
uint32_t *cigar = bam_get_cigar(bam);
struct bamMaBlock *blocks;
AllocArray(blocks, core->n_cigar + 1);
int count = 0, tPos = core->pos, qPos = 0;
int i;
for (i = 0; i < core->n_cigar; i++)
    {
    int op = bam_cigar_op(cigar[i]);
    int n = bam_cigar_oplen(cigar[i]);
    switch (op)
        {
        case BAM_CMATCH:
        case BAM_CEQUAL:
        case BAM_CDIFF:
            blocks[count].tStart = tPos;
            blocks[count].qStart = qPos;
            blocks[count].size = n;
            count++;
            tPos += n;
            qPos += n;
            break;
        case BAM_CINS:
        case BAM_CSOFT_CLIP:
            qPos += n;
            break;
        case BAM_CDEL:
        case BAM_CREF_SKIP:
            tPos += n;
            break;
        default:  // hard clip, padding
            break;
        }
    }
*retCount = count;
return blocks;
}

struct bamMaInterval *bamMaFromBam(const bam1_t *bam, int winStart, int winEnd)
/* Return the annotations of a read that overlap [winStart, winEnd): nucleosomes, then MSPs,
 * then the other types in tag order.  NULL if it has none or its tags are malformed or stale
 * (the read changed after it was annotated).  Free with slFreeList. */
{
char *ma = tagString(bam, "MA");
char *aqTag = "AQ";
if (ma == NULL)
    {
    ma = tagString(bam, "Ma");
    aqTag = "Aq";
    }
if (ma == NULL && bam_aux_get(bam, "ns") == NULL && bam_aux_get(bam, "as") == NULL)
    return NULL;

boolean isRc = bamIsRc(bam);
int seqLength = bam->core.l_qseq;
int blockCount;
struct bamMaBlock *blocks = blocksFromCigar(bam, &blockCount);
struct bamMaInterval *list = NULL;
if (ma != NULL)
    {
    int aqCount;
    int *aq = tagIntArray(bam, aqTag, &aqCount);
    list = maParse(ma, aq, aqCount, seqLength, isRc, blocks, blockCount, winStart, winEnd);
    freeMem(aq);
    }
else
    {
    int nsCount, nlCount, asCount, alCount, aqCount;
    int *ns = tagIntArray(bam, "ns", &nsCount);
    int *nl = tagIntArray(bam, "nl", &nlCount);
    int *as = tagIntArray(bam, "as", &asCount);
    int *al = tagIntArray(bam, "al", &alCount);
    int *aq = tagIntArray(bam, "aq", &aqCount);
    list = buildList(ns, nsCount, nl, nlCount, as, asCount, al, alCount, aq, aqCount,
                     seqLength, isRc, blocks, blockCount, winStart, winEnd);
    freeMem(ns);
    freeMem(nl);
    freeMem(as);
    freeMem(al);
    freeMem(aq);
    }
freeMem(blocks);
return list;
}
