/* bamTrack -- handlers for alignments in BAM format (produced by MAQ,
 * BWA and some other short-read alignment tools). */

/* Copyright (C) 2014 The Regents of the University of California 
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */


#include "common.h"
#include "hCommon.h"
#include "hash.h"
#include "linefile.h"
#include "htmshell.h"
#include "hui.h"
#include "jksql.h"
#include "hdb.h"
#include "hgTracks.h"
#include "cds.h"
#include "hgBam.h"
#include "wigCommon.h"
#include "knetUdc.h"
#include "udc.h"
#include "bigWarn.h"
#include "errCatch.h"
#include "hgConfig.h"
#include "bamMolAnnot.h"
#include "chromAlias.h"
#include "obscure.h"

#define TOOMANYITEMSERROR "Too many items in display (zoom in)"

struct bamTrackData
    {
    struct track *tg;
    struct hash *pairHash;
    int minAliQual;
    char *colorMode;
    char *grayMode;
    char *userTag;
    int aliQualShadeMin;
    int aliQualShadeMax;
    int baseQualShadeMin;
    int baseQualShadeMax;
    int count;
    int maxItems;
    char *groupTag;         /* Tag reads are grouped by, NULL for none. */
    char *colorTagValue;    /* Tag whose value colors reads in BAM_COLOR_MODE_TAGVAL. */
    };


static unsigned BAMMaxItems()
/* Get the maximum number of items to grab from a BAM file.  Defaults to ten thousand . */
{
static boolean set = FALSE;
static unsigned maxItems = 0;

if (!set)
    {
    char *maxItemsStr = cfgOptionDefault("BAMMaxItems", "10000");

    maxItems = sqlUnsigned(maxItemsStr);
    set = TRUE;
    }

return maxItems;
}

static struct psl *pslFromBam(const bam1_t *bam)
/* Translate BAM's numeric CIGAR encoding into PSL sufficient for cds.c (just coords,
 * no scoring info) */
{
const bam1_core_t *core = &bam->core;
struct psl *psl;
AllocVar(psl);
boolean isRc = (core->flag & BAM_FREVERSE);
psl->strand[0] = isRc ? '-' : '+';
psl->qName = cloneString(bam1_qname(bam));
psl->tName = cloneString(chromName);
unsigned blockCount = 0;
unsigned *blockSizes, *qStarts, *tStarts;
AllocArray(blockSizes, core->n_cigar);
AllocArray(qStarts, core->n_cigar);
AllocArray(tStarts, core->n_cigar);
int tPos = core->pos, qPos = 0, qLength = 0;
unsigned int *cigar = bam1_cigar(bam);
int i;
for (i = 0;  i < core->n_cigar;  i++)
    {
    char op;
    int n = bamUnpackCigarElement(cigar[i], &op);
    switch (op)
	{
	case 'X': // mismatch (gapless aligned block)
	case '=': // match (gapless aligned block)
	case 'M': // match or mismatch (gapless aligned block)
	    blockSizes[blockCount] = n;
	    qStarts[blockCount] = qPos;
	    tStarts[blockCount] = tPos;
	    blockCount++;
	    tPos += n;
	    qPos += n;
	    qLength += n;
	    break;
	case 'I': // inserted in query
	    qPos += n;
	    qLength += n;
	    break;
	case 'D': // deleted from query
	case 'N': // long deletion from query (intron as opposed to small del)
	    tPos += n;
	    break;
	case 'S': // skipped query bases at beginning or end ("soft clipping")
	    qPos += n;
	    qLength += n;
	    break;
	case 'H': // skipped query bases not stored in record's query sequence ("hard clipping")
	case 'P': // P="silent deletion from padded reference sequence" -- ignore these.
	    break;
	default:
	    errAbort("pslFromBam: unrecognized CIGAR op %c -- update me", op);
	}
    }

if (blockCount == 0)
    {
    // sometimes BAM's have alignments with no alignment
    return NULL;  // leaks allocated PSL.
    }

psl->tSize = hChromSize(database, chromName);
psl->tStart = tStarts[0];
psl->tEnd = tStarts[blockCount-1] + blockSizes[blockCount-1];
psl->qSize = qLength;
psl->qStart = qStarts[0];
psl->qEnd = qStarts[blockCount-1] + blockSizes[blockCount-1];
if (isRc)
    reverseIntRange(&psl->qStart, &psl->qEnd, psl->qSize);
psl->blockCount = blockCount;
psl->blockSizes = blockSizes;
psl->qStarts = qStarts;
psl->tStarts = tStarts;
return psl;
}

struct simpleFeature *sfFromNumericCigar(const bam1_t *bam, int *retLength)
/* Translate BAM's numeric CIGAR encoding into a list of simpleFeatures,
 * and tally up length on reference sequence while we're at it. */
{
const bam1_core_t *core = &bam->core;
struct simpleFeature *sf, *sfList = NULL;
int tLength=0, tPos = core->pos, qPos = 0;
unsigned int *cigar = bam1_cigar(bam);
int i;
for (i = 0;  i < core->n_cigar;  i++)
    {
    char op;
    int n = bamUnpackCigarElement(cigar[i], &op);
    switch (op)
	{
	case 'X': // mismatch (gapless aligned block)
	case '=': // match (gapless aligned block)
	case 'M': // match or mismatch (gapless aligned block)
	    AllocVar(sf);
	    sf->start = tPos;
	    sf->qStart = qPos;
	    tPos = sf->end = tPos + n;
	    qPos = sf->qEnd = qPos + n;
	    slAddHead(&sfList, sf);
	    tLength += n;
	    break;
	case 'I': // inserted in query
	    qPos += n;
	    break;
	case 'D': // deleted from query
	case 'N': // long deletion from query (intron as opposed to small del)
	    tPos += n;
	    tLength += n;
	    break;
	case 'S': // skipped query bases at beginning or end ("soft clipping")
	case 'H': // skipped query bases not stored in record's query sequence ("hard clipping")
	case 'P': // P="silent deletion from padded reference sequence" -- ignore these.
	    break;
	default:
	    errAbort("sfFromNumericCigar: unrecognized CIGAR op %c -- update me", op);
	}
    }
if (retLength != NULL)
    *retLength = tLength;
slReverse(&sfList);
return sfList;
}

INLINE int shadeTransform(int min, int max, int score)
/* Linearly transform score's place between min and max into a visible shade. */
{
int minShade = 2;
int ix = minShade + (maxShade - minShade) * ((double)(score - min) / (double)(max-min));
if (ix > maxShade)
    ix = maxShade;
if (ix < minShade)
    ix = minShade;
return ix;
}

static struct simpleFeature *expandSfQuals(struct simpleFeature *blocksIn, UBYTE *quals,
					   int orientation, int qLen, int minQual, int maxQual)
/* Chop up blocksIn into one sf per query base, with sf->grayIx set according to
 * base quality score. */
{
struct simpleFeature *sf, *blocksOut = NULL, *tail = NULL;
for (sf = blocksIn;  sf != NULL;  sf = sf->next)
    {
    struct simpleFeature *newSf;
    int i;
    for (i = sf->qStart;  i < sf->qEnd;  i++)
	{
	AllocVar(newSf);
	newSf->start = sf->start + (i - sf->qStart);
	newSf->end = newSf->start + 1;
	newSf->qStart = i;
	newSf->qEnd = i + 1;
	int offset = (orientation < 0) ? (qLen - i - 1) : i;
	newSf->grayIx = shadeTransform(minQual, maxQual, quals[offset]);
	if (blocksOut == NULL)
	    blocksOut = tail = newSf;
	else
	    {
	    tail->next = newSf;
	    tail = tail->next;
	    }
	}
    }
return blocksOut;
}

