/* chainValidate - report obvious problems in a chain file. */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include <limits.h>
#include "common.h"
#include "linefile.h"
#include "hash.h"
#include "options.h"
#include "obscure.h"
#include "localmem.h"
#include "memalloc.h"

void usage()
/* Explain usage and exit. */
{
errAbort(
"chainValidate - report obvious problems in a chain file\n"
"usage:\n"
"   chainValidate in.chain\n"
"The file may be compressed.  Each problem is printed on one line to stdout.\n"
"The exit status is 1 if any problem was found, 0 otherwise.\n"
"Problems reported:\n"
"   - a chain header with the wrong number of fields or a field that is not a number\n"
"   - a chain ID, size, position, block size or gap above 2147483647, which other tools\n"
"     cannot read\n"
"   - a target strand other than + or a query strand other than + or -\n"
"   - a start that is not before the end, or an end past the sequence size\n"
"   - a sequence size that differs between chains, or from a chrom.sizes file\n"
"   - block lines that do not add up to the start and end in the header\n"
"   - a block size that is not positive, or a negative gap\n"
"   - a duplicate chain ID\n"
"   - a chain that starts exactly where another chain ends on both assemblies,\n"
"     on the same strand.  Such chains should be one chain.\n"
"The last two are reported after all the others, once the whole file is read.\n"
"options:\n"
"   -tSizes=target.chrom.sizes - check target sequence sizes against this file\n"
"   -qSizes=query.chrom.sizes - check query sequence sizes against this file\n"
);
}

static struct optionSpec options[] = {
    {"tSizes", OPTION_STRING},
    {"qSizes", OPTION_STRING},
    {NULL, 0},
};

struct seqInfo
/* What we keep about one sequence name. */
    {
    long long size;             /* Size the first chain on this sequence gave. */
    int ix;                     /* Index in seqTable.names. */
    };

struct seqTable
/* The sequence names on one side of the alignment, each given a small index so
 * that the per-chain records need not hold the names. */
    {
    struct hash *hash;          /* Name to struct seqInfo. */
    char **names;               /* Indexed by seqInfo.ix; the strings belong to the hash. */
    int count, alloced;
    };

struct chainInfo
/* The chain being read.  Only one exists; it is reused for each chain. */
    {
    char id[24];                /* Chain ID as written (may be cut short), or "?" if missing. */
    long long numId;            /* Chain ID as a number, or -1 if missing or not a number. */
    long long line;             /* Line number of the chain header. */
    boolean headerOk;           /* TRUE if the header parsed and passed its own checks. */
    int tIx, qIx;               /* Sequence indexes in the target and query seqTables. */
    char qStrand;               /* + or - */
    long long tStart, tEnd, tSize;
    long long qStart, qEnd, qSize;
    long long tSum, qSum;       /* Where the blocks so far end, from tStart and qStart. */
    int blockCount;             /* Number of block lines read. */
    boolean blocksOk;           /* FALSE if any block line was bad. */
    boolean ended;              /* TRUE after the one-number last block line. */
    boolean lastLineBad;        /* TRUE if the last block line read had the wrong field count. */
    };

struct chainRec
/* What we keep about every chain until the whole file is read, for the duplicate
 * ID and abutting chain checks.  Kept small, since there may be hundreds of
 * millions of chains. */
    {
    long long id;               /* Chain ID, or -1 if missing or not a number. */
    long long tStart, tEnd, qStart, qEnd;
    long long line;             /* Line number of the chain header. */
    int tIx;                    /* Target sequence index, or -1 if the chain had a problem. */
    int qKey;                   /* Query sequence index * 2, plus 1 for the - strand. */
    };

static struct chainRec *recs = NULL;   /* Array of all kept chain records. */
static size_t recCount = 0, recAlloced = 0;

static int problemCount = 0;

/* Line number of the line being read.  lf->lineIx is an int and wraps on files of
 * more than 2^31 lines, so we count lines ourselves. */
