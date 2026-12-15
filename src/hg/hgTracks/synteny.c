/* synteny.c - two-genome view: a pseudo-track at the bottom of the image that draws
 * the chain blocks of the current window as ribbons down to a second assembly
 * (e.g. hg38 -> mouse), with a ruler and the genes of that assembly underneath.
 * Shown only when hg.conf has syntenyTrack=on. */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "hash.h"
#include "dystring.h"
#include "obscure.h"
#include "jksql.h"
#include "hdb.h"
#include "trackHub.h"
#include "hgConfig.h"
#include "hgTracks.h"
#include "genePred.h"
#include "gfxPoly.h"
#include "synteny.h"

#define SYN_RIBBON_HEIGHT 120     /* pixels for the ribbons between the two genomes */
#define SYN_GENE_ROWS 5           /* max rows of genes of the other assembly */
#define SYN_MAX_CHAINS 200        /* most chains read for one window */
#define SYN_LINK_WINDOW 5000000   /* above this window size, draw whole chains, not links */

struct synBlock
/* One aligned block, clipped to the window, in forward coordinates of both genomes. */
    {
    struct synBlock *next;
    int tStart, tEnd;       /* in this assembly */
    int qStart, qEnd;       /* in the other assembly, forward strand */
    };

struct synChain
/* One chain overlapping the window. */
    {
    struct synChain *next;
    int id;
    double score;
    char *qName;
    char qStrand;
    int qSize;
    int qMin, qMax;          /* projected range of the window's blocks, forward strand */
    long long covered;       /* aligned bases of this assembly inside the window */
    struct synBlock *blocks;
    };

struct synGene
/* One gene of the other assembly. */
    {
    struct synGene *next;
    struct genePred *gp;
    int row;
    };

struct synData
/* All that is drawn by the track. */
    {
    char *chainTable;       /* e.g. chainMm39 */
    char *otherDb;          /* e.g. mm39 */
    char *qName;            /* chrom shown at the bottom */
    int qStart, qEnd;       /* range shown at the bottom */
    boolean flip;           /* other assembly drawn right to left */
    struct synChain *chains;    /* the chains on qName:qStart-qEnd that are drawn */
    int elsewhere;          /* number of chains that go somewhere else */
    struct synGene *genes;
    int geneRows;
    char *message;          /* shown instead of everything else, if set */
    };

static char *otherDbFromChainTable(char *table)
/* chainMm39 -> mm39.  Returns NULL if the name does not look like a chain table. */
{
if (!startsWith("chain", table) || strlen(table) < 7)
    return NULL;
char *db = cloneString(table + strlen("chain"));
db[0] = tolower(db[0]);
return db;
}

static char *syntenyChainTable(struct sqlConnection *conn)
/* Chain table to use: the cart's choice, else the first that exists in a short list. */
{
char *cartChoice = cartOptionalString(cart, SYNTENY_TRACK_NAME ".chain");
if (cartChoice != NULL && otherDbFromChainTable(cartChoice) != NULL
 && sqlTableExists(conn, cartChoice))
    return cartChoice;
static char *defaults[] = {"chainMm39", "chainMm10", "chainHg38", "chainHg19", "chainDanRer11",
                           "chainGalGal6"};
int i;
for (i = 0; i < ArraySize(defaults); i++)
    {
    if (!sameWord(defaults[i] + strlen("chain"), database) && sqlTableExists(conn, defaults[i]))
        return defaults[i];
    }
return NULL;
}

static void addBlock(struct synChain *ch, int tStart, int tEnd, int qStart)
/* Clip one ungapped block to the window and add it to ch, in forward coordinates. */
{
if (tEnd <= winStart || tStart >= winEnd)
    return;
if (tStart < winStart)
    {
    qStart += winStart - tStart;
    tStart = winStart;
    }
if (tEnd > winEnd)
    tEnd = winEnd;
int qEnd = qStart + (tEnd - tStart);
if (ch->qStrand == '-')
    {
    int s = ch->qSize - qEnd;
    qEnd = ch->qSize - qStart;
    qStart = s;
    }
struct synBlock *b;
AllocVar(b);
b->tStart = tStart;
b->tEnd = tEnd;
b->qStart = qStart;
b->qEnd = qEnd;
slAddHead(&ch->blocks, b);
if (ch->blocks->next == NULL)
    {
    ch->qMin = qStart;
    ch->qMax = qEnd;
    }
ch->qMin = min(ch->qMin, qStart);
ch->qMax = max(ch->qMax, qEnd);
ch->covered += tEnd - tStart;
}

