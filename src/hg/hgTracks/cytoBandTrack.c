/* cytoBandTrack - also known as chromosome band track. */

/* Copyright (C) 2014 The Regents of the University of California 
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "hash.h"
#include "linefile.h"
#include "jksql.h"
#include "hdb.h"
#include "hgTracks.h"
#include "hCommon.h"
#include "cytoBand.h"
#include "hCytoBand.h"
#include "twoBit.h"
#include "multiRegionSpace.h"

struct ideoBox
/* A source range shown in the window, outlined in red on the ideogram. */
    {
    struct ideoBox *next;
    char *chrom;        /* Source sequence. */
    int start, end;     /* Source range. */
    };

static boolean ideoSpaceDone = FALSE;    /* ideoChrom and ideoBoxes are filled in. */
static char *ideoChrom = NULL;           /* Source sequence of the ideogram in a space. */
static int ideoChromSize = 0;            /* Its size. */
static struct ideoBox *ideoBoxes = NULL; /* The source ranges in the window. */

struct ideoBoxContext
/* What addIdeoBox() needs. */
    {
    char *chainFile;            /* The space's chain. */
    struct ideoBox *list;       /* Boxes so far. */
    };

static void addIdeoBox(char *srcChrom, int srcStart, int srcEnd, int x, int width,
                       void *context)
/* forEachSourceRange() callback:  remember the part of one source range that is in the
 * window.  forEachSourceRange() is called with one pixel per base, so x and width are
 * the synthetic offset and length of that part. */
{
struct ideoBoxContext *ctx = context;
char *chrom;
int start, end;
if (!syntheticToSourceRange(ctx->chainFile, chromName, winStart + x, winStart + x + width,
                            &chrom, &start, &end))
    return;
struct ideoBox *box;
AllocVar(box);
box->chrom = cloneString(chrom);
box->start = start;
box->end = end;
slAddHead(&ctx->list, box);
}

static void ideoSpaceSource()
/* In a multi-region space, chromName and hChromSize() name the synthetic sequence.  The
 * ideogram shows a source chromosome instead:  the one the first source range in the window
 * is on, the way multi-region view shows the chromosome of its first window.  Fill in that
 * chromosome, its size, and the parts of the source ranges in the window.  Outside a space,
 * leaves ideoChrom NULL.  refs #37788 */
{
if (ideoSpaceDone)
    return;
ideoSpaceDone = TRUE;
char *chainFile = multiRegionSpaceForDb(database);
if (chainFile == NULL)
    return;
struct ideoBoxContext ctx = {chainFile, NULL};
forEachSourceRange(chainFile, chromName, winStart, winEnd, 0, winEnd - winStart,
                   addIdeoBox, &ctx);
slReverse(&ctx.list);
ideoBoxes = ctx.list;
if (ideoBoxes == NULL)
    return;
ideoChrom = ideoBoxes->chrom;
char *twoBitName = multiRegionSpaceSourceTwoBit(database);
if (twoBitName != NULL)
    {
    struct twoBitFile *tbf = twoBitOpen(twoBitName);
    if (twoBitIsSequence(tbf, ideoChrom))
        ideoChromSize = twoBitSeqSize(tbf, ideoChrom);
    twoBitClose(&tbf);
    }
}

char *cytoBandIdeoSpaceChrom()
/* In a multi-region space, the source chromosome the ideogram shows, or NULL if there is
 * none.  NULL outside a space.  refs #37788 */
{
ideoSpaceSource();
return ideoChrom;
}

static char *ideoChromName()
/* The chromosome the ideogram shows. */
{
ideoSpaceSource();
return (ideoChrom != NULL) ? ideoChrom : chromName;
}

static int ideoChromLength(struct track *tg)
/* The size of the chromosome the ideogram shows.  In a space whose source 2bit does not
 * have the chromosome, the end of its last band, so 0 until the bands are loaded. */
{
ideoSpaceSource();
if (ideoChrom == NULL)
    return hChromSize(database, chromName);
if (ideoChromSize > 0)
    return ideoChromSize;
int size = 0;
struct cytoBand *cb;
for (cb = tg->items; cb != NULL; cb = cb->next)
    size = max(size, (int)cb->chromEnd);
return size;
}