static long long lineNum = 0;

static void problem(struct lineFile *lf, long long line, char *id, char *format, ...)
/* Print one problem line and count it.  id may be NULL. */
#if defined(__GNUC__)
__attribute__((format(printf, 4, 5)))
#endif
;

static void problem(struct lineFile *lf, long long line, char *id, char *format, ...)
/* Print one problem line and count it.  id may be NULL. */
{
va_list args;
va_start(args, format);
printf("%s line %lld", lf->fileName, line);
if (id != NULL)
    printf(" chain %s", id);
printf(": ");
vprintf(format, args);
printf("\n");
va_end(args);
problemCount++;
}

static boolean parseCount(char *s, long long *ret)
/* Parse a number that may not be negative.  Return FALSE if s is not one. */
{
if (!isAllDigits(s) || strlen(s) > 15)
    return FALSE;
*ret = atoll(s);
return TRUE;
}

static boolean parseSigned(char *s, long long *ret)
/* Parse a number that may be negative.  Return FALSE if s is not one. */
{
char *digits = (*s == '-') ? s + 1 : s;
if (!isAllDigits(digits) || strlen(digits) > 15)
    return FALSE;
*ret = atoll(s);
return TRUE;
}

static boolean checkMax(struct lineFile *lf, long long line, char *id, char *what,
    long long val)
/* Report a number other chain readers cannot hold, since they keep it in an int.
 * Return FALSE if it is too large. */
{
if (val > INT_MAX)
    {
    problem(lf, line, id, "%s %lld is above %d, the largest number other tools can read",
        what, val, INT_MAX);
    return FALSE;
    }
return TRUE;
}

static boolean isNumber(char *s)
/* Return TRUE if all of s is a number, as a chain score is written. */
{
char *end;
strtod(s, &end);
return end != s && *end == 0;
}

static void formatId(char *buf, int bufSize, long long id)
/* Write a numeric chain ID as text, or "?" if there is none. */
{
if (id < 0)
    safecpy(buf, bufSize, "?");
else
    safef(buf, bufSize, "%lld", id);
}

static struct hash *readSizes(char *fileName)
/* Read a chrom.sizes file into a hash of long long values keyed by sequence name. */
{
struct hash *hash = hashNew(0);
struct lineFile *lf = lineFileOpen(fileName, TRUE);
char *row[2];
while (lineFileRow(lf, row))
    {
    long long *size;
    lmAllocVar(hash->lm, size);
    if (!parseCount(row[1], size))
        errAbort("%s line %d: size '%s' is not a number", fileName, lf->lineIx, row[1]);
    hashAdd(hash, row[0], size);
    }
lineFileClose(&lf);
return hash;
}

static int checkSize(struct lineFile *lf, struct chainInfo *ci, char *side, char *name,
    long long size, struct hash *sizesFromFile, struct seqTable *seen, struct lm *lm)
/* Check one sequence size against the chrom.sizes file, if given, and against the
 * size the first chain on this sequence gave.  Return the sequence index. */
{
if (sizesFromFile != NULL)
    {
    long long *fileSize = hashFindVal(sizesFromFile, name);
    if (fileSize == NULL)
        problem(lf, ci->line, ci->id, "%s sequence %s is not in the %s sizes file",
            side, name, side);
    else if (*fileSize != size)
        problem(lf, ci->line, ci->id, "%s size of %s is %lld, the sizes file says %lld",
            side, name, size, *fileSize);
    }
struct seqInfo *si = hashFindVal(seen->hash, name);
if (si == NULL)
    {
    lmAllocVar(lm, si);
    si->size = size;
    si->ix = seen->count;
    struct hashEl *hel = hashAdd(seen->hash, name, si);
    if (seen->count == seen->alloced)
        {
        int newAlloced = (seen->alloced == 0) ? 1024 : 2 * seen->alloced;
        ExpandArray(seen->names, seen->alloced, newAlloced);
        seen->alloced = newAlloced;
        }
    seen->names[seen->count++] = hel->name;
    }
else if (si->size != size)
    problem(lf, ci->line, ci->id, "%s size of %s is %lld, an earlier chain said %lld",
        side, name, size, si->size);
return si->ix;
}