static struct synChain *loadChains(struct sqlConnection *conn, char *table)
/* Load the chains overlapping the window, with their blocks clipped to it. */
{
struct dyString *dy = sqlDyStringCreate("select id,score,qName,qStrand,qSize,tStart,tEnd,"
                                         "qStart,qEnd from %s where ", table);
hAddBinToQuery(winStart, winEnd, dy);
sqlDyStringPrintf(dy, "tName='%s' and tEnd>%d and tStart<%d order by score desc limit %d",
                  chromName, winStart, winEnd, SYN_MAX_CHAINS);
struct synChain *chains = NULL, *ch;
struct hash *idHash = hashNew(10);
struct sqlResult *sr = sqlGetResult(conn, dy->string);
char **row;
boolean useLinks = (winEnd - winStart <= SYN_LINK_WINDOW);
while ((row = sqlNextRow(sr)) != NULL)
    {
    AllocVar(ch);
    ch->id = sqlUnsigned(row[0]);
    ch->score = atof(row[1]);
    ch->qName = cloneString(row[2]);
    ch->qStrand = row[3][0];
    ch->qSize = sqlUnsigned(row[4]);
    if (!useLinks)
        {
        /* zoomed out: the chain as one block, linear from start to end */
        int tStart = sqlUnsigned(row[5]), tEnd = sqlUnsigned(row[6]);
        int qStart = sqlUnsigned(row[7]), qEnd = sqlUnsigned(row[8]);
        double ratio = (double)(qEnd - qStart) / max(1, tEnd - tStart);
        int cs = max(tStart, winStart), ce = min(tEnd, winEnd);
        int qs = qStart + (cs - tStart) * ratio;
        int qe = qStart + (ce - tStart) * ratio;
        /* addBlock assumes equal lengths, so pass qs and fix the end below */
        addBlock(ch, cs, ce, qs);
        if (ch->blocks)
            {
            if (ch->qStrand == '-')
                ch->blocks->qStart = ch->qSize - qe;
            else
                ch->blocks->qEnd = qe;
            ch->qMin = ch->blocks->qStart;
            ch->qMax = ch->blocks->qEnd;
            }
        }
    char key[16];
    safef(key, sizeof key, "%d", ch->id);
    hashAdd(idHash, key, ch);
    slAddHead(&chains, ch);
    }
sqlFreeResult(&sr);
dyStringFree(&dy);
if (chains == NULL)
    {
    hashFree(&idHash);
    return NULL;
    }

if (useLinks)
    {
    dy = sqlDyStringCreate("select chainId,tStart,tEnd,qStart from %sLink where ", table);
    hAddBinToQuery(winStart, winEnd, dy);
    sqlDyStringPrintf(dy, "tName='%s' and tEnd>%d and tStart<%d and chainId in (",
                      chromName, winStart, winEnd);
    for (ch = chains; ch != NULL; ch = ch->next)
        {
        sqlDyStringPrintf(dy, "%d", ch->id);
        if (ch->next)
            sqlDyStringPrintf(dy, ",");
        else
            sqlDyStringPrintf(dy, ")");
        }
    sr = sqlGetResult(conn, dy->string);
    while ((row = sqlNextRow(sr)) != NULL)
        {
        ch = hashFindVal(idHash, row[0]);
        if (ch != NULL)
            addBlock(ch, sqlUnsigned(row[1]), sqlUnsigned(row[2]), sqlUnsigned(row[3]));
        }
    sqlFreeResult(&sr);
    dyStringFree(&dy);
    }
hashFree(&idHash);
slReverse(&chains);
return chains;
}