static Color cytoBandItemColor(struct track *tg, void *item, struct hvGfx *hvg)
/* Figure out color of band. */
{
return hCytoBandColor(item, hvg, hCytoBandDbIsDmel(database),
	tg->ixColor, tg->ixAltColor, shadesOfGray, maxShade);
}

static char *cytoBandItemName(struct track *tg, void *item)
/* Return name of cytoBand track item. */
{
return hCytoBandName(item, hCytoBandDbIsDmel(database));
}

int cytoBandStart(struct track *tg, void *item)
/* Return the start position of a cytoBand. */
{
return ((struct cytoBand *)item)->chromStart;
}

int cytoBandEnd(struct track *tg, void *item)
/* Return the end position of a cytoBand. */
{
return ((struct cytoBand *)item)->chromEnd;
}

int cytoBandIdeoStart(struct track *tg, void *item)
/* Return the start position of a cytoBand. */
{
return ((struct cytoBand *)item)->chromStart + winStart;
}

int cytoBandIdeoEnd(struct track *tg, void *item)
/* Return the end position of a cytoBand. */
{
return ((struct cytoBand *)item)->chromEnd + winStart;
}

static void cytoBandDrawAt(struct track *tg, void *item,
	struct hvGfx *hvg, int xOff, int y, double scale,
	MgFont *font, Color color, enum trackVisibility vis)
/* Draw cytoBand items. */
{
struct cytoBand *band = item;
int heightPer = tg->heightPer;
int x1,x2,w;

x1 = round((double)((int)tg->itemStart(tg,band) - winStart)*scale) + xOff;
x2 = round((double)((int)tg->itemEnd(tg,band) - winStart)*scale) + xOff;
/* Clip here so that text will tend to be more visible... */
if (x1 < xOff)
    x1 = xOff;
if (x2 > insideX + insideWidth)
    x2 = insideX + insideWidth;
w = x2-x1;
if (w < 1)
    w = 1;

hCytoBandDrawAt(band, hvg, x1, y, w, heightPer, hCytoBandDbIsDmel(database), font,
	mgFontPixelHeight(font), tg->ixColor, tg->ixAltColor,
	shadesOfGray, maxShade);

if(tg->mapsSelf)
    tg->mapItem(tg, hvg, band, band->name, band->name, band->chromStart, band->chromEnd,
		x1, y, w, heightPer);
else
    mapBoxHc(hvg, band->chromStart, band->chromEnd, x1,y,w,heightPer, tg->track,
	     band->name, band->name);
}


static void loadCytoBands(struct track *tg)
/* Load up simpleRepeats from database table to track items. */
{
bedLoadItem(tg, "cytoBand", (ItemLoader)cytoBandLoad);
}

boolean cytoBandsIsLoader(void (*loadItems)(struct track *tg))
/* Is loadItems the cytoBand loader?  See hgTracks.h. */
{
return loadItems == loadCytoBands;
}

static void loadCytoBandsIdeo(struct track *tg)
/* Load up cytoBandIdeo from database table to track items. */
{
if (tg->isBigBed)
    { 
    struct lm *lm = lmInit(0);
    char *chrom = ideoChromName();
    int start = 0;
    int end = ideoChromLength(tg);
    if (end <= 0)
        end = BIGNUM;   // size not known before the bands are loaded:  take them all
    struct bigBedInterval *bb, *bbList = bigBedSelectRange(tg, chrom, start, end, lm);
    char *bedRow[32];
    char startBuf[16], endBuf[16];

    for (bb = bbList; bb != NULL; bb = bb->next)
        {
        bigBedIntervalToRow(bb, chrom, startBuf, endBuf, bedRow, ArraySize(bedRow));
        struct cytoBand *bed = cytoBandLoad(bedRow);
        slAddHead(&tg->items, bed);
        }
    slReverse(&tg->items);
    lmCleanup(&lm);
    return;
    }
char query[256];
sqlSafef(query, sizeof(query),
      "select * from cytoBandIdeo where chrom like '%s'", ideoChromName());
if(hTableExists(database, "cytoBandIdeo"))
    bedLoadItemByQuery(tg, "cytoBandIdeo", query, (ItemLoader)cytoBandLoad);
if(slCount(tg->items) == 0)
    {
    tg->limitedVisSet = TRUE;
    tg->limitedVis = tvHide;
    }
}

