/* bamMolAnnotTest - test the molecular annotation (Ma tag) parser and its lift to the reference.
 * The cases are ported from IGV's MolecularAnnotationsTest.java. */

#include "common.h"
#include "dystring.h"
#include "bamMolAnnot.h"
#include <limits.h>

static int failCount = 0;

/* A read of length 20 aligned as 20M at reference 100 */
static struct bamMaBlock full[] = {{100, 0, 20}};

static char *fmt(struct bamMaInterval *list)
/* Format a list as type:start-end:qual,... for comparison, with n for nuc and m for msp.  NULL
 * is "NULL". */
{
if (list == NULL)
    return cloneString("NULL");
struct dyString *dy = dyStringNew(0);
struct bamMaInterval *iv;
for (iv = list; iv != NULL; iv = iv->next)
    {
    char *type = iv->type;
    if (sameString(type, BAM_MA_NUC))
        type = "n";
    else if (sameString(type, BAM_MA_MSP))
        type = "m";
    dyStringPrintf(dy, "%s%s:%d-%d:%d", (iv == list ? "" : ","), type, iv->start, iv->end,
                   iv->qual);
    }
return dyStringCannibalize(&dy);
}

static void check(char *name, struct bamMaInterval *list, char *expected)
/* Compare a result with what is expected and report. */
{
char *got = fmt(list);
if (sameString(got, expected))
    printf("ok   %s\n", name);
else
    {
    printf("FAIL %s: expected %s, got %s\n", name, expected, got);
    failCount++;
    }
freeMem(got);
slFreeList(&list);
}

static struct bamMaInterval *ma(char *tag, int *aq, int aqCount, int seqLength, boolean isRc)
/* Parse an Ma tag against the 20M block. */
{
return bamMaFromMaString(tag, aq, aqCount, seqLength, isRc, full, ArraySize(full));
}

static void dumpBam(char *fileName)
/* Print a summary of the annotations of every mapped read in a BAM file: counts, the first
 * nucleosome and MSP in molecule order, and every FIRE. */
{
samFile *sf = sam_open(fileName, "r");
if (sf == NULL)
    errAbort("Can't open %s", fileName);
bam_hdr_t *hdr = sam_hdr_read(sf);
bam1_t *bam = bam_init1();
long nucTotal = 0, mspTotal = 0, fireTotal = 0, readCount = 0;
while (sam_read1(sf, hdr, bam) >= 0)
    {
    if ((bam->core.flag & BAM_FUNMAP) || !bamMaHasTags(bam))
        continue;
    readCount++;
    struct bamMaInterval *list = bamMaFromBam(bam, 0, INT_MAX), *iv;
    struct bamMaInterval *firstNuc = NULL, *firstMsp = NULL;
    int nucCount = 0, mspCount = 0;
    struct dyString *fires = dyStringNew(0);
    for (iv = list; iv != NULL; iv = iv->next)
        {
        if (sameString(iv->type, BAM_MA_NUC))
            {
            nucCount++;
            if (firstNuc == NULL)
                firstNuc = iv;
            }
        else
            {
            mspCount++;
            if (firstMsp == NULL)
                firstMsp = iv;
            if (iv->qual > 0)
                {
                dyStringPrintf(fires, " %d-%d:%d", iv->start, iv->end, iv->qual);
                fireTotal++;
                }
            }
        }
    nucTotal += nucCount;
    mspTotal += mspCount;
    printf("%s %c nuc=%d msp=%d", bam_get_qname(bam), bamIsRc(bam) ? '-' : '+', nucCount,
           mspCount);
    if (firstNuc)
        printf(" firstNuc=%d-%d", firstNuc->start, firstNuc->end);
    if (firstMsp)
        printf(" firstMsp=%d-%d", firstMsp->start, firstMsp->end);
    printf(" fires:%s\n", fires->string);
    dyStringFree(&fires);
    slFreeList(&list);
    }
printf("%s: reads=%ld nuc=%ld msp=%ld fire=%ld\n", fileName, readCount, nucTotal, mspTotal,
       fireTotal);
bam_destroy1(bam);
bam_hdr_destroy(hdr);
sam_close(sf);
}