// similar but not identical to customFactory.c's parseRgb:
static boolean parseRgb(char *s, unsigned char *retR, unsigned char *retG, unsigned char *retB)
/* Turn comma separated list to RGB vals; return FALSE if input is not as expected. */
{
char *row[4];
int wordCount = chopString(s, ",", row, ArraySize(row));
if ((wordCount != 3) || (!isdigit(row[0][0]) || !isdigit(row[1][0]) || !isdigit(row[2][0])))
    return FALSE;
*retR = atoi(row[0]);
*retG = atoi(row[1]);
*retB = atoi(row[2]);
return TRUE;
}

/* Colors of tag values, e.g. of the haplotype tag HP: 1 blue, 2 red, then the rest, colorblind
 * safe (Okabe-Ito). */
static unsigned char tagValueColors[][3] =
    {{0,114,178}, {213,94,0}, {0,158,115}, {204,121,167}, {230,159,0}, {86,180,233}};

static unsigned char *bamTagValueRgb(char *val)
/* Return the color of a tag value: a small number n gets the n-th color, so HP:1 and HP:2 always
 * look the same, any other value a color from its hash. */
{
int count = ArraySize(tagValueColors);
int ix;
if (isAllDigits(val) && strlen(val) < 6 && atoi(val) > 0)
    ix = (atoi(val) - 1) % count;
else
    ix = hashString(val) % count;
return tagValueColors[ix];
}

struct linkedFeatures *bamToLf(const bam1_t *bam, void *data)
/* Translate a BAM record into a linkedFeatures item. */
{
struct bamTrackData *btd = (struct bamTrackData *)data;
const bam1_core_t *core = &bam->core;
struct linkedFeatures *lf;
struct psl *original = pslFromBam(bam);
if (original == NULL)
    return NULL;

AllocVar(lf);
lf->score = core->qual;
lf->name = cloneString(bam1_qname(bam));
lf->orientation = (core->flag & BAM_FREVERSE) ? -1 : 1;
int length;
lf->components = sfFromNumericCigar(bam, &length);
lf->start = lf->tallStart = core->pos;
lf->end = lf->tallEnd = core->pos + length;
lf->extra = bamGetQuerySequence(bam, FALSE); // cds.c reverses if psl != NULL
lf->original = original;
int clippedQLen;
bamGetSoftClipping(bam, NULL, NULL, &clippedQLen);
if (sameString(btd->colorMode, BAM_COLOR_MODE_GRAY) &&
    sameString(btd->grayMode, BAM_GRAY_MODE_ALI_QUAL))
    {
    lf->grayIx = shadeTransform(btd->aliQualShadeMin, btd->aliQualShadeMax, core->qual);
    }
else if (sameString(btd->colorMode, BAM_COLOR_MODE_GRAY) &&
	 sameString(btd->grayMode, BAM_GRAY_MODE_BASE_QUAL))
    {
    UBYTE *quals = bamGetQueryQuals(bam, TRUE);
    lf->components = expandSfQuals(lf->components, quals, lf->orientation, clippedQLen,
				   btd->baseQualShadeMin, btd->baseQualShadeMax);
    lf->grayIx = maxShade - 3;
    }
else if (sameString(btd->colorMode, BAM_COLOR_MODE_TAG) && isNotEmpty(btd->userTag))
    {
    char buf[16];
    char *rgb = bamGetTagString(bam, btd->userTag, buf, sizeof(buf));
    if (rgb != NULL)
	{
	// We don't have access to hvg at loadtime, so can't allocate color here.
	// Instead, pack RGB values into lf->filterColor which fortunately is an int.
	unsigned char r, g, b;
	if (parseRgb(rgb, &r, &g, &b))
	    lf->filterColor = MAKECOLOR_32(r,g,b);
	else
	    {
	    static boolean already = FALSE;
	    if (! already)
		{
		warn("%s: At least one BAM tag value for %s (%s) is not in the expected "
		     "RGB format: N,N,N where each N is from 0 to 255.",
		     btd->tg->tdb->shortLabel, btd->userTag, htmlEncode(rgb));
		already = TRUE;
		btd->userTag = NULL;
		}
	    }
	}
    else
	lf->grayIx = maxShade;
    }
else if (sameString(btd->colorMode, BAM_COLOR_MODE_TAGVAL) && btd->colorTagValue != NULL)
    {
    char buf[64];
    char *val = bamGetTagString(bam, btd->colorTagValue, buf, sizeof(buf));
    if (val != NULL)
        {
        // like the RGB tag mode: no hvg yet, so pack the color into lf->filterColor
        unsigned char *rgb = bamTagValueRgb(val);
        lf->filterColor = MAKECOLOR_32(rgb[0], rgb[1], rgb[2]);
        }
    else
        lf->filterColor = MAKECOLOR_32(160, 160, 160);
    }
else if (sameString(btd->colorMode, BAM_COLOR_MODE_MA))
    {
    if (btd->tg->visibility != tvDense)
        lf->maList = bamMaFromBam(bam, winStart, winEnd);
    lf->grayIx = maxShade;
    }
else
    lf->grayIx = maxShade;
if (btd->groupTag != NULL)
    {
    char buf[64];
    char *val = bamGetTagString(bam, btd->groupTag, buf, sizeof(buf));
    if (val != NULL)
        lf->bamGroup = cloneString(val);
    }
return lf;
}

boolean passesFilters(const bam1_t *bam, struct bamTrackData *btd)
/* Return TRUE if bam passes hgTrackUi-set filters. */
{
if (bam == NULL)
    return FALSE;
const bam1_core_t *core = &bam->core;
// Always reject unmapped items -- nowhere to draw them.
if (core->flag & BAM_FUNMAP)
    return FALSE;
if (core->qual < btd->minAliQual)
    return FALSE;
return TRUE;
}

static int addBam(const bam1_t *bam, void *data, bam_hdr_t *hdr)
/* bam_fetch() calls this on each bam alignment retrieved.  Translate each bam
 * into a linkedFeatures item, and add it to tg->items. */
{
struct bamTrackData *btd = (struct bamTrackData *)data;
if (!passesFilters(bam, btd))
    return 0;
struct linkedFeatures *lf = bamToLf(bam, data);
if (lf)
    {
    struct track *tg = btd->tg;
    slAddHead(&(tg->items), lf);
    btd->count++;
    if (btd->count > btd->maxItems)
        errAbort(TOOMANYITEMSERROR);
    }
return 0;
}

static struct linkedFeatures *lfStub(int startEnd, int orientation)
/* Make a linkedFeatures for a zero-length item (so that an arrow will be drawn
 * toward the given coord. */
{
struct linkedFeatures *lf;
AllocVar(lf);
lf->name = cloneString("stub");
lf->orientation = orientation;
struct simpleFeature *sf;
AllocVar(sf);
sf->start = sf->end = lf->start = lf->end = lf->tallStart = lf->tallEnd = startEnd;
lf->components = sf;
lf->extra = cloneString("");
lf->grayIx = maxShade;
return lf;
}

static struct linkedFeaturesSeries *lfsFromLf(struct linkedFeatures *lf)
/* Make a linkedFeaturesSeries from one or two linkedFeatures elements. */
{
struct linkedFeaturesSeries *lfs;
AllocVar(lfs);
lfs->name = cloneString(lf->name);
lfs->grayIx = lf->grayIx;
if (lf->next != NULL)
    slSort(&lf, linkedFeaturesCmpStart);
lfs->orientation = 0;
lfs->start = lf->start;
lfs->end = lf->next ? max(lf->next->end, lf->end) : lf->end;
lfs->features = lf;
return lfs;
}