static void freeCytoBands(struct track *tg)
/* Free up isochore items. */
{
cytoBandFreeList((struct cytoBand**)&tg->items);
}

static void drawIdeoBox(struct hvGfx *hvg, int x1, int x2, int yOff, int yBorder)
/* Outline x1..x2 of the ideogram in red, two pixels thick. */
{
hvGfxBox(hvg, x1, yOff+1,             x2-x1, 2,       MG_RED);
hvGfxBox(hvg, x1, yOff + yBorder - 1, x2-x1, 2,       MG_RED);
hvGfxBox(hvg, x1, yOff+1,             2,     yBorder, MG_RED);
hvGfxBox(hvg, x2, yOff+1,             2,     yBorder, MG_RED);
}

void cytoBandIdeoDraw(struct track *tg,
		      int seqStart, int seqEnd,
		      struct hvGfx *hvg, int xOff, int yOff, int width,
		      MgFont *font, Color color, enum trackVisibility vis)
/* Draw the entire chromosome with a little red box around our
   current position. */
{
double scale = 0;
int xBorder = 4;
int x1, x2;
int yBorder = 0;
int chromSize = ideoChromLength(tg);
struct cytoBand *cbList = NULL, *cb = NULL;
if (chromSize <= 0)
    return;
scale = (double) (width - (2 * xBorder)) / chromSize;

/* Subtrack 10 for the 5 pixels buffer on either side. */
tg->heightPer -= 11;
tg->lineHeight -= 11;

/* Time to draw the bands. */
hvGfxSetClip(hvg, xOff, yOff, width, tg->height);
genericDrawItems(tg, 0, chromSize, hvg, xOff+xBorder, yOff+5, width-(2*xBorder), font, color, tvDense);

x1 = round((winStart)*scale) + xOff + xBorder -1;
x2 = round((winEnd)*scale) + xOff + xBorder -1;
if(x1 >= x2)
    x2 = x1+1;
yBorder = tg->heightPer + 7 + 1;


/* Draw an outline around chromosome for visualization purposes. Helps
 to make the chromosome look better. */
hvGfxLine(hvg, xOff+xBorder, yOff+4, xOff+width-xBorder, yOff+4, MG_BLACK);
hvGfxLine(hvg, xOff+xBorder, yOff+yBorder-3, xOff+width-xBorder, yOff+yBorder-3, MG_BLACK);
hvGfxLine(hvg, xOff+xBorder, yOff+4, xOff+xBorder, yOff+yBorder-3, MG_BLACK);
hvGfxLine(hvg, xOff+width-xBorder, yOff+4, xOff+width-xBorder, yOff+yBorder-3, MG_BLACK);

/* Find and draw the centromere which is defined as the
 two bands with gieStain "acen" */
cbList = tg->items;
for(cb = cbList; cb != NULL; cb = cb->next)
    {
    /* If centromere do some drawing. */
    if(sameString(cb->gieStain, "acen"))
	{
	int cenLeft, cenRight, cenTop, cenBottom;

	/* Get the coordinates of the edges of the centromere. */
	cenLeft = round((cb->chromStart)*scale) + xOff + xBorder;
	cenRight = round((cb->next->chromEnd)*scale) + xOff + xBorder;
	cenTop = yOff+4;
	cenBottom = yOff + yBorder - 3;

	/* Draw centromere itself. */
	hCytoBandDrawCentromere(hvg, cenLeft, cenTop, cenRight - cenLeft,
	     cenBottom-cenTop+1, MG_WHITE, hCytoBandCentromereColor(hvg));
	break;
	}
    }

/* Draw a red box around all positions in windows for this chromName.  
 * Double thick so two pixels thick each. */
struct window *window;
for (window=windows; window; window=window->next)
    {
    if (ideoChrom != NULL)
        break;      // the one window of a space is synthetic;  its ranges come next
    if (!sameString(chromName, window->chromName))
	continue;

    x1 = round((window->winStart)*scale) + xOff + xBorder -1;
    x2 = round((window->winEnd)*scale) + xOff + xBorder -1;

    drawIdeoBox(hvg, x1, x2, yOff, yBorder);

    }
struct ideoBox *box;
for (box = ideoBoxes; box != NULL; box = box->next)
    {
    if (!sameString(ideoChrom, box->chrom))
	continue;

    x1 = round((box->start)*scale) + xOff + xBorder -1;
    x2 = round((box->end)*scale) + xOff + xBorder -1;

    drawIdeoBox(hvg, x1, x2, yOff, yBorder);
    }

hvGfxUnclip(hvg);

/* Put back the lineHeight for the track
   now that we are done spoofing tgDrawItems(). */
tg->heightPer += 11;
tg->lineHeight += 11;
}