int main(int argc, char *argv[])
{
if (argc > 1)
    {
    /* With BAM files as arguments, summarize their annotations instead */
    int i;
    for (i = 1; i < argc; i++)
        dumpBam(argv[i]);
    return 0;
    }
/* legacy arrays */
int ns[] = {2}, nl[] = {5};
check("forwardStrand", bamMaFromArrays(ns, 1, nl, 1, NULL, 0, NULL, 0, NULL, 0, 20, FALSE,
                                       full, 1), "n:102-107:0");
check("reverseStrandIsFlippedAcrossReadLength",
      bamMaFromArrays(ns, 1, nl, 1, NULL, 0, NULL, 0, NULL, 0, 20, TRUE, full, 1), "n:113-118:0");

/* 3S17M aligned at 100: read index 3 is reference 100, so read [13,18) is reference [110,115) */
struct bamMaBlock clipped[] = {{100, 3, 17}};
check("reverseStrandWithLeadingSoftClip",
      bamMaFromArrays(ns, 1, nl, 1, NULL, 0, NULL, 0, NULL, 0, 20, TRUE, clipped, 1),
      "n:110-115:0");

/* 10M5D10M at 100: read [8,12) covers reference 108-109 and 115-116 */
struct bamMaBlock del[] = {{100, 0, 10}, {115, 10, 10}};
int ns2[] = {8}, nl2[] = {4};
check("intervalSpansDeletion",
      bamMaFromArrays(ns2, 1, nl2, 1, NULL, 0, NULL, 0, NULL, 0, 20, FALSE, del, 2),
      "n:108-117:0");

int as[] = {0, 10}, al[] = {4, 5}, aq[] = {0, 200};
check("mspQuality", bamMaFromArrays(NULL, 0, NULL, 0, as, 2, al, 2, aq, 2, 20, FALSE, full, 1),
      "m:100-104:0,m:110-115:200");

/* Interval entirely within a soft clip, one past the read end, and mismatched MSP arrays */
int ns3[] = {0, 18, 5}, nl3[] = {3, 5, 2}, as3[] = {1, 2}, al3[] = {1};
check("unusableIntervalsAreSkipped",
      bamMaFromArrays(ns3, 3, nl3, 3, as3, 2, al3, 1, NULL, 0, 20, FALSE, clipped, 1),
      "n:102-104:0");

check("noTagsReturnsNull",
      bamMaFromArrays(NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, 20, FALSE, full, 1), "NULL");

/* Ma tags: starts are 1-based, nucleosome 3-5 is legacy ns=2, nl=5 */
int as4[] = {10}, al4[] = {5};
check("maTagMatchesLegacyTags+", ma("20;nuc.:3-5;msp.:11-5", NULL, 0, 20, FALSE),
      fmt(bamMaFromArrays(ns, 1, nl, 1, as4, 1, al4, 1, NULL, 0, 20, FALSE, full, 1)));
check("maTagMatchesLegacyTags-", ma("20;nuc.:3-5;msp.:11-5", NULL, 0, 20, TRUE),
      fmt(bamMaFromArrays(ns, 1, nl, 1, as4, 1, al4, 1, NULL, 0, 20, TRUE, full, 1)));
check("maReverse", ma("20;nuc.:3-5", NULL, 0, 20, TRUE), "n:113-118:0");
check("maReadLengthIsTheFrameWithoutSequence", ma("20;nuc.:3-5", NULL, 0, 0, TRUE),
      "n:113-118:0");
check("staleMaReadLengthIsIgnored", ma("21;nuc.:3-5", NULL, 0, 20, FALSE), "NULL");

int aq200[] = {200};
check("fireQualityOverlaysMatchingMsp", ma("20;msp.:1-4,11-5;fire.Q:11-5", aq200, 1, 20, FALSE),
      "m:100-104:0,m:110-115:200");

/* ctcf takes two qualities per annotation and fiberseq_callable none, so msp's quality is the
 * fifth value.  A type split over several sections accumulates. */
int aq5[] = {1, 2, 3, 4, 77};
check("qualitiesAreConsumedAcrossAllSections",
      ma("20;ctcf+PQ:1-2,5-2;fiberseq_callable.:1-20;msp.Q:11-5;nuc-:3-2;nuc+:15-2", aq5, 5,
         20, FALSE),
      "n:102-104:0,n:114-116:0,m:110-115:77,ctcf:100-102:1,ctcf:104-106:3,"
      "fiberseq_callable:100-120:0");

/* Types other than nuc, msp and fire keep their name and first quality, after nucleosomes and
 * MSPs, and are flipped on the reverse strand like the others. */
int aqFp[] = {50, 60, 70};
check("otherTypeKept", ma("20;footprint+Q:3-2,8-1;nuc.:11-5;msp.Q:1-2", aqFp, 3, 20, FALSE),
      "n:110-115:0,m:100-102:70,footprint:102-104:50,footprint:107-108:60");
check("otherTypeReverse", ma("20;footprint+Q:3-2,8-1;nuc.:11-5;msp.Q:1-2", aqFp, 3, 20, TRUE),
      "n:105-110:0,m:118-120:70,footprint:116-118:50,footprint:112-113:60");

int aq10[] = {10};
check("wellFormed", ma("20;msp.:11-5", aq10, 1, 20, FALSE), "m:110-115:0");
char *malformed[] = {
    "",
    "x;msp.:11-5",                      // read length
    "20;msp.:11-5;nuc:3-5",             // no strand
    "20;msp.:11-5;.:3-5",               // no type name
    "20;msp.:11-5;nuc.:3",              // no inline length
    "20;msp.:11-5;nuc.:0-5",            // start is 1-based
    "20;msp.:11-5;nuc.:3--5",           // negative length
    "20;msp.:11-5;nuc.X:3-5",           // unknown quality letter
    "20;msp.:11-5;fire.QQ:11-5",        // too few qualities
    };
int i;
for (i = 0; i < ArraySize(malformed); i++)
    {
    char name[256];
    safef(name, sizeof(name), "malformed '%s'", malformed[i]);
    check(name, ma(malformed[i], aq10, 1, 20, FALSE), "NULL");
    }
check("fireWithoutAq", ma("20;msp.:11-5;fire.Q:11-5", NULL, 0, 20, FALSE), "NULL");

if (failCount > 0)
    errAbort("%d bamMolAnnot tests failed", failCount);
return 0;
}