static void parseHeader(struct lineFile *lf, char **row, int wordCount, struct chainInfo *ci,
    struct hash *tSizes, struct hash *qSizes, struct seqTable *tSeen, struct seqTable *qSeen,
    struct lm *lm)
/* Parse and check a chain header line into ci.  ci is always filled in, so the block
 * lines after a bad header are still read and skipped. */
{
ZeroVar(ci);
ci->line = lineNum;
safecpy(ci->id, sizeof ci->id, "?");
ci->numId = -1;
ci->blocksOk = TRUE;
if (wordCount == 13)
    snprintf(ci->id, sizeof ci->id, "%s", row[12]);
if (wordCount != 12 && wordCount != 13)
    {
    problem(lf, ci->line, NULL, "chain header has %d fields, expecting 12 or 13", wordCount);
    return;
    }
boolean ok = TRUE;
if (wordCount == 13)
    {
    if (!parseCount(row[12], &ci->numId))
        {
        ci->numId = -1;
        problem(lf, ci->line, ci->id, "chain ID is not a number");
        ok = FALSE;
        }
    else if (!checkMax(lf, ci->line, ci->id, "chain ID", ci->numId))
        ok = FALSE;     /* numId is kept, so the duplicate check still sees it */
    }
if (!isNumber(row[1]))
    {
    problem(lf, ci->line, ci->id, "score '%s' is not a number", row[1]);
    ok = FALSE;
    }
if (!parseCount(row[3], &ci->tSize) || !parseCount(row[5], &ci->tStart)
    || !parseCount(row[6], &ci->tEnd))
    {
    problem(lf, ci->line, ci->id, "target size, start or end is not a number");
    ok = FALSE;
    }
if (!parseCount(row[8], &ci->qSize) || !parseCount(row[10], &ci->qStart)
    || !parseCount(row[11], &ci->qEnd))
    {
    problem(lf, ci->line, ci->id, "query size, start or end is not a number");
    ok = FALSE;
    }
if (!sameString(row[4], "+"))
    {
    problem(lf, ci->line, ci->id, "target strand is '%s', expecting +", row[4]);
    ok = FALSE;
    }
if (!sameString(row[9], "+") && !sameString(row[9], "-"))
    {
    problem(lf, ci->line, ci->id, "query strand is '%s', expecting + or -", row[9]);
    ok = FALSE;
    }
if (!ok)
    return;
if (!checkMax(lf, ci->line, ci->id, "target size", ci->tSize)
    || !checkMax(lf, ci->line, ci->id, "query size", ci->qSize))
    return;
char *tName = row[2], *qName = row[7];
ci->qStrand = row[9][0];
if (ci->tStart >= ci->tEnd)
    {
    problem(lf, ci->line, ci->id, "target start %lld is not before target end %lld",
        ci->tStart, ci->tEnd);
    ok = FALSE;
    }
if (ci->qStart >= ci->qEnd)
    {
    problem(lf, ci->line, ci->id, "query start %lld is not before query end %lld",
        ci->qStart, ci->qEnd);
    ok = FALSE;
    }
if (ci->tEnd > ci->tSize)
    {
    problem(lf, ci->line, ci->id, "target end %lld is past the end of %s (size %lld)",
        ci->tEnd, tName, ci->tSize);
    ok = FALSE;
    }
if (ci->qEnd > ci->qSize)
    {
    problem(lf, ci->line, ci->id, "query end %lld is past the end of %s (size %lld)",
        ci->qEnd, qName, ci->qSize);
    ok = FALSE;
    }
ci->tIx = checkSize(lf, ci, "target", tName, ci->tSize, tSizes, tSeen, lm);
ci->qIx = checkSize(lf, ci, "query", qName, ci->qSize, qSizes, qSeen, lm);
ci->tSum = ci->tStart;
ci->qSum = ci->qStart;
ci->headerOk = ok;
}