static int addBamPaired(const bam1_t *bam, void *data, bam_hdr_t *header)
/* bam_fetch() calls this on each bam alignment retrieved.  Translate each bam
 * into a linkedFeaturesSeries item, and either store it until we find its mate
 * or add it to tg->items. */
{
const bam1_core_t *core = &bam->core;
struct bamTrackData *btd = (struct bamTrackData *)data;
if (! passesFilters(bam, btd))
    return 0;
struct linkedFeatures *lf = bamToLf(bam, data);
struct track *tg = btd->tg;
if (!(core->flag & BAM_FPAIRED) || (core->flag & BAM_FMUNMAP))
    {
    if (lf->start < winEnd && lf->end > winStart)
	slAddHead(&(tg->items), lfsFromLf(lf));
    if ((core->flag & BAM_FMUNMAP) && sameString(btd->colorMode, BAM_COLOR_MODE_GRAY) &&
	sameString(btd->grayMode, BAM_GRAY_MODE_UNPAIRED))
	// not properly paired: make it a lighter shade.
	lf->grayIx -= 4;
    }
else
    {
    struct linkedFeatures *lfMate = (struct linkedFeatures *)hashFindVal(btd->pairHash, lf->name);
    if (lfMate == NULL)
	{
	if (core->flag & BAM_FPROPER_PAIR)
	    {
	    // If we know that this is properly paired, but don't have the mate,
	    // make a bogus item off the edge of the window so that if we don't
	    // encounter its mate later, we can at least draw an arrow off the
	    // edge of the window.
	    struct linkedFeatures *stub;
	    // don't link to pair that's not on the same chrom
	    if ((core->mpos < 0) || (core->tid != core->mtid))
		{
		int offscreen;
		if (lf->orientation > 0)
		    offscreen = max(winEnd, lf->end) + 10;
		else
		    offscreen = min(winStart, lf->start) - 10;
		if (offscreen < 0) offscreen = 0;
		stub = lfStub(offscreen, -lf->orientation);
		}
	    else
		{
		stub = lfStub(core->mpos, -lf->orientation);
		}
	    lf->next = stub;
	    }
	else if (sameString(btd->colorMode, BAM_COLOR_MODE_GRAY) &&
		 sameString(btd->grayMode, BAM_GRAY_MODE_UNPAIRED))
	    // not properly paired: make it a lighter shade.
	    lf->grayIx -= 4;
	hashAdd(btd->pairHash, lf->name, lf);
	}
    else
	{
	lfMate->next = lf;
	if (min(lfMate->start, lf->start) < winEnd && max(lfMate->end, lf->end) > winStart)
	    slAddHead(&(tg->items), lfsFromLf(lfMate));
	hashRemove(btd->pairHash, lf->name);
	}
    }
btd->count++;
if (btd->count > btd->maxItems)
    errAbort(TOOMANYITEMSERROR);
return 0;
}

#define MAX_ITEMS_FOR_MAPBOX 1500
static void dontMapItem(struct track *tg, struct hvGfx *hvg, void *item,
			char *itemName, char *mapItemName, int start, int end,
			int x, int y, int width, int height)
/* When there are many many items, drawing hgc links can really slow us down. */
{
}

static int linkedFeaturesCmpOri(const void *va, const void *vb)
/* Help sort linkedFeatures by strand, then by starting pos. */
{
const struct linkedFeatures *a = *((struct linkedFeatures **)va);
const struct linkedFeatures *b = *((struct linkedFeatures **)vb);
int ret = a->orientation - b->orientation;
if (ret == 0)
    ret = a->start - b->start;
return ret;
}

int linkedFeaturesCmpScore(const void *va, const void *vb)
/* Help sort linkedFeatures by score (descending), then by starting pos. */
{
const struct linkedFeatures *a = *((struct linkedFeatures **)va);
const struct linkedFeatures *b = *((struct linkedFeatures **)vb);
int ret = b->score - a->score;
if (ret == 0)
    ret = a->start - b->start;
return ret;
}

static void parseIntRangeSetting(struct trackDb *tdb, char *settingName,
				    int *retMin, int *retMax)
/* If setting is an integer range, store the values into retMin and retMax */
// This is highly similar to lib/wiggleCart.c's static void parseColonRange,
// though that expects doubles.  For quality scores we do want unsigned.
{
char *range = trackDbSetting(tdb, settingName);
if (range != NULL)
    {
    char rangeCopy[16]; // if it's longer than this, there's a problem.
    safecpy(rangeCopy, sizeof(rangeCopy), range);
    char *words[3];
    int wordCount = chopByChar(rangeCopy, ':', words, ArraySize(words));
    if (wordCount == 2)
	{
	if (retMin != NULL)
	    *retMin = sqlUnsigned(words[0]);
	if (retMax != NULL)
	    *retMax = sqlUnsigned(words[1]);
	return;
	}
    else
	warn("track %s table %s: setting %s should be integer range min:max but is %s",
	     tdb->track, tdb->table, settingName, range);
    }
}

static int bamGroupValCmp(char *a, char *b)
/* Compare two group values: numbers by value, missing ones last. */
{
if (a == NULL || b == NULL)
    return (a == NULL) - (b == NULL);
if (isAllDigits(a) && isAllDigits(b) && strlen(a) < 10 && strlen(b) < 10)
    return atoi(a) - atoi(b);
return strcmp(a, b);
}

static int bamGroupCmp(const void *va, const void *vb)
/* Compare reads by group, then start. */
{
const struct linkedFeatures *a = *((struct linkedFeatures **)va);
const struct linkedFeatures *b = *((struct linkedFeatures **)vb);
int diff = bamGroupValCmp(a->bamGroup, b->bamGroup);
if (diff != 0)
    return diff;
return a->start - b->start;
}