static void addLinearBlock(struct synChain *ch, int tStart, int tEnd, int qLo, int qHi)
/* Add a block whose two sides can differ in length (forward q coordinates), clipped to the
 * window by linear interpolation.  On the '-' strand, tStart pairs with qHi. */
{
if (tEnd <= winStart || tStart >= winEnd || tEnd <= tStart)
    return;
double ratio = (double)(qHi - qLo) / (tEnd - tStart);
int cs = max(tStart, winStart), ce = min(tEnd, winEnd);
int qs, qe;
if (ch->qStrand == '-')
    {
    qe = qHi - (cs - tStart) * ratio;
    qs = qHi - (ce - tStart) * ratio;
    }
else
    {
    qs = qLo + (cs - tStart) * ratio;
    qe = qLo + (ce - tStart) * ratio;
    }
struct synBlock *b;
AllocVar(b);
b->tStart = cs;
b->tEnd = ce;
b->qStart = qs;
b->qEnd = qe;
if (ch->blocks == NULL)
    {
    ch->qMin = qs;
    ch->qMax = qe;
    }
slAddHead(&ch->blocks, b);
ch->qMin = min(ch->qMin, qs);
ch->qMax = max(ch->qMax, qe);
ch->covered += ce - cs;
}

struct synNetRec
/* One row of a net table. */
    {
    struct synNetRec *next;
    int level;
    int tStart, tEnd, qStart, qEnd;
    char strand;
    char *qName;
    boolean isGap;
    };

static int netRecCmp(const void *va, const void *vb)
/* Sort by tStart. */
{
const struct synNetRec *a = *((struct synNetRec **)va);
const struct synNetRec *b = *((struct synNetRec **)vb);
return a->tStart - b->tStart;
}

static struct synChain *loadNet(struct sqlConnection *conn, char *netTable, int minSize)
/* Zoomed out: one synChain per net fill, split at the gaps in it that are at least minSize
 * bases on this assembly. */
{
struct dyString *dy = sqlDyStringCreate("select level,tStart,tEnd,qStart,qEnd,strand,qName,type"
                                         " from %s where ", netTable);
hAddBinToQuery(winStart, winEnd, dy);
sqlDyStringPrintf(dy, "tName='%s' and tEnd>%d and tStart<%d and tEnd-tStart>=%d",
                  chromName, winStart, winEnd, minSize);
struct synNetRec *fills = NULL, *gaps = NULL, *r;
struct sqlResult *sr = sqlGetResult(conn, dy->string);
char **row;
while ((row = sqlNextRow(sr)) != NULL)
    {
    AllocVar(r);
    r->level = sqlUnsigned(row[0]);
    r->tStart = sqlUnsigned(row[1]);
    r->tEnd = sqlUnsigned(row[2]);
    r->qStart = sqlUnsigned(row[3]);
    r->qEnd = sqlUnsigned(row[4]);
    r->strand = row[5][0];
    r->qName = cloneString(row[6]);
    r->isGap = sameString(row[7], "gap");
    if (r->isGap)
        slAddHead(&gaps, r);
    else
        slAddHead(&fills, r);
    }
sqlFreeResult(&sr);
dyStringFree(&dy);
slSort(&gaps, netRecCmp);

struct synChain *chains = NULL;
struct synNetRec *f;
for (f = fills; f != NULL; f = f->next)
    {
    struct synChain *ch;
    AllocVar(ch);
    ch->qName = f->qName;
    ch->qStrand = f->strand;
    ch->qSize = BIGNUM;
    /* walk the gaps directly inside this fill */
    int tPrev = f->tStart;
    int qPrevLo = f->qStart, qPrevHi = f->qEnd;   /* q range not yet used */
    struct synNetRec *g;
    for (g = gaps; g != NULL; g = g->next)
        {
        if (g->level != f->level + 1 || g->tStart < f->tStart || g->tEnd > f->tEnd)
            continue;
        if (f->strand == '-')
            {
            addLinearBlock(ch, tPrev, g->tStart, g->qEnd, qPrevHi);
            qPrevHi = g->qStart;
            }
        else
            {
            addLinearBlock(ch, tPrev, g->tStart, qPrevLo, g->qStart);
            qPrevLo = g->qEnd;
            }
        tPrev = g->tEnd;
        }
    addLinearBlock(ch, tPrev, f->tEnd, qPrevLo, qPrevHi);
    slReverse(&ch->blocks);
    slAddHead(&chains, ch);
    }
return chains;
}