static void parseBlock(struct lineFile *lf, char **row, int wordCount, struct chainInfo *ci)
/* Parse and check one block line of the current chain. */
{
if (ci->ended)
    {
    problem(lf, lineNum, ci->id, "block line after the last block (the one with one number)");
    ci->blocksOk = FALSE;
    return;
    }
ci->blockCount++;
if (wordCount != 1 && wordCount != 3)
    {
    problem(lf, lineNum, ci->id, "block line has %d fields, expecting 1 or 3", wordCount);
    ci->blocksOk = FALSE;
    ci->lastLineBad = TRUE;
    return;
    }
ci->lastLineBad = FALSE;
long long size, dt = 0, dq = 0;
if (!parseSigned(row[0], &size) || (wordCount == 3 &&
    (!parseSigned(row[1], &dt) || !parseSigned(row[2], &dq))))
    {
    problem(lf, lineNum, ci->id, "block line has a field that is not a number");
    ci->blocksOk = FALSE;
    ci->ended = (wordCount == 1);   // a one-field line is still the last block
    return;
    }
if (size <= 0)
    {
    problem(lf, lineNum, ci->id, "block size %lld is not positive", size);
    ci->blocksOk = FALSE;
    }
if (dt < 0 || dq < 0)
    {
    problem(lf, lineNum, ci->id, "negative gap (target %lld, query %lld)", dt, dq);
    ci->blocksOk = FALSE;
    }
if (!checkMax(lf, lineNum, ci->id, "block size", size)
    || !checkMax(lf, lineNum, ci->id, "target gap", dt)
    || !checkMax(lf, lineNum, ci->id, "query gap", dq))
    ci->blocksOk = FALSE;
ci->tSum += size + dt;
ci->qSum += size + dq;
if (wordCount == 1)
    ci->ended = TRUE;
}

static void addRec(struct chainRec *rec)
/* Append a copy of rec to the recs array. */
{
if (recCount == recAlloced)
    {
    size_t newAlloced = (recAlloced == 0) ? 1024 * 1024 : 2 * recAlloced;
    recs = needLargeMemResize(recs, newAlloced * sizeof recs[0]);
    recAlloced = newAlloced;
    }
recs[recCount++] = *rec;
}

static void finishChain(struct lineFile *lf, struct chainInfo *ci)
/* Check that the blocks of a chain agree with its header.  Keep a record of the
 * chain if it is good, or if it has an ID to check for duplicates. */
{
boolean good = ci->headerOk && ci->blocksOk;
if (ci->blockCount == 0)
    {
    problem(lf, ci->line, ci->id, "chain has no block lines");
    good = FALSE;
    }
else
    {
    if (!ci->ended)
        {
        if (!ci->lastLineBad)
            problem(lf, ci->line, ci->id, "last block line has more than one number");
        good = FALSE;
        }
    boolean checkSums = good;
    if (checkSums && ci->tSum != ci->tEnd)
        {
        problem(lf, ci->line, ci->id, "blocks end at target %lld, the header says %lld",
            ci->tSum, ci->tEnd);
        good = FALSE;
        }
    if (checkSums && ci->qSum != ci->qEnd)
        {
        problem(lf, ci->line, ci->id, "blocks end at query %lld, the header says %lld",
            ci->qSum, ci->qEnd);
        good = FALSE;
        }
    }
if (!good && ci->numId < 0)
    return;
struct chainRec rec;
ZeroVar(&rec);
rec.id = ci->numId;
rec.line = ci->line;
rec.tIx = -1;
if (good)
    {
    rec.tStart = ci->tStart;
    rec.tEnd = ci->tEnd;
    rec.qStart = ci->qStart;
    rec.qEnd = ci->qEnd;
    rec.tIx = ci->tIx;
    rec.qKey = ci->qIx * 2 + (ci->qStrand == '-');
    }
addRec(&rec);
}