void bamLoadItemsCore(struct track *tg, boolean isPaired)
/* Load BAM data into tg->items item list, unless zoomed out so far
 * that the data would just end up in dense mode and be super-slow. */
{
/* protect against temporary network error */
struct errCatch *errCatch = errCatchNew();
if (errCatchStart(errCatch))
    {
    struct hash *pairHash = isPaired ? hashNew(18) : NULL;
    int minAliQual = atoi(cartOrTdbString(cart, tg->tdb, BAM_MIN_ALI_QUAL, BAM_MIN_ALI_QUAL_DEFAULT));
    char *colorMode = bamColorModeGet(cart, tg->tdb);
    char *grayMode = cartOrTdbString(cart, tg->tdb, BAM_GRAY_MODE, BAM_GRAY_MODE_DEFAULT);
    char *userTag = cartOrTdbString(cart, tg->tdb, BAM_COLOR_TAG, BAM_COLOR_TAG_DEFAULT);
    int aliQualShadeMin = 0, aliQualShadeMax = 99, baseQualShadeMin = 0, baseQualShadeMax = 40;
    parseIntRangeSetting(tg->tdb, "aliQualRange", &aliQualShadeMin, &aliQualShadeMax);
    parseIntRangeSetting(tg->tdb, "baseQualRange", &baseQualShadeMin, &baseQualShadeMax);
    char *groupTag = isPaired ? NULL : bamGroupTagGet(cart, tg->tdb);
    char *colorTagValue = cartOrTdbString(cart, tg->tdb, BAM_COLOR_TAGVAL,
                                          BAM_COLOR_TAGVAL_DEFAULT);
    if (!bamTagNameOk(colorTagValue))
        colorTagValue = NULL;
    struct bamTrackData btd = {tg, pairHash, minAliQual, colorMode, grayMode, userTag,
			       aliQualShadeMin, aliQualShadeMax, baseQualShadeMin, baseQualShadeMax, 0, BAMMaxItems(),
			       groupTag, colorTagValue};

    char *fileName = trackDbSetting(tg->tdb, "bigDataUrl");
    if (fileName == NULL)
	{
	if (tg->customPt)
	    {
	    errAbort("bamLoadItemsCore: can't find bigDataUrl for custom track %s", tg->track);
	    }
	else
	    {
	    struct sqlConnection *conn = hAllocConnTrack(database, tg->tdb);
	    fileName = bamFileNameFromTable(conn, tg->table, chromName);
	    hFreeConn(&conn);
	    }
	}

    char *fileName2 = hReplaceGbdb(fileName);

    char *baiFileOrUrl = hReplaceGbdb(trackDbSetting(tg->tdb, "bigDataIndex"));

    char posForBam[512];
    char *cacheDir =  cfgOption("cramRef");
    char *refUrl = trackDbSetting(tg->tdb, "refUrl");

    struct slName *aliasList = chromAliasFindAliases(chromName);
    struct slName *nativeName = newSlName(chromName);
    slAddHead(&aliasList, nativeName);
    for (; aliasList; aliasList = aliasList->next)
        {
        safef(posForBam, sizeof(posForBam), "%s:%d-%d", aliasList->name, winStart, winEnd);
        if (!isPaired)
            bamAndIndexFetchPlus(fileName2, baiFileOrUrl, posForBam, addBam, &btd, NULL, refUrl, cacheDir);
        else
            {
            char *setting = trackDbSettingClosestToHomeOrDefault(tg->tdb, "pairSearchRange", "20000");
            int pairSearchRange = atoi(setting);
            if (pairSearchRange > 0)
                safef(posForBam, sizeof(posForBam), "%s:%d-%d", aliasList->name,
                      max(0, winStart-pairSearchRange), winEnd+pairSearchRange);
            bamAndIndexFetchPlus(fileName2, baiFileOrUrl, posForBam, addBamPaired, &btd, NULL, refUrl, cacheDir);
            struct hashEl *hel;
            struct hashCookie cookie = hashFirst(btd.pairHash);
            while ((hel = hashNext(&cookie)) != NULL)
                {
                struct linkedFeatures *lf = hel->val;
                if (lf->start < winEnd && lf->end > winStart)
                    slAddHead(&(tg->items), lfsFromLf(lf));
                }
            }

        if (tg->items != NULL)
            break;
        }
    freez(&fileName2);

    if (tg->visibility != tvDense)
	{
	slReverse(&(tg->items));
	if (isPaired)
	    slSort(&(tg->items), linkedFeaturesSeriesCmp);
	else if (groupTag != NULL)
	    slSort(&(tg->items), bamGroupCmp);
	else if (sameString(colorMode, BAM_COLOR_MODE_STRAND))
	    slSort(&(tg->items), linkedFeaturesCmpOri);
	else if (sameString(colorMode, BAM_COLOR_MODE_GRAY) &&
		 sameString(grayMode, BAM_GRAY_MODE_ALI_QUAL))
	    slSort(&(tg->items), linkedFeaturesCmpScore);
	else
	    slSort(&(tg->items), linkedFeaturesCmpStart);
	if (slCount(tg->items) > MAX_ITEMS_FOR_MAPBOX)
	    {
	    // flag drawItems to make a mapBox for the whole track
	    tg->customInt = 1;
	    tg->mapItem = dontMapItem;
	    }
	}
    }
errCatchEnd(errCatch);
if (errCatch->gotError)
    {
    tg->items = NULL;
    char *msg = (errCatch->message != NULL && errCatch->message->string != NULL)
                    ? errCatch->message->string : NULL;
    if (isNotEmpty(msg))
        tg->networkErrMsg = cloneString(msg);
    else
        tg->networkErrMsg = cloneString("Too many items in display (zoom in)");
    tg->drawItems = bigDrawWarning;
    tg->totalHeight = bigWarnTotalHeight;
    }
errCatchFree(&errCatch);
}


void bamLoadItems(struct track *tg)
/* Load single-ended-only BAM data into tg->items item list, unless zoomed out so far
 * that the data would just end up in dense mode and be super-slow. */
{
bamLoadItemsCore(tg, FALSE);
}


void bamPairedLoadItems(struct track *tg)
/* Load possibly paired BAM data into tg->items item list, unless zoomed out so far
 * that the data would just end up in dense mode and be super-slow. */
{
bamLoadItemsCore(tg, TRUE);
}

/* Molecular annotation colors, from IGV's preferences.tab.  The read itself is IGV's default
 * alignment gray, and a FIRE gets more opaque as its quality goes up.  Types IGV does not draw
 * get a color from MA_OTHER_COLORS, or from the trackDb setting BAM_MA_COLORS. */
#define MA_READ_COLOR 185,185,185
#define MA_NUC_COLOR 180,170,150
#define MA_MSP_COLOR 147,112,219
#define MA_FIRE_COLOR 139,0,0
// Footprints lie inside MSPs and FIREs, so they need to stand out from purple and dark red, and
// the other colors must not look like the mismatch colors below
#define MA_FOOTPRINT_COLOR 240,228,66
static unsigned char maOtherColors[][3] =   // for other types, in the order they are listed
    {{86,180,233}, {204,121,167}, {0,0,0}, {0,158,158}};

/* Mismatch colors, IGV's nucleotide colors: A, C, G, T, other */
static unsigned char maBaseColors[][3] =
    {{0,150,0}, {0,0,255}, {209,113,5}, {255,0,0}, {128,128,128}};

struct bamMaStyle
/* How one track draws its molecular annotations, worked out once per track and image. */
    {
    struct track *tg;           /* Track and image this is for. */
    struct hvGfx *hvg;
    struct hash *typeColors;    /* Shown types other than msp and fire: type -> Color. */
    boolean showMsp, showFire;
    Color mspColor;
    Color fireColors[256];      /* By FIRE quality. */
    boolean showMismatch;
    Color baseColors[ArraySize(maBaseColors)];
    };

static boolean maParseRgb(char *s, unsigned char rgb[3])
/* Parse r,g,b into rgb, return FALSE if s is not in that form. */
{
char *dup = cloneString(s);
char *row[4];
boolean ok = (chopString(dup, ",", row, ArraySize(row)) == 3);
int i;
for (i = 0; ok && i < 3; i++)
    {
    if (!isdigit(row[i][0]) || atoi(row[i]) > 255)
        ok = FALSE;
    else
        rgb[i] = atoi(row[i]);
    }
freeMem(dup);
return ok;
}

static void maColorFor(struct track *tg, char *type, int otherIx, unsigned char rgb[3])
/* Set rgb to the color of an annotation type: from BAM_MA_COLORS if it is set there, else the
 * default for the type. */
{
unsigned char *def = maOtherColors[otherIx % ArraySize(maOtherColors)];
unsigned char nuc[] = {MA_NUC_COLOR}, msp[] = {MA_MSP_COLOR}, footprint[] = {MA_FOOTPRINT_COLOR};
if (sameString(type, BAM_MA_NUC))
    def = nuc;
else if (sameString(type, BAM_MA_MSP))
    def = msp;
else if (sameString(type, "footprint"))
    def = footprint;
memcpy(rgb, def, 3);
char *setting = trackDbSettingClosestToHome(tg->tdb, BAM_MA_COLORS);
if (setting == NULL)
    return;
char *dup = cloneString(setting), *s = dup, *word;
while ((word = nextWord(&s)) != NULL)
    {
    char *eq = strchr(word, '=');
    if (eq == NULL)
        continue;
    *eq = 0;
    if (sameString(word, type) && !maParseRgb(eq + 1, rgb))
        memcpy(rgb, def, 3);
    }
freeMem(dup);
}