void cytoBandIdeoMapItem(struct track *tg, struct hvGfx *hvg, void *item,
			    char *itemName, char *mapItemName, int start, int end,
			    int x, int y, int width, int height)
/* Print out a box to jump to band in browser window .*/
{
struct cytoBand *cb = item;

x = hvGfxAdjXW(hvg, x, width);

hPrintf("<AREA SHAPE=RECT COORDS=\"%d,%d,%d,%d\" ", x, y, x+width, y+height);
hPrintf("HREF=\"#\" class='cytoBand'");
mapStatusMessage("%s %s:%d-%d", (cb->name==NULL?"":cb->name),cb->chrom, cb->chromStart+1, cb->chromEnd);
hPrintf(">\n");

}

int cytoBandIdeoTotalHeight(struct track *tg, enum trackVisibility vis)
/* Return the (nonstandard) height of the cytoBandIdeo track. */
{
tg->heightPer = tl.fontHeight + 11;
tg->lineHeight = tl.fontHeight + 11;
tg->limitedVisSet = TRUE;
if(vis != tvHide && slCount(tg->items) > 0)
    {
    tg->limitedVis = tvDense;
    tg->height = tg->lineHeight;
    }
else
    {
    tg->limitedVis = tvHide;
    tg->height = 0;
    }
return tg->height;
}

void cytoBandIdeoMethods(struct track *tg)
/* Make track for simple repeats. */
{
tg->totalHeight = cytoBandIdeoTotalHeight;
tg->mapItem = cytoBandIdeoMapItem;
tg->mapsSelf = TRUE;
tg->itemStart = cytoBandIdeoStart;
tg->itemEnd = cytoBandIdeoEnd;
tg->loadItems = loadCytoBandsIdeo;
tg->freeItems = freeCytoBands;
tg->drawItems = cytoBandIdeoDraw;
tg->drawItemAt = cytoBandDrawAt;
tg->itemColor = cytoBandItemColor;
tg->itemName = cytoBandItemName;
tg->drawName = TRUE;
}

void cytoBandMethods(struct track *tg)
/* Make track for simple repeats. */
{
tg->itemStart = cytoBandStart;
tg->itemEnd = cytoBandEnd;
tg->loadItems = loadCytoBands;
tg->freeItems = freeCytoBands;
tg->drawItems = genericDrawItems;
tg->drawItemAt = cytoBandDrawAt;
tg->itemColor = cytoBandItemColor;
tg->itemName = cytoBandItemName;
tg->drawName = TRUE;
}