static void loadGenes(struct synData *sd)
/* Load the genes of the other assembly in the region shown, one transcript per gene. */
{
if (!hDbExists(sd->otherDb))
    return;
struct sqlConnection *conn = hAllocConn(sd->otherDb);
char *table = NULL;
if (sqlTableExists(conn, "ncbiRefSeqCurated"))
    table = "ncbiRefSeqCurated";
else if (sqlTableExists(conn, "refGene"))
    table = "refGene";
if (table == NULL)
    {
    hFreeConn(&conn);
    return;
    }
int rowOffset;
struct sqlResult *sr = hRangeQuery(conn, table, sd->qName, sd->qStart, sd->qEnd, NULL,
                                   &rowOffset);
struct hash *best = hashNew(10);
struct genePred *all = NULL;
char **row;
while ((row = sqlNextRow(sr)) != NULL)
    {
    struct genePred *gp = genePredLoad(row + rowOffset);
    char *name2 = row[rowOffset + 11];
    if (!isEmpty(name2))
        {
        freeMem(gp->name);
        gp->name = cloneString(name2);
        }
    struct genePred *old = hashFindVal(best, gp->name);
    if (old == NULL || (old->txEnd - old->txStart) < (gp->txEnd - gp->txStart))
        hashReplace(best, gp->name, gp);
    slAddHead(&all, gp);
    }
sqlFreeResult(&sr);
hFreeConn(&conn);

struct hashEl *hel, *helList = hashElListHash(best);
for (hel = helList; hel != NULL; hel = hel->next)
    {
    struct synGene *g;
    AllocVar(g);
    g->gp = hel->val;
    slAddHead(&sd->genes, g);
    }
hashElFreeList(&helList);
hashFree(&best);
}

static int synQx(struct synData *sd, int q, int xOff, int width)
/* Pixel x of position q of the other assembly. */
{
double scale = (double)width / max(1, sd->qEnd - sd->qStart);
if (sd->flip)
    return xOff + (sd->qEnd - q) * scale;
return xOff + (q - sd->qStart) * scale;
}

static int synTx(int t, int xOff, int width)
/* Pixel x of position t of this assembly. */
{
double scale = (double)width / max(1, winEnd - winStart);
return xOff + (t - winStart) * scale;
}

static int geneCmpStart(const void *va, const void *vb)
/* Sort genes by start. */
{
const struct synGene *a = *((struct synGene **)va);
const struct synGene *b = *((struct synGene **)vb);
return a->gp->txStart - b->gp->txStart;
}

static void packGenes(struct synData *sd, MgFont *font, int width)
/* Assign genes to rows, room for the label on the left. */
{
slSort(&sd->genes, geneCmpStart);
if (sd->flip)
    slReverse(&sd->genes);
int rowEnd[SYN_GENE_ROWS];
int i;
for (i = 0; i < SYN_GENE_ROWS; i++)
    rowEnd[i] = -100000;
struct synGene *g;
for (g = sd->genes; g != NULL; g = g->next)
    {
    int x1 = synQx(sd, g->gp->txStart, 0, width), x2 = synQx(sd, g->gp->txEnd, 0, width);
    if (x1 > x2)
        {
        int t = x1;
        x1 = x2;
        x2 = t;
        }
    int labelStart = x1 - mgFontStringWidth(font, g->gp->name) - 4;
    g->row = -1;
    for (i = 0; i < SYN_GENE_ROWS; i++)
        {
        if (labelStart > rowEnd[i])
            {
            g->row = i;
            rowEnd[i] = x2 + 2;
            sd->geneRows = max(sd->geneRows, i + 1);
            break;
            }
        }
    }
}