static struct bamMaStyle *bamMaStyleGet(struct track *tg, struct hvGfx *hvg)
/* Return the drawing style of a track, made on its first item. */
{
static struct bamMaStyle *style = NULL;
if (style != NULL && style->tg == tg && style->hvg == hvg)
    return style;
if (style != NULL)
    hashFree(&style->typeColors);
else
    AllocVar(style);
style->tg = tg;
style->hvg = hvg;
style->typeColors = hashNew(0);
unsigned char rgb[3];
struct slName *el, *types = bamMaTypeList(tg->tdb);
int otherIx = 0;
for (el = types; el != NULL; el = el->next)
    {
    char *type = el->name;
    boolean shown = bamMaTypeShown(cart, tg->tdb, type);
    if (sameString(type, BAM_MA_FIRE))
        style->showFire = shown;
    else if (sameString(type, BAM_MA_MSP))
        {
        style->showMsp = shown;
        maColorFor(tg, type, 0, rgb);
        style->mspColor = hvGfxFindColorIx(hvg, rgb[0], rgb[1], rgb[2]);
        }
    else
        {
        boolean known = sameString(type, BAM_MA_NUC) || sameString(type, "footprint");
        maColorFor(tg, type, otherIx, rgb);
        if (!known)
            otherIx++;
        if (shown)
            hashAddInt(style->typeColors, type, hvGfxFindColorIx(hvg, rgb[0], rgb[1], rgb[2]));
        }
    }
slFreeList(&types);
int q;
for (q = 0; q < ArraySize(style->fireColors); q++)
    style->fireColors[q] = hvGfxFindAlphaColorIx(hvg, MA_FIRE_COLOR, 100 + (155 * q) / 255);
style->showMismatch = bamMaMismatchShown(cart, tg->tdb);
int i;
for (i = 0; i < ArraySize(maBaseColors); i++)
    style->baseColors[i] = hvGfxFindColorIx(hvg, maBaseColors[i][0], maBaseColors[i][1],
                                            maBaseColors[i][2]);
return style;
}

static void bamMaBox(struct hvGfx *hvg, int xOff, double scale, int start, int end, int y,
                     int height, Color color)
/* Draw a box over [start, end) clipped to the window. */
{
start = max(start, winStart);
end = min(end, winEnd);
if (start >= end)
    return;
int x1 = round((double)(start - winStart) * scale) + xOff;
int x2 = round((double)(end - winStart) * scale) + xOff;
hvGfxBox(hvg, x1, y, max(1, x2 - x1), height, color);
}

static void bamMaDrawInterval(struct linkedFeatures *lf, struct bamMaInterval *iv,
                              struct hvGfx *hvg, int xOff, int y, double scale, int heightPer,
                              Color color)
/* Draw one annotation: a box over each aligned block, and a line across a deletion or skipped
 * region so the gap stays visible.  Ported from IGV's FiberseqRenderer. */
{
int midY = y + (heightPer >> 1);
int prevEnd = -1;
struct simpleFeature *sf;
for (sf = lf->components; sf != NULL; sf = sf->next)
    {
    if (sf->end <= iv->start)
        continue;
    if (sf->start >= iv->end)
        break;
    if (prevEnd >= 0 && sf->start > prevEnd)
        bamMaBox(hvg, xOff, scale, prevEnd, sf->start, midY, 1, color);
    bamMaBox(hvg, xOff, scale, max(sf->start, iv->start), min(sf->end, iv->end), y,
             heightPer, color);
    prevEnd = sf->end;
    }
}

static char *bamMaWindowDna()
/* Return the upper-case genome sequence of the current window, kept until the window moves. */
{
static struct dnaSeq *dna = NULL;
static char *dnaChrom = NULL;
static int dnaStart = -1, dnaEnd = -1;
if (dna == NULL || dnaStart != winStart || dnaEnd != winEnd || differentString(dnaChrom, chromName))
    {
    dnaSeqFree(&dna);
    freez(&dnaChrom);
    dna = hDnaFromSeq(database, chromName, winStart, winEnd, dnaUpper);
    dnaChrom = cloneString(chromName);
    dnaStart = winStart;
    dnaEnd = winEnd;
    }
return dna->dna;
}

static int maBaseIx(char c)
/* Index of a base into maBaseColors. */
{
switch (c)
    {
    case 'A': return 0;
    case 'C': return 1;
    case 'G': return 2;
    case 'T': return 3;
    default: return 4;
    }
}

static void bamMaDrawMismatches(struct linkedFeatures *lf, struct bamMaStyle *style,
                                struct hvGfx *hvg, int xOff, int y, double scale, int heightPer,
                                MgFont *font)
/* Draw the read's mismatches to the reference on top, colored by the read's base, with the
 * base letter when there is room.  Uses the stored read sequence and the psl blocks, whose query
 * offsets count soft-clipped bases. */
{
struct psl *psl = lf->original;
char *seq = lf->extra;
if (psl == NULL || isEmpty(seq) || sameString(seq, "*"))
    return;
int seqLen = strlen(seq);
char *dna = bamMaWindowDna();
boolean drawLetter = (scale >= mgFontCharWidth(font, 'A') + 1);
int i;
for (i = 0; i < psl->blockCount; i++)
    {
    int tStart = psl->tStarts[i], size = psl->blockSizes[i], qStart = psl->qStarts[i];
    int s = max(tStart, winStart), e = min(tStart + size, winEnd);
    int t;
    for (t = s; t < e; t++)
        {
        int q = qStart + t - tStart;
        if (q >= seqLen)
            break;
        char base = toupper(seq[q]);
        char ref = dna[t - winStart];
        if (base == ref || base == 'N' || ref == 'N')
            continue;
        bamMaBox(hvg, xOff, scale, t, t + 1, y, heightPer, style->baseColors[maBaseIx(base)]);
        if (drawLetter)
            {
            int x1 = round((double)(t - winStart) * scale) + xOff;
            int x2 = round((double)(t + 1 - winStart) * scale) + xOff;
            char letter[2] = {base, 0};
            hvGfxTextCentered(hvg, x1, y, x2 - x1, heightPer, MG_WHITE, font, letter);
            }
        }
    }
}

static void bamMaDraw(struct track *tg, struct linkedFeatures *lf, struct hvGfx *hvg, int xOff,
                      int y, double scale, int heightPer, MgFont *font)
/* Draw a read's molecular annotations over it, in layers: nucleosomes, MSPs, FIREs, then the
 * other types such as footprints, which lie inside MSPs, and the mismatches on top.  A FIRE
 * whose type is unticked is drawn as a plain MSP.  Types not offered on the settings page are
 * not drawn: some cover the whole read (fiberseq_callable). */
{
struct bamMaStyle *style = bamMaStyleGet(tg, hvg);
struct bamMaInterval *iv;
int pass;
for (pass = 0; pass < 4; pass++)
    {
    for (iv = lf->maList; iv != NULL; iv = iv->next)
        {
        if (iv->end <= winStart || iv->start >= winEnd)
            continue;
        boolean isNuc = sameString(iv->type, BAM_MA_NUC);
        boolean isMsp = sameString(iv->type, BAM_MA_MSP);
        boolean isFire = isMsp && iv->qual > 0 && style->showFire;
        Color color;
        if (pass == 1)
            {
            if (!isMsp || isFire || !style->showMsp)
                continue;
            color = style->mspColor;
            }
        else if (pass == 2)
            {
            if (!isFire)
                continue;
            color = style->fireColors[min(iv->qual, 255)];
            }
        else
            {
            // pass 0: nucleosomes, pass 3: the other types
            if (isMsp || isNuc != (pass == 0))
                continue;
            struct hashEl *hel = hashLookup(style->typeColors, iv->type);
            if (hel == NULL)
                continue;
            color = ptToInt(hel->val);
            }
        bamMaDrawInterval(lf, iv, hvg, xOff, y, scale, heightPer, color);
        }
    }
if (style->showMismatch)
    bamMaDrawMismatches(lf, style, hvg, xOff, y, scale, heightPer, font);
}

void bamDrawAt(struct track *tg, void *item,
	struct hvGfx *hvg, int xOff, int y, double scale,
	MgFont *font, Color color, enum trackVisibility vis)