static int cmpLongLong(long long a, long long b)
/* Compare two long longs without overflow. */
{
return (a < b) ? -1 : ((a > b) ? 1 : 0);
}

static int recCmpId(const void *va, const void *vb)
/* Compare to sort records by ID, then line. */
{
const struct chainRec *a = va, *b = vb;
int diff = cmpLongLong(a->id, b->id);
if (diff == 0)
    diff = cmpLongLong(a->line, b->line);
return diff;
}

static int cmpPos(int aT, int aQ, long long aTPos, long long aQPos,
    int bT, int bQ, long long bTPos, long long bQPos)
/* Compare two positions given as target index, query key (index and strand) and a
 * position on each. */
{
int diff = aT - bT;
if (diff == 0)
    diff = aQ - bQ;
if (diff == 0)
    diff = cmpLongLong(aTPos, bTPos);
if (diff == 0)
    diff = cmpLongLong(aQPos, bQPos);
return diff;
}

static int recCmpStart(const void *va, const void *vb)
/* Compare to sort records by sequences, strand, then start; records of chains with
 * problems (tIx -1) sort first. */
{
const struct chainRec *a = va, *b = vb;
int diff = cmpPos(a->tIx, a->qKey, a->tStart, a->qStart,
                  b->tIx, b->qKey, b->tStart, b->qStart);
if (diff == 0)
    diff = cmpLongLong(a->line, b->line);
return diff;
}

static int endOrderCmp(const void *va, const void *vb)
/* Compare to sort indexes into recs by the record's sequences, strand, then end. */
{
const struct chainRec *a = &recs[*(const unsigned *)va];
const struct chainRec *b = &recs[*(const unsigned *)vb];
int diff = cmpPos(a->tIx, a->qKey, a->tEnd, a->qEnd,
                  b->tIx, b->qKey, b->tEnd, b->qEnd);
if (diff == 0)
    diff = cmpLongLong(a->line, b->line);
return diff;
}

static void checkDuplicateIds(struct lineFile *lf)
/* Report each chain whose ID an earlier chain already used.  Sorts recs by ID. */
{
qsort(recs, recCount, sizeof recs[0], recCmpId);
size_t i, first = 0;
for (i = 0; i < recCount; ++i)
    {
    if (recs[i].id < 0)
        {
        first = i + 1;
        continue;
        }
    if (recs[i].id != recs[first].id)
        first = i;
    else if (i != first)
        {
        char idBuf[32];
        formatId(idBuf, sizeof idBuf, recs[i].id);
        problem(lf, recs[i].line, idBuf, "duplicate chain ID, first used on line %lld",
            recs[first].line);
        }
    }
}