static void syntenyLoad(struct track *tg)
/* Load the chains, pick the region of the other assembly to show, load its genes. */
{
struct synData *sd;
AllocVar(sd);
tg->customPt = sd;
if (windows != NULL && windows->next != NULL)
    return;     // syntenyDraw says it is not available in multi-region mode
if (trackHubDatabase(database))
    {
    sd->message = "No chain table to another assembly found for this assembly.";
    return;
    }
struct sqlConnection *conn = hAllocConn(database);
sd->chainTable = syntenyChainTable(conn);
if (sd->chainTable == NULL)
    {
    sd->message = "No chain table to another assembly found for this assembly.";
    hFreeConn(&conn);
    return;
    }
sd->otherDb = otherDbFromChainTable(sd->chainTable);
struct synChain *chains = NULL;
char netTable[256];
safef(netTable, sizeof netTable, "net%s", sd->chainTable + strlen("chain"));
if (winEnd - winStart > SYN_LINK_WINDOW && sqlTableExists(conn, netTable))
    {
    int bpPerPix = (winEnd - winStart) / max(1, insideWidth);
    chains = loadNet(conn, netTable, 2 * bpPerPix);
    }
else
    chains = loadChains(conn, sd->chainTable);
hFreeConn(&conn);

/* best chain: most aligned bases in the window */
struct synChain *ch, *best = NULL;
for (ch = chains; ch != NULL; ch = ch->next)
    if (ch->blocks != NULL && (best == NULL || ch->covered > best->covered))
        best = ch;
if (best == NULL)
    {
    sd->message = "No alignment to the other assembly in this window.";
    return;
    }
sd->qName = best->qName;
sd->flip = (best->qStrand == '-');
int qMin = best->qMin, qMax = best->qMax;
int winSize = winEnd - winStart;
/* add the chains that land near the best one, on the same strand */
struct synChain *next, *keep = NULL;
for (ch = chains; ch != NULL; ch = next)
    {
    next = ch->next;
    if (ch->blocks == NULL)
        continue;
    if (sameString(ch->qName, best->qName)
     && ch->qMax > best->qMin - winSize && ch->qMin < best->qMax + winSize)
        {
        qMin = min(qMin, ch->qMin);
        qMax = max(qMax, ch->qMax);
        slAddHead(&keep, ch);
        }
    else if (ch->covered * 100 >= winSize)
        sd->elsewhere++;
    }
slReverse(&keep);
sd->chains = keep;
int pad = (qMax - qMin) / 20 + 1;
sd->qStart = max(0, qMin - pad);
int qSize = best->qSize;
if (qSize == BIGNUM && hDbExists(sd->otherDb))
    qSize = hChromSize(sd->otherDb, sd->qName);
sd->qEnd = min(qSize, qMax + pad);
loadGenes(sd);
}

static int syntenyHeight(struct track *tg, enum trackVisibility vis)
/* Height of the track. */
{
if (vis == tvHide)
    tg->height = 0;
else
    tg->height = SYN_RIBBON_HEIGHT + 3 * tl.fontHeight + 8 + SYN_GENE_ROWS * (tl.fontHeight + 3);
return tg->height;
}

static void drawRibbon(struct hvGfx *hvg, int tx1, int tx2, int qx1, int qx2, int yTop,
                       int yBot, Color color)
/* Draw one trapezoid from [tx1,tx2] at yTop to [qx1,qx2] at yBot. */
{
if (tx2 <= tx1)
    tx2 = tx1 + 1;
if (qx2 == qx1)
    qx2 = qx1 + 1;
struct gfxPoly *poly = gfxPolyNew();
gfxPolyAddPoint(poly, tx1, yTop);
gfxPolyAddPoint(poly, tx2, yTop);
gfxPolyAddPoint(poly, qx2, yBot);
gfxPolyAddPoint(poly, qx1, yBot);
hvGfxDrawPoly(hvg, poly, color, TRUE);
gfxPolyFree(&poly);
}

static void drawChain(struct hvGfx *hvg, struct synData *sd, struct synChain *ch, int xOff,
                      int width, int yTop, int yBot, Color color)
/* Draw the blocks of one chain, merging those that are closer than a pixel. */
{
int tx1 = 0, tx2 = 0, qx1 = 0, qx2 = 0;
boolean have = FALSE;
struct synBlock *b;
for (b = ch->blocks; b != NULL; b = b->next)
    {
    int bt1 = synTx(b->tStart, xOff, width), bt2 = synTx(b->tEnd, xOff, width);
    int bq1 = synQx(sd, b->qStart, xOff, width), bq2 = synQx(sd, b->qEnd, xOff, width);
    /* keep the q pair oriented the same way as the t pair */
    if ((ch->qStrand == '-') != sd->flip)
        {
        int t = bq1;
        bq1 = bq2;
        bq2 = t;
        }
    /* merge with the previous block when both ends continue it within a pixel */
    if (have && abs(bt1 - tx2) <= 1 && abs(bq1 - qx2) <= 1)
        {
        tx2 = bt2;
        qx2 = bq2;
        continue;
        }
    if (have)
        drawRibbon(hvg, tx1, tx2, qx1, qx2, yTop, yBot, color);
    tx1 = bt1;
    tx2 = bt2;
    qx1 = bq1;
    qx2 = bq2;
    have = TRUE;
    }
if (have)
    drawRibbon(hvg, tx1, tx2, qx1, qx2, yTop, yBot, color);
}