/* Draw a single bam linkedFeatures item.  Borrows a lot from linkedFeaturesDrawAt,
 * but cuts a lot of unneeded features (like coding region) and adds a couple
 * additional sources of color. */
{
struct linkedFeatures *lf = item;
struct simpleFeature *sf;
int heightPer = tg->heightPer;
int x1 = round((double)((int)lf->start-winStart)*scale) + xOff;
int x2 = round((double)((int)lf->end-winStart)*scale) + xOff;
int w = x2-x1;
int midY = y + (heightPer>>1);
char *exonArrowsDense = trackDbSettingClosestToHome(tg->tdb, "exonArrowsDense");
boolean exonArrowsEvenWhenDense = (exonArrowsDense != NULL && SETTING_IS_ON(exonArrowsDense));
boolean exonArrows = (tg->exonArrows &&
		      (vis != tvDense || exonArrowsEvenWhenDense));
struct dnaSeq *qSeq = NULL;
int qOffset = 0;
enum baseColorDrawOpt drawOpt = baseColorDrawOff;
boolean indelShowDoubleInsert, indelShowQueryInsert, indelShowPolyA;
struct psl *psl = (struct psl *)(lf->original);
char *colorMode = bamColorModeGet(cart, tg->tdb);
char *grayMode = cartOrTdbString(cart, tg->tdb, BAM_GRAY_MODE, BAM_GRAY_MODE_DEFAULT);
boolean maMode = sameString(colorMode, BAM_COLOR_MODE_MA);
bool baseQualMode = (sameString(colorMode, BAM_COLOR_MODE_GRAY) &&
		     sameString(grayMode, BAM_GRAY_MODE_BASE_QUAL));
char *qSeqName = lf->extra;
if (vis != tvDense && isNotEmpty(qSeqName) && !sameString(qSeqName, "*"))
    {
    drawOpt = baseColorDrawSetup(hvg, tg, lf, &qSeq, &qOffset, &psl);
    if (drawOpt > baseColorDrawOff)
	exonArrows = FALSE;
    }

static Color darkBlueColor = 0;
static Color darkRedColor = 0;
if (darkRedColor == 0)
    {
    darkRedColor = hvGfxFindColorIx(hvg, 100,0,0);
    darkBlueColor = hvGfxFindColorIx(hvg, 0,0,100);
    }
if (sameString(colorMode, BAM_COLOR_MODE_STRAND))
    color = (lf->orientation < 0) ? darkRedColor : darkBlueColor;
else if (maMode)
    color = hvGfxFindColorIx(hvg, MA_READ_COLOR);
else if (lf->filterColor != 0)
    {
    // In bamTrack, lf->filterColor is an RGBA value
    color = lf->filterColor;
    }
else if (tg->colorShades)
    color = tg->colorShades[lf->grayIx];
else
    color = tg->ixColor;

indelEnabled(cart, tg->tdb, basesPerPixel, &indelShowDoubleInsert, &indelShowQueryInsert,
	     &indelShowPolyA);
if (!indelShowDoubleInsert)
    innerLine(hvg, x1, midY, w, color);
for (sf = lf->components; sf != NULL; sf = sf->next)
    {
    int s = sf->start,  e = sf->end;
    if (e <= s || e < winStart || s > winEnd)
	continue;
    if (baseQualMode)
	color = tg->colorShades[sf->grayIx];
    baseColorDrawItem(tg, lf, sf->grayIx, hvg, xOff, y, scale, font, s, e, heightPer,
		      zoomedToCodonLevel, qSeq, qOffset, sf, psl, drawOpt, MAXPIXELS, winStart, color);
    if (tg->exonArrowsAlways ||
	(exonArrows &&
	 (sf->start <= winStart || sf->start == lf->start) &&
	 (sf->end >= winEnd || sf->end == lf->end)))
	{
	Color barbColor = hvGfxContrastingColor(hvg, color);
	x1 = round((double)((int)s-winStart)*scale) + xOff;
	x2 = round((double)((int)e-winStart)*scale) + xOff;
	w = x2-x1;
	clippedBarbs(hvg, x1+1, midY, x2-x1-2, tl.barbHeight, tl.barbSpacing, lf->orientation,
		     barbColor, TRUE);
	}
    }
if (indelShowDoubleInsert && psl)
    {
    int intronGap = 0;
    if (vis != tvDense)
	intronGap = atoi(trackDbSettingClosestToHomeOrDefault(tg->tdb, "intronGap", "0"));
    lfDrawSpecialGaps(lf, intronGap, TRUE, 0, tg, hvg, xOff, y, scale, color, color, vis);
    }
if (vis != tvDense)
    {
    /* If highlighting differences between aligned sequence and genome when
     * zoomed way out, this must be done in a separate pass after exons are
     * drawn so that exons sharing the pixel don't overdraw differences. */
    // insertion markers distract from the molecular annotations, IGV hides them too
    if ((indelShowQueryInsert || indelShowPolyA) && psl && !maMode)
	baseColorOverdrawQInsert(tg, lf, hvg, xOff, y, scale, heightPer, qSeq, qOffset, psl, font, winStart,
				 drawOpt, indelShowQueryInsert, indelShowPolyA);
    baseColorOverdrawDiff(tg, lf, hvg, xOff, y, scale, heightPer, qSeq, qOffset, psl, winStart, drawOpt);
    if (maMode && lf->maList != NULL)
        bamMaDraw(tg, lf, hvg, xOff, y, scale, heightPer, font);
    }
}

void bamPairedDrawAt(struct track *tg, void *item, struct hvGfx *hvg, int xOff, int y,
		     double scale, MgFont *font, Color color, enum trackVisibility vis)
/* Draw a bam linked features series item at position. (like linkedFeaturesSeriesDrawAt,
 * but calls bamDrawAt instead of linkedFeaturesDrawAt) */
{
struct linkedFeaturesSeries *lfs = item;
struct linkedFeatures *lf;
int midY = y + (tg->heightPer>>1);
int prevEnd = lfs->start;

if ((lf = lfs->features) == NULL)
    return;
for (lf = lfs->features; lf != NULL; lf = lf->next)
    {

    int x1 = round((double)((int)prevEnd-winStart)*scale) + xOff;
    int x2 = round((double)((int)lf->start-winStart)*scale) + xOff;
    int w = x2-x1;
    if (w > 0)
	hvGfxLine(hvg, x1, midY, x2, midY, color);
    bamDrawAt(tg, lf, hvg, xOff, y, scale, font, color, vis);
    prevEnd = lf->end;
    }
}

static void maybeDrawLeftLabels(struct track *tg, int seqStart, int seqEnd, struct hvGfx *hvg,
			       int xOff, int yOff, int width, int height, boolean withCenterLabels,
			       MgFont *font, Color color, enum trackVisibility vis)
/* If this is invoked, we are hiding item labels.  In full mode, that means no left labels.
 * In dense mode, we do need the left label to show shortLabel. */
{
if (tg->limitedVis == tvDense)
    {
    int fontHeight = mgFontLineHeight(font);
    if (isCenterLabelIncluded(tg))
	yOff += fontHeight;
    hvGfxTextRight(hvg, xOff, yOff, width, tg->lineHeight, color, font, tg->shortLabel);
    }
return;
}

static void doMapBoxPerRow(struct track *tg,
	int seqStart, int seqEnd,
        struct hvGfx *hvg, int xOff, int yOff, int width,
        MgFont *font, Color color, enum trackVisibility vis)
{
int fontHeight = mgFontLineHeight(font);
int numRows = tg->height / fontHeight;
struct customTrack *ct = tg->customPt;
char itemBuffer[1024];

if (ct)
    // this should have the trash file name instead of spacer
    // but the click handler doesn't use it anyway
    safef(itemBuffer, sizeof itemBuffer, "%s %s","spacer","zoom in");
else
    safef(itemBuffer, sizeof itemBuffer, "zoom in");

while(numRows--)
    {
    char buffer[1024];

    safef(buffer, sizeof buffer,
	"Too many items in display.  Zoom in to click on items. (%d)",numRows);
    mapBoxHc(hvg, seqStart, seqEnd, xOff, yOff, width, fontHeight,
	tg->track, itemBuffer,
	buffer);
    yOff += fontHeight;
    }

// just do this once
tg->customInt = 0;
}

void bamLinkedFeaturesSeriesDraw(struct track *tg,
	int seqStart, int seqEnd,
        struct hvGfx *hvg, int xOff, int yOff, int width,
        MgFont *font, Color color, enum trackVisibility vis)