static void checkAbutting(struct lineFile *lf, struct seqTable *tSeen, struct seqTable *qSeen)
/* Report each chain that starts exactly where another chain ends on both assemblies.
 * Sorts recs by start, and walks them against an index sorted by end. */
{
qsort(recs, recCount, sizeof recs[0], recCmpStart);
size_t firstGood = 0;
while (firstGood < recCount && recs[firstGood].tIx < 0)
    ++firstGood;
size_t goodCount = recCount - firstGood;
if (recCount > 0xffffffffULL)   /* endOrder holds indexes into recs as unsigned */
    errAbort("too many chains (%llu) for checkAbutting", (unsigned long long)recCount);
unsigned *endOrder = needLargeMem((goodCount + 1) * sizeof endOrder[0]);
size_t i;
for (i = 0; i < goodCount; ++i)
    endOrder[i] = firstGood + i;
qsort(endOrder, goodCount, sizeof endOrder[0], endOrderCmp);

size_t s = firstGood, e = 0;
while (s < recCount && e < goodCount)
    {
    struct chainRec *start = &recs[s];
    struct chainRec *end = &recs[endOrder[e]];
    int diff = cmpPos(start->tIx, start->qKey, start->tStart, start->qStart,
                      end->tIx, end->qKey, end->tEnd, end->qEnd);
    if (diff < 0)
        ++s;
    else if (diff > 0)
        ++e;
    else
        {
        /* Report this start against every chain ending here, then go on to the next
         * start, which may match the same ends. */
        size_t e2;
        for (e2 = e; e2 < goodCount; ++e2)
            {
            struct chainRec *prev = &recs[endOrder[e2]];
            if (cmpPos(start->tIx, start->qKey, start->tStart, start->qStart,
                       prev->tIx, prev->qKey, prev->tEnd, prev->qEnd) != 0)
                break;
            char idBuf[32], prevIdBuf[32];
            formatId(idBuf, sizeof idBuf, start->id);
            formatId(prevIdBuf, sizeof prevIdBuf, prev->id);
            problem(lf, start->line, idBuf, "starts where chain %s (line %lld) ends, at target "
                "%s:%lld and query %s:%lld (%c strand); they should be one chain",
                prevIdBuf, prev->line, tSeen->names[start->tIx], start->tStart,
                qSeen->names[start->qKey / 2], start->qStart,
                (start->qKey & 1) ? '-' : '+');
            }
        ++s;
        }
    }
freeMem(endOrder);
}

void chainValidate(char *inFile, char *tSizesFile, char *qSizesFile)
/* chainValidate - report obvious problems in a chain file. */
{
struct hash *tSizes = (tSizesFile != NULL) ? readSizes(tSizesFile) : NULL;
struct hash *qSizes = (qSizesFile != NULL) ? readSizes(qSizesFile) : NULL;
struct seqTable tSeen = {hashNew(0), NULL, 0, 0};
struct seqTable qSeen = {hashNew(0), NULL, 0, 0};
struct lm *lm = lmInit(0);
struct lineFile *lf = lineFileOpen(inFile, TRUE);
struct chainInfo ci;
boolean inChain = FALSE;
long long chainCount = 0;
char *line;
char *row[14];
while (lineFileNext(lf, &line, NULL))
    {
    ++lineNum;
    line = skipLeadingSpaces(line);
    if (line[0] == 0 || line[0] == '#')
        continue;   /* blank or comment line, as lineFileNextReal skips */
    // Count all the fields first: row only holds the first few.
    int wordCount = chopByWhite(line, NULL, 0);
    chopByWhite(line, row, ArraySize(row));
    if (sameString(row[0], "chain"))
        {
        if (inChain)
            finishChain(lf, &ci);
        parseHeader(lf, row, wordCount, &ci, tSizes, qSizes, &tSeen, &qSeen, lm);
        inChain = TRUE;
        chainCount++;
        }
    else if (!inChain)
        problem(lf, lineNum, NULL, "line before the first chain header");
    else
        parseBlock(lf, row, wordCount, &ci);
    }
if (inChain)
    finishChain(lf, &ci);
checkDuplicateIds(lf);
checkAbutting(lf, &tSeen, &qSeen);
verbose(1, "%lld chains, %d problems\n", chainCount, problemCount);
freez(&recs);
lineFileClose(&lf);
}

int main(int argc, char *argv[])
/* Process command line. */
{
optionInit(&argc, argv, options);
if (argc != 2)
    usage();
/* The chain record array is one block, over the default 16 GB limit when a file has
 * more than about 300 million chains. */
setMaxAlloc((size_t)1024 * 1024 * 1024 * 1024);
chainValidate(argv[1], optionVal("tSizes", NULL), optionVal("qSizes", NULL));
return (problemCount > 0) ? 1 : 0;
}