static int blockCmpT(const void *va, const void *vb)
/* Sort blocks by tStart. */
{
const struct synBlock *a = *((struct synBlock **)va);
const struct synBlock *b = *((struct synBlock **)vb);
return a->tStart - b->tStart;
}

static void addLink(struct track *tg, struct hvGfx *hvg, int x1, int y1, int x2, int y2,
                    char *otherDb, char *position, char *title)
/* Add a map box that opens the other assembly at position. */
{
if (theImgBox == NULL || curImgTrack == NULL || x2 <= x1)
    return;
char link[2048];
safef(link, sizeof link, "hgTracks?db=%s&position=%s&%s=%s", cgiEncode(otherDb),
      cgiEncode(position), SYNTENY_TRACK_NAME, "full");
int x = hvGfxAdjXW(hvg, x1, x2 - x1);
imgTrackAddMapItem(curImgTrack, link, title, x, y1, x + (x2 - x1), y2, tg->track, title);
}

static long niceStep(long range, int ticks)
/* A round step that gives about ticks ticks over range. */
{
long step = 1;
while (step * ticks < range)
    {
    if (step * 2 * ticks >= range)
        return step * 2;
    if (step * 5 * ticks >= range)
        return step * 5;
    step *= 10;
    }
return step;
}

static void drawRuler(struct track *tg, struct hvGfx *hvg, struct synData *sd, int xOff,
                      int y, int width, MgFont *font)
/* Draw the title line and the ruler of the other assembly. */
{
int fh = tl.fontHeight;
char title[512];
char *org = hOrganism(sd->otherDb);
char startBuf[32], endBuf[32];
sprintLongWithCommas(startBuf, sd->qStart + 1);
sprintLongWithCommas(endBuf, sd->qEnd);
safef(title, sizeof title, "%s %s %s:%s-%s%s", org ? org : "", sd->otherDb, sd->qName,
      startBuf, endBuf, sd->flip ? "  (reverse strand, drawn right to left)" : "");
hvGfxText(hvg, xOff + 2, y, MG_BLACK, font, title);
char pos[256];
safef(pos, sizeof pos, "%s:%d-%d", sd->qName, sd->qStart + 1, sd->qEnd);
addLink(tg, hvg, xOff, y, xOff + width, y + fh, sd->otherDb, pos,
        "Open this region in the other assembly");
if (sd->elsewhere > 0)
    {
    char other[128];
    safef(other, sizeof other, "%d more chain%s map elsewhere", sd->elsewhere,
          sd->elsewhere > 1 ? "s" : "");
    int w = mgFontStringWidth(font, other);
    hvGfxText(hvg, xOff + width - w - 2, y, MG_GRAY, font, other);
    }
y += fh + 2;
hvGfxBox(hvg, xOff, y, width, 1, MG_BLACK);
long step = niceStep(sd->qEnd - sd->qStart, 12);
long t;
int lastLabelX = -100000;   /* center of the last label, labels can run right to left */
for (t = ((long)sd->qStart / step + 1) * step; t < sd->qEnd; t += step)
    {
    int x = synQx(sd, t, xOff, width);
    hvGfxBox(hvg, x, y, 1, 4, MG_BLACK);
    char buf[32];
    sprintLongWithCommas(buf, t);
    int w = mgFontStringWidth(font, buf);
    int lx = x - w / 2;
    if (abs(x - lastLabelX) > w + 8 && lx > xOff && lx + w < xOff + width)
        {
        hvGfxText(hvg, lx, y + 5, MG_BLACK, font, buf);
        lastLabelX = x;
        }
    }
}

static void drawGenes(struct track *tg, struct hvGfx *hvg, struct synData *sd, int xOff,
                      int y, int width, MgFont *font)