/* Draw bam linked features items. */
{
linkedFeaturesSeriesDraw(tg, seqStart, seqEnd, hvg, xOff, yOff, width,
        font, color, vis);

if(tg->customInt)
    doMapBoxPerRow(tg, seqStart, seqEnd, hvg, xOff, yOff, width,
            font, color, vis);
}

struct bamGroupRow
/* A separator row above a group of reads, with its label. */
    {
    struct bamGroupRow *next;
    int row;                    /* First row of the separator. */
    char *label;                /* E.g. "HP 1: 12 reads". */
    };

struct bamGroupLayout
/* Reads packed group by group, one block of rows per value of the group tag. */
    {
    struct spaceSaver *ss;      /* The layout, also the head of tg->ss. */
    int sepRows;                /* Rows taken by each separator. */
    struct bamGroupRow *rows;   /* Separators, in order. */
    };

static struct hash *bamGroupLayouts = NULL;   /* Track name -> bamGroupLayout. */

static struct bamGroupLayout *bamGroupLayoutBuild(struct track *tg, enum trackVisibility vis,
                                                  int maxRows)
/* Pack the reads of each group on rows of their own, the groups one below the other with a
 * separator row on top of each.  tg->items are sorted by group.  Return NULL if that takes more
 * than maxRows. */
{
char *groupTag = bamGroupTagGet(cart, tg->tdb);
boolean withLabels = (vis == tvPack && !tg->drawName);
int extraWidth = tl.mWidth * 2;
double scale = (double)insideWidth / (winEnd - winStart);
struct bamGroupLayout *gl;
AllocVar(gl);
gl->sepRows = max(1, (tl.fontHeight + 2 + tg->lineHeight - 1) / tg->lineHeight);
struct spaceSaver *ss;
AllocVar(ss);
ss->winEnd = insideWidth;
ss->vis = vis;
ss->window = currentWindow;
int rowOffset = 0;
struct linkedFeatures *lf = tg->items;
while (lf != NULL)
    {
    // one group: the run of reads with the same tag value
    struct spaceSaver *groupSs = spaceSaverNew(0, insideWidth, maxRows);
    char *group = lf->bamGroup;
    int readCount = 0;
    for (; lf != NULL && bamGroupValCmp(lf->bamGroup, group) == 0; lf = lf->next)
        {
        if (lf->start >= winEnd || lf->end <= winStart)
            continue;
        int start = (lf->start <= winStart) ? 0 : round((lf->start - winStart) * scale);
        int end = (lf->end >= winEnd) ? insideWidth : round((lf->end - winStart) * scale);
        if (withLabels)
            start -= min(start, mgFontStringWidth(tl.font, tg->itemName(tg, lf)) + extraWidth);
        spaceSaverAdd(groupSs, start, end, lf);
        readCount++;
        }
    struct bamGroupRow *sep;
    AllocVar(sep);
    sep->row = rowOffset;
    char label[256];
    if (group == NULL)
        safef(label, sizeof(label), "no %s tag: %d read%s", groupTag, readCount,
              readCount == 1 ? "" : "s");
    else
        safef(label, sizeof(label), "%s %s: %d read%s", groupTag, group, readCount,
              readCount == 1 ? "" : "s");
    sep->label = cloneString(label);
    slAddHead(&gl->rows, sep);
    rowOffset += gl->sepRows;
    struct spaceNode *node;
    for (node = groupSs->nodeList; node != NULL; node = node->next)
        {
        struct spaceNode *copy;
        AllocVar(copy);
        copy->row = node->row + rowOffset;
        copy->height = 1;
        copy->val = node->val;
        copy->parentSs = ss;
        slAddHead(&ss->nodeList, copy);
        }
    boolean full = groupSs->isFull;
    rowOffset += groupSs->rowCount;
    spaceSaverFree(&groupSs);
    if (full || rowOffset > maxRows)
        return NULL;    // leaks a little, as other track layouts do
    }
slReverse(&gl->rows);
ss->rowCount = rowOffset;
gl->ss = ss;
return gl;
}

static int bamGroupTotalHeight(struct track *tg, enum trackVisibility vis)
/* Total height when reads are grouped by a tag: the usual layout, then in pack and squish
 * mode one block of rows per group.  Full mode needs nothing more, since the reads are sorted
 * by group.  Falls back to the usual layout if the groups do not fit or there are several
 * windows. */
{
// what linkedFeaturesMethods sets up for tg->totalHeight
int height = tgFixedTotalHeightOptionalOverflow(tg, vis, tl.fontHeight+1, tl.fontHeight, FALSE);
if ((vis != tvPack && vis != tvSquish) || windows->next != NULL || tg->items == NULL ||
    tg->ss == NULL || tg->lineHeight <= 0)
    return height;
if (bamGroupLayouts == NULL)
    bamGroupLayouts = hashNew(0);
struct bamGroupLayout *gl = hashFindVal(bamGroupLayouts, tg->track);
if (gl != NULL && gl->ss == tg->ss && gl->ss->vis == vis)
    return gl->ss->rowCount * tg->lineHeight;
int maxRows = maximumTrackHeight(tg) / tg->lineHeight;
gl = bamGroupLayoutBuild(tg, vis, maxRows);
if (gl == NULL)
    return height;
gl->ss->next = tg->ss;
tg->ss = gl->ss;
hashReplace(bamGroupLayouts, tg->track, gl);
return gl->ss->rowCount * tg->lineHeight;
}

static void bamGroupDrawSeparators(struct track *tg, struct hvGfx *hvg, int xOff, int yOff,
                                   int width, enum trackVisibility vis)
/* Draw a line and a label above each group of reads. */
{
struct bamGroupLayout *gl = bamGroupLayouts ? hashFindVal(bamGroupLayouts, tg->track) : NULL;
if (gl == NULL || gl->ss != tg->ss || gl->ss->vis != vis)
    return;
Color lineColor = hvGfxFindColorIx(hvg, 160, 160, 160);
int sepHeight = gl->sepRows * tg->lineHeight;
struct bamGroupRow *sep;
for (sep = gl->rows; sep != NULL; sep = sep->next)
    {
    int y = yOff + sep->row * tg->lineHeight;
    hvGfxBox(hvg, xOff, y + sepHeight / 2, width, 1, lineColor);
    int textWidth = mgFontStringWidth(tl.font, sep->label);
    hvGfxBox(hvg, xOff + 2, y, textWidth + 4, sepHeight, MG_WHITE);
    hvGfxTextCentered(hvg, xOff + 4, y, textWidth, sepHeight, MG_BLACK, tl.font, sep->label);
    }
}

void bamLinkedFeaturesDraw(struct track *tg, int seqStart, int seqEnd,
        struct hvGfx *hvg, int xOff, int yOff, int width,
        MgFont *font, Color color, enum trackVisibility vis)
/* Draw linked features items. */
{
linkedFeaturesDraw(tg, seqStart, seqEnd, hvg, xOff, yOff, width,
        font, color, vis);
bamGroupDrawSeparators(tg, hvg, xOff, yOff, width, vis);

if(tg->customInt)
    doMapBoxPerRow(tg, seqStart, seqEnd, hvg, xOff, yOff, width,
            font, color, vis);
}

void bamMethods(struct track *track)
/* Methods for BAM alignment files. */
{
knetUdcInstall();

boolean isBamWig = cartUsualBooleanClosestToHome(cart, track->tdb, FALSE,
			 BAMWIG_MODE, (trackDbSettingClosestToHome(track->tdb, BAMWIG_MODE) != NULL)); 
if (isBamWig)
    {
    bamWigMethods(track, track->tdb, 0, NULL);
    return;
    }

track->canPack = TRUE;
boolean isPaired = cartUsualBooleanClosestToHome(cart, track->tdb, FALSE,
			 BAM_PAIR_ENDS_BY_NAME,
			 (trackDbSettingClosestToHome(track->tdb, BAM_PAIR_ENDS_BY_NAME) != NULL));
char *tdbShowNames = trackDbSetting(track->tdb, BAM_SHOW_NAMES);
boolean showNames = cartUsualBooleanClosestToHome(cart, track->tdb, FALSE,
						  BAM_SHOW_NAMES, SETTING_IS_ON(tdbShowNames));
char *colorMode = cartOrTdbString(cart, track->tdb, BAM_COLOR_MODE, BAM_COLOR_MODE_DEFAULT);
char *userTag = cartOrTdbString(cart, track->tdb, BAM_COLOR_TAG, BAM_COLOR_TAG_DEFAULT);
if (sameString(colorMode, BAM_COLOR_MODE_TAG) && userTag != NULL)
    {
    if (! (isalpha(userTag[0]) && isalnum(userTag[1]) && userTag[2] == '\0'))
	{
	warn("%s: BAM tag '%s' is not valid -- must be a letter followed by a letter or number.",
	     track->tdb->shortLabel, htmlEncode(userTag));
	cartRemoveVariableClosestToHome(cart, track->tdb, FALSE, BAM_COLOR_TAG);
	}
    }
bamAddBaseAndIndelSettings(track->tdb);

if (isPaired)
    {
    linkedFeaturesSeriesMethods(track);
    track->loadItems = bamPairedLoadItems;
    track->drawItems = bamLinkedFeaturesSeriesDraw;
    track->drawItemAt = bamPairedDrawAt;
    }
else
    {
    linkedFeaturesMethods(track);
    track->loadItems = bamLoadItems;
    track->drawItems = bamLinkedFeaturesDraw;
    track->drawItemAt = bamDrawAt;
    if (bamGroupTagGet(cart, track->tdb) != NULL)
        track->totalHeight = bamGroupTotalHeight;
    }
if (!showNames)
    {
    track->drawName = TRUE; // ironic, but this is how to suppress item labels in pack mode.
    track->drawLeftLabels = maybeDrawLeftLabels;
    }

track->nextItemButtonable = track->nextExonButtonable = FALSE;
track->nextPrevItem = NULL;
track->nextPrevExon = NULL;
if (sameString(colorMode, BAM_COLOR_MODE_GRAY))
    track->colorShades = shadesOfGray;
}

struct bamWigTrackData
{
struct preDrawElement *preDraw;
double scale;
int width;
int preDrawZero;
};

static int countBam(const bam1_t *bam, void *data, bam_hdr_t *header)
/* bam_fetch() calls this on each bam alignment retrieved.  */
{
struct bamWigTrackData *btd = (struct bamWigTrackData *)data;
const bam1_core_t *core = &bam->core;

int tLength=0, tPos = core->pos, qPos = 0;
unsigned int *cigar = bam1_cigar(bam);
int i;
double scale = btd->scale;
for (i = 0;  i < core->n_cigar;  i++)
    {
    char op;
    int n = bamUnpackCigarElement(cigar[i], &op);
    switch (op)
	{
	case 'X': // mismatch (gapless aligned block)
	case '=': // match (gapless aligned block)
	case 'M': // match or mismatch (gapless aligned block)
	    {
	    int start = (int)(scale * (tPos - winStart));
	    int end = (int)(scale * ((tPos + n) - winStart));
	    for(i=start; i < end; i++)
		btd->preDraw[i + btd->preDrawZero].count++;
	    tPos =  tPos + n;
	    qPos =  qPos + n;
	    tLength += n;
	    break;
	    }
	case 'I': // inserted in query
	    qPos += n;
	    break;
	case 'D': // deleted from query
	case 'N': // long deletion from query (intron as opposed to small del)
	    tPos += n;
	    tLength += n;
	    break;
	case 'S': // skipped query bases at beginning or end ("soft clipping")
	case 'H': // skipped query bases not stored in record's query sequence ("hard clipping")
	case 'P': // P="silent deletion from padded reference sequence" -- ignore these.
	    break;
	default:
	    errAbort("countBam: unrecognized CIGAR op %c -- update me", op);
	}

    }
return 0;
}

static void bamWigLoadItems(struct track *tg)
{
char *fileName = NULL;
/* Figure out bigWig file name. */
if (tg->parallelLoading)
    {
    /* do not use mysql during parallel-fetch load */
    fileName = hReplaceGbdb(trackDbSetting(tg->tdb, "bigDataUrl"));
    }
else
    {
    struct sqlConnection *conn = hAllocConnTrack(database, tg->tdb);
    /* this should call bamFileNameFromTable with logic from bamLoadItemsCore to
     * check the bigDataUrl setting.  Fix this if bamWigs end up being
     * a supported type.   It may be that this code gets rolled into
     * normal BAM display... since that's the plan ;-).
     */
    fileName = bbiNameFromSettingOrTable(tg->tdb, conn, tg->table);
    hFreeConn(&conn);
    }

/* Allocate predraw area. */
struct bamWigTrackData *bwData;
double scale = (double)insideWidth/(winEnd - winStart);

struct preDrawContainer *pre = tg->preDrawContainer = initPreDrawContainer(insideWidth);
AllocVar(bwData);
bwData->preDraw = pre->preDraw;
bwData->scale = scale;
bwData->width = insideWidth;
bwData->preDrawZero = pre->preDrawZero;

char posForBam[512];
safef(posForBam, sizeof(posForBam), "%s:%d-%d", chromName, winStart, winEnd);

bamFetch(fileName, posForBam, countBam, bwData, NULL);

/* fill in rest of predraw */
int preDrawZero = pre->preDrawZero;
int i;
for (i=0; i<insideWidth; ++i)
    {
    struct preDrawElement *pe = &bwData->preDraw[i + preDrawZero];
    pe->min = pe->count;
    pe->max = pe->count;
    pe->sumData = pe->count / scale;
    pe->sumSquares = (pe->count * pe->count)/scale;
    }

}


static void bamWigPreDrawItems(struct track *tg, int seqStart, int seqEnd,
	struct hvGfx *hvg, int xOff, int yOff, int width,
	MgFont *font, Color color, enum trackVisibility vis)
{
/* Call pre graphing routine. */
wigPreDrawPredraw(tg, seqStart, seqEnd, hvg, xOff, yOff, width, font, color, vis,
	       tg->preDrawContainer, tg->preDrawContainer->preDrawZero, tg->preDrawContainer->preDrawSize, &tg->graphUpperLimit, &tg->graphLowerLimit);

}


static void bamWigDrawItems(struct track *tg, int seqStart, int seqEnd,
	struct hvGfx *hvg, int xOff, int yOff, int width,
	MgFont *font, Color color, enum trackVisibility vis)
{
/* Call actual graphing routine. */
wigDrawPredraw(tg, seqStart, seqEnd, hvg, xOff, yOff, width, font, color, vis,
	       tg->preDrawContainer, tg->preDrawContainer->preDrawZero, tg->preDrawContainer->preDrawSize, tg->graphUpperLimit, tg->graphLowerLimit);

}

void bamWigMethods(struct track *track, struct trackDb *tdb,
	int wordCount, char *words[])
/* Set up bamWig methods. */
{
struct wigCartOptions *wigCart = track->wigCartData;
boolean parentLevel = isNameAtParentLevel(tdb,tdb->track);

char *autoScale = cartOptionalStringClosestToHome(cart, tdb, parentLevel, AUTOSCALE);
if (autoScale == NULL)
    wigCart->autoScale =  wiggleScaleAuto;
char *windowingFunction = cartOptionalStringClosestToHome(cart, tdb, parentLevel, WINDOWINGFUNCTION);
if (windowingFunction == NULL)
    wigCart->windowingFunction = wiggleWindowingMean;
bedGraphMethods(track, tdb, wordCount, words);
track->loadItems = bamWigLoadItems;
track->preDrawItems = bamWigPreDrawItems;
track->preDrawMultiRegion = wigMultiRegionGraphLimits;
track->drawItems = bamWigDrawItems;
}