/* Draw the genes of the other assembly, packed. */
{
int rowH = tl.fontHeight + 3;
Color geneCol = hvGfxFindColorIx(hvg, 12, 12, 120);
struct synGene *g;
for (g = sd->genes; g != NULL; g = g->next)
    {
    if (g->row < 0)
        continue;
    struct genePred *gp = g->gp;
    int ry = y + g->row * rowH;
    int mid = ry + rowH / 2;
    int x1 = synQx(sd, gp->txStart, xOff, width), x2 = synQx(sd, gp->txEnd, xOff, width);
    if (x1 > x2)
        {
        int t = x1;
        x1 = x2;
        x2 = t;
        }
    hvGfxBox(hvg, x1, mid, max(1, x2 - x1), 1, geneCol);
    int i;
    for (i = 0; i < gp->exonCount; i++)
        {
        int e1 = synQx(sd, gp->exonStarts[i], xOff, width);
        int e2 = synQx(sd, gp->exonEnds[i], xOff, width);
        if (e1 > e2)
            {
            int t = e1;
            e1 = e2;
            e2 = t;
            }
        hvGfxBox(hvg, e1, ry + 2, max(1, e2 - e1), rowH - 4, geneCol);
        }
    int w = mgFontStringWidth(font, gp->name);
    if (x1 - w - 3 >= xOff)
        hvGfxText(hvg, x1 - w - 3, ry + 1, geneCol, font, gp->name);
    char pos[256], title[256];
    safef(pos, sizeof pos, "%s:%d-%d", gp->chrom, gp->txStart + 1, gp->txEnd);
    safef(title, sizeof title, "%s (%s %s)", gp->name, sd->otherDb, pos);
    addLink(tg, hvg, max(xOff, x1 - w - 3), ry, max(x2, x1 + 2), ry + rowH, sd->otherDb, pos,
            title);
    }
}

static void syntenyDraw(struct track *tg, int seqStart, int seqEnd,
                        struct hvGfx *hvg, int xOff, int yOff, int width,
                        MgFont *font, Color color, enum trackVisibility vis)
/* Draw ribbons, the other assembly's ruler and its genes. */
{
struct synData *sd = tg->customPt;
if (sd == NULL)
    return;
if (windows != NULL && windows->next != NULL)
    {
    hvGfxText(hvg, xOff + 2, yOff + 2, MG_GRAY, font,
              "The two-genome view is not available in multi-region mode.");
    return;
    }
if (sd->message != NULL)
    {
    hvGfxText(hvg, xOff + 2, yOff + 2, MG_GRAY, font, sd->message);
    return;
    }
Color plusCol = hvGfxFindAlphaColorIx(hvg, 40, 90, 200, 110);
Color minusCol = hvGfxFindAlphaColorIx(hvg, 210, 60, 40, 110);
int yTop = yOff;
int yBot = yOff + SYN_RIBBON_HEIGHT;
struct synChain *ch;
for (ch = sd->chains; ch != NULL; ch = ch->next)
    {
    slSort(&ch->blocks, blockCmpT);
    boolean inverted = ((ch->qStrand == '-') != sd->flip);
    drawChain(hvg, sd, ch, xOff, width, yTop, yBot, inverted ? minusCol : plusCol);
    }
drawRuler(tg, hvg, sd, xOff, yBot + 2, width, font);
packGenes(sd, font, width);
drawGenes(tg, hvg, sd, xOff, yBot + 2 * tl.fontHeight + 12, width, font);
}

struct track *syntenyTg()
/* Make the two-genome pseudo-track, or NULL if it is switched off in hg.conf. */
{
if (!cfgOptionBooleanDefault("syntenyTrack", FALSE))
    return NULL;
struct track *tg = trackNew();
tg->track = SYNTENY_TRACK_NAME;
tg->table = tg->track;
tg->canPack = FALSE;
tg->visibility = tvHide;
tg->hasUi = FALSE;
tg->shortLabel = cloneString("Two-genome view");
tg->longLabel = cloneString("Two-genome view: chains to a second assembly, drawn at the bottom");
tg->loadItems = syntenyLoad;
tg->drawItems = syntenyDraw;
tg->totalHeight = syntenyHeight;
tg->mapsSelf = TRUE;
tg->priority = 1000;
tg->defaultPriority = tg->priority;
tg->groupName = "compGeno";
tg->defaultGroupName = cloneString(tg->groupName);

struct trackDb *tdb;
AllocVar(tdb);
tdb->track = cloneString(tg->track);
tdb->table = cloneString(tg->table);
tdb->visibility = tg->visibility;
tdb->shortLabel = cloneString(tg->shortLabel);
tdb->longLabel = cloneString(tg->longLabel);
tdb->grp = cloneString(tg->groupName);
tdb->priority = tg->priority;
tdb->canPack = tg->canPack;
tdb->type = cloneString("synteny");
trackDbPolish(tdb);
tg->tdb = tdb;
return tg;
}
