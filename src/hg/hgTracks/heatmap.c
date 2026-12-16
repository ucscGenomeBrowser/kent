#include "common.h"
#include "hgTracks.h"
#include "bigBed.h"
#include "spaceSaver.h" // going to need this eventually to pack them?  Or not?  Can maybe remove?
#include "mouseOver.h"  // probably want to handle custom mouseover
#include "vGfx.h"
#include "htmlColor.h"

#include "heatmap.h"
#include "jsonParse.h"
#include "errCatch.h"
#include "web.h"

// Need a bedRow with enough fields to accommodate the extra 7 fields, plus one more for any additional
// stuff (like extra fields) that we're not going to make use of here.
#define HEATMAP_EXTRA_FIELD_COUNT 7
#define HEATMAP_FIELD_COUNT 12 + HEATMAP_EXTRA_FIELD_COUNT + 1

#define HEATMAP_COLOR_STEPS 20

#define BG_COLOR_TDB_SETTING "heatmap.background"
#define DENSE_TDB_SETTING "heatmap.dense"
#define MOUSEOVER_TDB_SETTING "heatmap.mouseOver"
#define MOUSEOVER_MAX_EXPORT 16
#define CROP_LABELS_TDB_SETTING "heatmap.cropLabels"

struct heatmap *heatmapNew(int rows, int cols)
/* Allocate a new heatmap structure and return it */
{
struct heatmap *h = NULL;
AllocVar(h);
h->rows = rows;
h->cols = cols;
AllocArray(h->rowLabels, rows);
AllocArray(h->scores, rows*cols);
AllocArray(h->special, rows*cols);
AllocArray(h->itemLabels, rows*cols);
AllocArray(h->isNA, rows*cols);
AllocArray(h->rowStarts, rows);
AllocArray(h->rowSizes, rows);
AllocArray(h->colStarts, cols);
AllocArray(h->colSizes, cols);
return h;
}

// should really add a destructor too

void heatmapSetDrawSizes(struct heatmap *h, double rowHeight, double colWidth)
/* Update the expected cell height and width in pixels for the heatmap */
{
h->rowHeight = rowHeight;
h->colWidth = colWidth;
}

int rowColToIndex(struct heatmap *h, int row, int col)
/* Scores and labels are actually stored in 1-D arrays, so we need to convert a set
 * of row/column indices into a 1-D index for those arrays.  The storage format is
 * in row-major order.
 */
{
// NB: column count here is the number of exons; rows is the height (literally a number of
// rows in the browser display).
if (row >= h->rows || col >= h->cols)
    errAbort("Out of range indices row %d, col %d in heatmap (max %d, %d)", row, col, h->rows, h->cols);
return row*h->cols + col;
}

void setCell(struct heatmap *h, int row, int col, double score, boolean isNA)
/* Presently unused, might just get deleted */
{
int index = rowColToIndex(h, row, col);
if (isNA)
    h->isNA[index] = TRUE;
else
    {
    char buffer[256];
    safef(buffer, sizeof(buffer), "%lf", score);
    h->scores[index] = cloneString(buffer);
    h->isNA[index] = FALSE;
    }
}

char* getItemLabel(struct heatmap *h, int row, int col)
/* Returns the mouseover label for a cell */
{
int index = rowColToIndex(h, row, col);
return h->itemLabels[index];
}

char* getScore(struct heatmap *h, int row, int col)
{
int index = rowColToIndex(h, row, col);
return h->scores[index];
}


boolean getNA(struct heatmap *h, int row, int col)
/* Return whether a particular cell is NA */
{
int index = rowColToIndex(h, row, col);
return h->isNA[index];
}


void heatmapAssignRowLabels(struct heatmap *h, char **rowLabels)
/* Planned abstraction for assigning row labels in a heatmap */
{
}

void heatmapAssignColumnLabels(struct heatmap *h, char **rowLabels)
/* Planned abstraction for assigning column labels in a heatmap */
{
}


struct heatmap *heatmapForLF(struct track *tg, struct linkedFeatures *lf)
/* This takes a linkedFeatures structure from a bigBed and builds a heatmap out
 * of it.  In the current setup, the heatmap values and labels are each stored
 * in a 1-D comma-separated matrix that we convert to a 2-D matrix using
 * row-major ordering.
 * The column count is the number of exons in the LF structure; the number of
 * rows is in an extra field.  The full type definition is in hg/lib/heatmap.as.
 */
{
int i;
struct bigBedInterval *bbi = lf->original;
if (bbi == NULL)
    {
    warn("unable to make heatmap from lf - no original bbi");
    return NULL;
    }

if (lf->extra != NULL)
    return (struct heatmap*) lf->extra;

char *bedRow[HEATMAP_FIELD_COUNT];
char startBuf[16], endBuf[16];
bigBedIntervalToRow(bbi, chromName, startBuf, endBuf, bedRow, ArraySize(bedRow));

// Use this to figure out which field to pull.  Should probabably replace some of this in the
// future with a more proper autoSql-generated code block.
// 9: exonCount, 10: sizes, 11: starts, 12: rowcount (first heatmap-specific field), 13: rowlabels,
// 14: scoreThresholds, 15: thresholdColors, 16:scores, 17: itemLabels, 18: legend

struct heatmap *h = NULL;

int rowCount = atoi(bedRow[12]);
int colCount = atoi(bedRow[9]);

h = heatmapNew(rowCount, colCount);

// Get the row labels, which will be drawn off to the side of the heatmap
int labelsFound = chopByCharRespectDoubleQuotesKeepEmpty(cloneString(bedRow[13]), ',', h->rowLabels, h->rows);
if (labelsFound != rowCount)
    {
    errAbort("Field containing heatmap row labels had %d values, but %d were expected", labelsFound, rowCount);
    }

// Read in the score thresholds and colors
// First, need to know how many (how many commas) so we can allocate scoreThresholds and scoreColors.
// Then we need to split the strings (and make sure the counts match), atof the scores, and
// bedColorToRgb(bedParseColor(color string))
h->thresholdCount = chopString(bedRow[14], ",", NULL, 0);
if (h->thresholdCount < 2)
    errAbort("A heatmap needs at least two score thresholds to set up a color spectrum (%s)", bedRow[14]);
AllocArray(h->scoreThresholds, h->thresholdCount);
AllocArray(h->thresholdColors, h->thresholdCount);

char *tmpString, **tmpArray;
    {
    // Parse the threshold scores
    tmpString = cloneString(bedRow[14]);
    AllocArray(tmpArray, h->thresholdCount);
    chopString(tmpString, ",", tmpArray, h->thresholdCount);

    for (i=0; i < h->thresholdCount; i++)
        {
        h->scoreThresholds[i] = atof(tmpArray[i]);
        if (i > 0 && h->scoreThresholds[i] <= h->scoreThresholds[i-1])
            errAbort("Score thresholds for a heatmap file must be sorted in ascending order (%s)", bedRow[14]);
        }
    freez(&tmpString);
    freez(&tmpArray);
    }
    {
    // Parse the colors for those thresholds
    tmpString = cloneString(bedRow[15]);
    AllocArray(tmpArray, h->thresholdCount);
    int colorsFound = chopString(tmpString, ",", tmpArray, h->thresholdCount);
    if (colorsFound != h->thresholdCount)
        errAbort("Inconsistent number of score thresholds and colors in heatmap (%s vs %s)", bedRow[14], bedRow[15]);
    for (i=0; i < h->thresholdCount; i++)
        {
        h->thresholdColors[i] = bedColorToRgb(bedParseColor(tmpArray[i]));
        }
    freez(&tmpString);
    freez(&tmpArray);
    }

// Read in the scores
char *tmpScore[h->rows*h->cols];
int scoresFound = chopCommas(cloneString(bedRow[16]), tmpScore);
if (scoresFound != h->rows*h->cols)
    {
    errAbort("Field containing heatmap scores had %d values, but %d were expected", scoresFound, h->rows*h->cols);
    }

double max=atof(tmpScore[0]), min=atof(tmpScore[0]);
for (i=0; i<scoresFound; i++)
    {
    if (isNotEmpty(tmpScore[i]))
        {
        // Check if the "score" string is actually an HTML color code.  This allows users to override
        // and set specific cell colors that aren't part of the score spectrum.
        if (tmpScore[i][0] == '#')
        {
            if (strlen(tmpScore[i]) >= 7)
            {
                char buffer[8];
                safencpy(buffer, sizeof(buffer), tmpScore[i], 7);
                if (htmlColorForCode(buffer, NULL))
                    {
                    // It's a valid HTML color code - #NNNNNN
                    h->scores[i] = cloneString(buffer);
                    }
                else
                    {
                    warn("Invalid heatmap score: %s in track %s\n", tmpScore[i], tg->track);
                    }
            }
            else
                warn("Invalid heatmap score: %s in track %s\n", tmpScore[i], tg->track);
        }
        else
        {
            // The standard case - this score is assumed to be a floating-point number
            h->scores[i] = cloneString(tmpScore[i]);
            double value = atof(tmpScore[i]);
            h->isNA[i] = FALSE;
            if (value > max)
                max = value;
            if (value < min)
                min = value;
        }
        char *c = NULL;
        // Check for a | followed by a character.  That character will be displayed in the cell.
        // Usually this is to mark some weirdness, like multiple scores for that cell in the
        // data source.
        if ((c = strchr(tmpScore[i], '|')) != NULL)
            {
            c++;
            if (*c != 0 && isascii(*c))
                h->special[i] = *c;
            }
        }
    else
        h->isNA[i] = TRUE;
    }

// These are the mouseover texts for each cell of the heatmap
// Note that we're re-using tmpScore for convenience!
int itemLabelsFound = chopByCharRespectDoubleQuotesKeepEmpty(cloneString(bedRow[17]), ',', tmpScore, h->rows*h->cols);
if (itemLabelsFound != h->rows*h->cols)
    {
    errAbort("Field containing heatmap mouseover labels had %d values, but %d were expected", itemLabelsFound, h->rows*h->cols);
    }

for (i=0; i<itemLabelsFound; i++)
    {
    if (isNotEmpty(tmpScore[i]))
        {
        h->itemLabels[i] = cloneString(tmpScore[i]);
        }
    // else, the itemLabels[i] pointer was already zeroed by AllocArray
    }

h->legend = cloneString(bedRow[18]);

// The label for this heatmap
h->label = cloneString(bedRow[3]);

lf->extra = h;
return h;
}


int heatmapTotalHeight(struct heatmap *h)
/*
 * Need to be able to say how high a heatmap is, including optional column labels
 * I think.  We'll see if and where we want to invoke this.  This is probably
 * dead code and can be removed.
 */
{
// for now, just draw the raw heatmap
// final row starts at int(rows*rowHeight).  each row ends one pixel before the next,
// but we'll need a sanity check for very zoomed out situations (a row might have a
// "height" of less than 1 pixel, and we can't end before we start).
// so max(int( (rows+1)*rowHeight)-1, int(rows*rowHeight))
int lastStart = (int)(h->rows * h->rowHeight);
int lastEnd = (int)( (h->rows+1) * h->rowHeight) - 1;
if (lastEnd > lastStart)
    return lastEnd;
else
    return lastStart;
}

int heatmapItemRowCount(struct track *tg, void *item)
/* This returns the number of rows in a spaceSaver structure that this heatmap will
 * occupy.  This is expected to be the number of rows in the heatmap plus 1.  The
 * extra row is for the item label for the heatmap, since the space to the left is
 * already occupied by the row labels.
 */
{
// The problem here is that I want to access the heatmap structure for an item, but to
// do so either the item has to include a link to the heatmap, be the heatmap, or else
// I have to dynamically generate it just to get a row count.
// We're doing that last right now, but because we're not freeing or storing it for later use,
// it's quite wasteful.  Still seems to be pretty fast though.
struct linkedFeatures *lf = (struct linkedFeatures *) item;
struct heatmap *h = heatmapForLF(tg, lf);
if (h)
    return h->rows+1;  // +1 to allow for a title row.  column labels would be a further complication

// something went wrong.  This should maybe be an errAbort or a warn instead.
return 0;
}

int heatmapTotalWidth(struct heatmap *h)
// Need to be able to say how wide a heatmap is for packing, including optional row labels
// NB: this goes to hell if we do row labels to the left of the track image, so 
// have fun working that out.
//
// This is likely dead code - we just let spaceSaver pack the item using its normal width,
// with the caveat that we extend the left label width for packing if any of the row labels
// are longer than the item label.
{
int lastCol = h->cols-1;
int extent = h->colStarts[lastCol] + h->colSizes[lastCol] - h->colStarts[0];

return extent;

/*
int i, maxLabelWidth = 0;
for (i=0; i<h->rows; i++)
    {
    if (h->rowLabels[i] != NULL)
        {
        // this isn't quite right, but something like this below

        if (!tg->drawLabelInBox && !tg->drawName && withLabels && (!noLabel))
            // add item label
            {
            leftLabelSize = mgFontStringWidth(font, tg->itemName(tg, item)) + extraWidth;
            if (start - leftLabelSize + winOffset < 0)
                leftLabelSize = start + winOffset;
            start -= leftLabelSize;
            }
        }
    }
 */

/*
int lastStart = (int)(h->cols * h->colWidth);
int lastEnd = (int)( (h->cols+1) * h->colWidth) - 1;
if (lastEnd > lastStart)
    return lastEnd;
else
    return lastStart;
*/
}


static Color heatmapScoreColor(struct heatmap *h, double score)
/* Return the spectrum color for a numeric score; requires heatmapMakeSpectrum() first.
 * Scores outside the threshold range saturate at the lowest or highest color.  A NaN score
 * ("nan" in the file) gets the lowest color: no threshold comparison is true for it, so the
 * search below would run past the end of the arrays. */
{
if (isnan(score) || score < h->scoreThresholds[0])
    return h->spectra[0][0];
if (score >= h->scoreThresholds[h->thresholdCount-1])
    return h->spectra[h->thresholdCount-2][HEATMAP_COLOR_STEPS-1];
int i;
for (i=0; i < h->thresholdCount-1; i++)
    {
    if (score < h->scoreThresholds[i+1])
        break;
    }
double fraction = (score - h->scoreThresholds[i])/(h->scoreThresholds[i+1]-h->scoreThresholds[i]);
int index = (int) (HEATMAP_COLOR_STEPS-1)*fraction;
return h->spectra[i][index];
}

static char *heatmapDenseMethod(struct track *tg)
/* Return the dense-mode summary from the cart or the heatmap.dense setting:
 * median, mean, max or off (default: plain bigBed dense drawing). */
{
char *method = cartUsualStringClosestToHome(cart, tg->tdb, FALSE, DENSE_TDB_SETTING,
                    trackDbSettingClosestToHomeOrDefault(tg->tdb, DENSE_TDB_SETTING, "off"));
if (differentWord(method, "median") && differentWord(method, "mean") &&
    differentWord(method, "max") && differentWord(method, "off"))
    {
    // called for every item, so warn once per track
    static struct hash *warned = NULL;
    if (warned == NULL)
        warned = hashNew(4);
    if (!hashLookup(warned, tg->track))
        {
        hashAdd(warned, tg->track, NULL);
        warn("Unknown %s value '%s' in track %s, using off", DENSE_TDB_SETTING, method, tg->track);
        }
    method = "off";
    }
return method;
}

static boolean heatmapColumnSummary(struct heatmap *h, int col, char *method,
                                    double *retVal, int *retN)
/* Summarize the numeric scores of one column over all rows (NA cells and explicit
 * #rrggbb colors are skipped).  Returns FALSE if the column has no numeric score. */
{
double *vals;
AllocArray(vals, h->rows);
int n = 0, row;
for (row = 0; row < h->rows; row++)
    {
    if (getNA(h, row, col))
        continue;
    char *scoreStr = getScore(h, row, col);
    if (scoreStr == NULL || scoreStr[0] == '#')
        continue;
    double score = atof(scoreStr);
    if (isnan(score))   // "nan" in the file: skipped like an NA cell
        continue;
    vals[n++] = score;
    }
if (n > 0)
    {
    double val = vals[0];
    int i;
    if (sameWord(method, "max"))
        for (i = 1; i < n; i++)
            val = max(val, vals[i]);
    else if (sameWord(method, "mean"))
        {
        double sum = 0;
        for (i = 0; i < n; i++)
            sum += vals[i];
        val = sum/n;
        }
    else
        val = doubleMedian(n, vals);
    *retVal = val;
    }
*retN = n;
freeMem(vals);
return n > 0;
}

// heatmap.mouseOver helpers, defined below with the cell mouseover export
static char *heatmapMouseOverConfigString(struct track *tg, char *config, char *key);
static char *heatmapItemField(struct track *tg, struct linkedFeatures *lf, char *field);

static char *heatmapColumnName(struct heatmap *h, int col, struct slName *colNames)
/* Column name for mouseovers: the col'th name of colNames (from the item field that
 * heatmap.mouseOver names in "colNames"), else the part of the first non-empty cell label
 * before "<br>", otherwise "column N".  Returns a newly allocated string. */
{
struct slName *cn = slElementFromIx(colNames, col);
if (cn != NULL && isNotEmpty(cn->name))
    return cloneString(cn->name);
int row;
for (row = 0; row < h->rows; row++)
    {
    char *label = getItemLabel(h, row, col);
    if (isNotEmpty(label))
        {
        char *br = strstr(label, "<br>");
        if (br != NULL && br > label)
            return cloneStringZ(label, br - label);
        break;
        }
    }
char buf[32];
safef(buf, sizeof(buf), "column %d", col+1);
return cloneString(buf);
}

static void heatmapDenseDrawItemAt(struct track *tg, void *item, struct hvGfx *hvg,
                                   int x, int y, double scale, MgFont *font,
                                   Color color, enum trackVisibility vis)
/* Dense mode: draw each heatmap column (e.g. miRNA arm) as one box, colored by the
 * median/mean/max of that column over all rows, with a mouseover giving the value. */
{
struct linkedFeatures *lf = (struct linkedFeatures *) item;
struct heatmap *h = heatmapForLF(tg, lf);
if (h == NULL)
    return;
char *method = heatmapDenseMethod(tg);
heatmapMakeSpectrum(h, hvg);

struct simpleFeature *exon = NULL;
int i = 0;
for (exon = lf->components; exon != NULL && i < h->cols; exon = exon->next)
    {
    int r = (h->cols-1) - i;  // exons are stored in reverse order, as in heatmapDrawItemAt
    h->colStarts[r] = round((double)((int)exon->start - winStart)*scale) + x;
    h->colSizes[r] = round((double)((int)exon->end - exon->start)*scale);
    i++;
    }

// heatmap.mouseOver: column names from the item field it names in "colNames", and with
// "scoreTransform":"log2p1" the value back on the original scale (e.g. RPMM), as the cell
// mouseovers show it
struct slName *colNames = NULL;
char *unit = NULL;
boolean log2p1 = FALSE;
char *mouseOverCfg = trackDbSetting(tg->tdb, MOUSEOVER_TDB_SETTING);
if (isNotEmpty(mouseOverCfg))
    {
    char *colField = heatmapMouseOverConfigString(tg, mouseOverCfg, "colNames");
    char *names = heatmapItemField(tg, lf, colField);
    if (names != NULL)
        colNames = slNameListFromComma(names);
    freeMem(names);
    char *transform = heatmapMouseOverConfigString(tg, mouseOverCfg, "scoreTransform");
    log2p1 = (transform != NULL && sameString(transform, "log2p1"));
    unit = heatmapMouseOverConfigString(tg, mouseOverCfg, "unit");
    }

int col;
for (col = 0; col < h->cols; col++)
    {
    double val = 0;
    int n = 0;
    if (!heatmapColumnSummary(h, col, method, &val, &n))
        continue;
    int xStart = h->colStarts[col];
    int width = max(h->colSizes[col], 1);
    hvGfxBox(hvg, xStart, y, width, tg->heightPer, heatmapScoreColor(h, val));

    // mouseover, clipped to the data area so it doesn't cover the left labels
    if (xStart < insideX)
        {
        width -= (insideX - xStart);
        xStart = insideX;
        }
    if (width > 0)
        {
        char *colName = heatmapColumnName(h, col, colNames);
        char valStr[64];
        if (log2p1)
            {
            // as formatValue() of the JS cell mouseover: 3 significant digits without
            // trailing zeros from 10 on, one decimal below 10
            double v = pow(2.0, val) - 1.0;
            boolean sigDigits = (v >= 10);   // decided before rounding, as in the JS
            if (sigDigits)
                {
                double p = pow(10.0, floor(log10(v)) - 2);
                v = round(v / p) * p;
                }
            else
                v = round(v * 10) / 10;   // halves up, as JS toFixed(1); printf rounds to even
            safef(valStr, sizeof(valStr), sigDigits ? "%.12g%s%s" : "%.1f%s%s",
                  v, unit ? " " : "", unit ? unit : "");
            }
        else
            safef(valStr, sizeof(valStr), "%.2f", val);
        char title[512];
        safef(title, sizeof(title), "%s: %s %s over %d of %d rows",
              colName, method, valStr, n, h->rows);
        mapBoxHgcOrHgGene(hvg, lf->start, lf->end, xStart, y, width, tg->heightPer,
                          tg->track, lf->name, title, NULL, TRUE, NULL);
        freeMem(colName);
        }
    }
slFreeList(&colNames);
}

static char *heatmapMouseOverModuleUrl()
/* Return the URL of hgc.heatmapTable.js with ?v=, as hgc's bigBedClick.c loads it, so a
 * browser does not keep a cached module after a change. webTimeStampedLinkToResource()
 * errAborts on a missing file, so without the installed file fall back to the plain path. */
{
char *modFile = "hgc.heatmapTable.js";
char *docRoot = hDocumentRoot();
if (docRoot != NULL)
    {
    char onDisk[PATH_LEN];
    safef(onDisk, sizeof onDisk, "%s/js/%s", docRoot, modFile);
    if (fileExists(onDisk))
        return webTimeStampedLinkToResource(modFile, FALSE);
    }
char fallBack[PATH_LEN];
safef(fallBack, sizeof fallBack, "../js/%s", modFile);
return cloneString(fallBack);
}

static struct jsonElement *heatmapMouseOverTrackJson(struct track *tg, char *config)
/* Return the object hgTracks.heatmapMouseOver[track] = {config:"...", items:{}} that the
 * page JS (hgc.heatmapTable.js) draws the cell mouseovers from, creating it on first use.
 * It is part of the hgTracks JSON, so an ajax redraw of the track brings its own copy. */
{
struct jsonElement *all = hashFindVal(jsonForClient->val.jeHash, "heatmapMouseOver");
if (all == NULL)
    {
    all = newJsonObject(newHash(4));
    jsonObjectAdd(jsonForClient, "heatmapMouseOver", all);
    char *moduleUrl = heatmapMouseOverModuleUrl();
    jsonObjectAdd(jsonForClient, "heatmapMouseOverModule", newJsonString(moduleUrl));
    freeMem(moduleUrl);
    }
struct jsonElement *trackObj = hashFindVal(all->val.jeHash, tg->track);
if (trackObj == NULL)
    {
    trackObj = newJsonObject(newHash(4));
    jsonObjectAdd(trackObj, "config", newJsonString(config));
    jsonObjectAdd(trackObj, "items", newJsonObject(newHash(8)));
    jsonObjectAdd(all, tg->track, trackObj);
    }
return trackObj;
}

static struct jsonElement *heatmapMouseOverConfig(struct track *tg, char *config)
/* The heatmap.mouseOver JSON object, parsed once per track.  The setting may come from a
 * hub, so a malformed one gives NULL and one warning instead of aborting the page. */
{
static struct hash *cfgHash = NULL;   // track -> parsed object, NULL value: not usable
if (cfgHash == NULL)
    cfgHash = hashNew(4);
struct hashEl *hel = hashLookup(cfgHash, tg->track);
if (hel != NULL)
    return hel->val;
struct jsonElement *cfg = NULL;
struct errCatch *errCatch = errCatchNew();
if (errCatchStart(errCatch))
    cfg = jsonParse(config);
errCatchEnd(errCatch);
if (errCatch->gotError || cfg == NULL || cfg->type != jsonObject)
    {
    warn("Track %s: setting %s is not a JSON object, cell mouseovers are plain",
         tg->track, MOUSEOVER_TDB_SETTING);
    cfg = NULL;
    }
errCatchFree(&errCatch);
hashAdd(cfgHash, tg->track, cfg);
return cfg;
}

static char *heatmapMouseOverConfigString(struct track *tg, char *config, char *key)
/* A string value of the heatmap.mouseOver JSON, or NULL.  Do not free. */
{
struct jsonElement *cfg = heatmapMouseOverConfig(tg, config);
if (cfg == NULL)
    return NULL;
struct jsonElement *el = hashFindVal(cfg->val.jeHash, key);
return (el != NULL && el->type == jsonString && isNotEmpty(el->val.jeString)) ?
        el->val.jeString : NULL;
}

static struct slName *heatmapMouseOverExportFields(struct track *tg, char *config)
/* The field names listed in "exportFields" of the heatmap.mouseOver JSON, at most
 * MOUSEOVER_MAX_EXPORT, parsed once per track. */
{
static struct hash *fieldsHash = NULL;   // track -> list, NULL value: no usable fields
if (fieldsHash == NULL)
    fieldsHash = hashNew(4);
struct hashEl *hel = hashLookup(fieldsHash, tg->track);
if (hel != NULL)
    return hel->val;
struct slName *list = NULL;
struct jsonElement *cfg = heatmapMouseOverConfig(tg, config);
hashAdd(fieldsHash, tg->track, NULL);
if (cfg == NULL)
    return NULL;
struct jsonElement *ef = hashFindVal(cfg->val.jeHash, "exportFields");
if (ef == NULL || ef->type != jsonList)
    return NULL;
struct slRef *ref;
int count = 0;
for (ref = ef->val.jeList; ref != NULL && count < MOUSEOVER_MAX_EXPORT; ref = ref->next)
    {
    struct jsonElement *el = ref->val;
    if (el != NULL && el->type == jsonString && isNotEmpty(el->val.jeString))
        {
        slNameAddHead(&list, el->val.jeString);
        count++;
        }
    }
slReverse(&list);
hashReplace(fieldsHash, tg->track, list);
return list;
}

static struct asObject *heatmapTrackAs(struct track *tg)
/* The autoSql of the track, read once per track (opening the bigBed again if it was closed
 * after loading) and kept for its other items.  Do not free. */
{
static struct hash *asHash = NULL;
if (asHash == NULL)
    asHash = hashNew(4);
struct asObject *as = hashFindVal(asHash, tg->track);
if (as == NULL)
    {
    as = bigBedAsOrDefault(fetchBbiForTrack(tg));
    hashAdd(asHash, tg->track, as);
    }
return as;
}

static char *heatmapItemField(struct track *tg, struct linkedFeatures *lf, char *field)
/* The value of the item's bigBed field of this name, or NULL.  Free with freeMem. */
{
if (lf->original == NULL || isEmpty(field))
    return NULL;
struct asObject *as = heatmapTrackAs(tg);
int ix = asColumnFindIx(as->columnList, field);
if (ix < 0)
    return NULL;
int colCount = slCount(as->columnList);
char **row;
AllocArray(row, colCount);
char startBuf[16], endBuf[16];
int got = bigBedIntervalToRow(lf->original, chromName, startBuf, endBuf, row, colCount);
char *val = (ix < got && row[ix] != NULL) ? cloneString(row[ix]) : NULL;
freeMem(row);
return val;
}

static void heatmapMouseOverExportItem(struct track *tg, struct linkedFeatures *lf, char *config)
/* Put the item's exportFields values into hgTracks.heatmapMouseOver[track].items, keyed by
 * "name:start" as in the hgc link of its cells.  Only fields of the bigBed's autoSql can be
 * named, so the setting cannot reach anything else. */
{
if (jsonForClient == NULL || lf->original == NULL)  // e.g. PDF output, or not from a bigBed
    return;
struct jsonElement *trackObj = heatmapMouseOverTrackJson(tg, config);
struct jsonElement *items = hashFindVal(trackObj->val.jeHash, "items");
char key[1024];
safef(key, sizeof(key), "%s:%d", lf->name, lf->start);
if (hashLookup(items->val.jeHash, key))
    return;  // already exported, e.g. drawn in more than one window
struct slName *fields = heatmapMouseOverExportFields(tg, config);  // cached, do not free
if (fields == NULL)
    return;
struct asObject *as = heatmapTrackAs(tg);
int colCount = slCount(as->columnList);
char **row;
AllocArray(row, colCount);
char startBuf[16], endBuf[16];
int got = bigBedIntervalToRow(lf->original, chromName, startBuf, endBuf, row, colCount);
struct jsonElement *itemObj = newJsonObject(newHash(4));
struct slName *field;
for (field = fields; field != NULL; field = field->next)
    {
    int ix = asColumnFindIx(as->columnList, field->name);
    if (ix >= 0 && ix < got && row[ix] != NULL)
        jsonObjectAdd(itemObj, field->name, newJsonString(row[ix]));
    }
jsonObjectAdd(items, key, itemObj);
freeMem(row);
}

void heatmapDrawItemAt(struct track *tg, void *item, struct hvGfx *hvg,
                         int x, int y, double scale, MgFont *font,
                         Color color, enum trackVisibility vis)
/* Draw the cells for a single heatmap; this is intended to be a drop-in replacement
 * for linkedFeaturesDrawAt.  This doesn't pay attention to visibility because it is
 * only used as a replacement for linkedFeaturesDrawAt if we're in squish/pack/full.
 */
{
struct linkedFeatures *lf = (struct linkedFeatures *) item;

struct heatmap *h = heatmapForLF(tg, lf);

/* Set the height and width of heatmap cells in pixels */
heatmapSetDrawSizes(h, tg->heightPer, (lf->end - lf->start)*scale/2.0); // 2.0 for now b/c hard-coded 2 columns

heatmapMakeSpectrum(h, hvg);

struct simpleFeature *exon = NULL;
int i = 0;

// Loop over the heatmap columns and set up the coordinates that each cell starts at
for (exon = lf->components; exon != NULL; exon = exon->next)
    {
    int r = (h->cols-1) - i;  // quick hack - exons are stored in reverse order!
    h->colStarts[r] = round((double)((int)exon->start - winStart)*scale) + x;
    h->colSizes[r] = round((double)((int)exon->end - exon->start)*scale);
    i++;
    }

// If a background color is specified for the heatmap, lay that down first.  Otherwise cells
// will be on a transparent background (with the thin vertical blue lines, etc.).
char *bgColorString = trackDbSettingClosestToHomeOrDefault(tg->tdb, BG_COLOR_TDB_SETTING, "");
if (isNotEmpty(bgColorString))
    {
    Color bgColor = bedColorToGfxColor(bedParseColor(bgColorString));

    int bigBoxxOffset = (int)(h->colStarts[h->cols-1]);
    if (h->colSizes[h->cols-1] > 1)
        bigBoxxOffset += h->colSizes[h->cols-1];
    else
        bigBoxxOffset += 1;
    int bigBoxyOffset = y + (int)(h->rowHeight * (h->rows + 1));
    hvGfxBox(hvg, h->colStarts[0], y + h->rowHeight,  // + rowHeight so the enclosing box doesn't include the track label
        bigBoxxOffset- h->colStarts[0], bigBoxyOffset - (y + h->rowHeight), bgColor);
    }

// Now loop over the cells and draw them
int row_i, column_j;
for (row_i = 0; row_i < h->rows; row_i++)
    {
    for (column_j = 0; column_j < h->cols; column_j++)
        {
        if (getNA(h, row_i, column_j))
            continue; // We draw nothing if there's no value here

        // At this point, we know it's not NA, so there must be something to display
        Color color = MG_BLACK;
        char *scoreStr = getScore(h, row_i, column_j);
        if (scoreStr[0] == '#')
            {
            htmlColorForCode(scoreStr, &color);
            color = bedColorToGfxColor(color);
            }
        else
            color = heatmapScoreColor(h, atof(scoreStr));

        // Now we have the color for the cell.  Time to set up the coordinates to draw it at.

        int yOffset = (int)((row_i+1) * h->rowHeight);  // +1 to allow for the heatmap label
        int yEnd = (int)((row_i+1+1)*h->rowHeight)-1;   // +1 to allow for the heatmap label
        if (yEnd < yOffset)
            yEnd = yOffset;
        int height = yEnd - yOffset;
        int xOffset = (int)(h->colStarts[column_j]);

        int width = h->colSizes[column_j];

        // We set width to 1 if it's less than 1.  Maybe a bad idea, but it will ensure SOMETHING
        // is visible when you're zoomed out.
        if (width < 1)
            width = 1;
        hvGfxBox(hvg, xOffset, y + yOffset, width, height, color);

        // Now draw the special character on top if there's space for it
        int specialIx = rowColToIndex(h, row_i, column_j);
        if (h->special[specialIx] != 0)
            {
                char text[2];
                safef(text, sizeof(text), "%c", h->special[specialIx]);
 
                if (width >= vgGetFontStringWidth(hvg->vg, font, text) ) // &&
                    //height >= vgGetFontPixelHeight(hvg->vg, font))
                    // commented out because row height is always fontheight?  Unless it's not?
                    // Squish mode ... Ideally we'd resize the font for that; we'll see.
                    hvGfxTextCentered(hvg, xOffset, y + yOffset, width, height,
                                    MG_WHITE, font, text);
                // TODO - replace MG_WHITE with that function that generates a contrasting
                // text color based on the background at that position
            }
        }
    }

    // Put a black outline around the periphery of the heatmap for clarity
    int xOffset = (int)(h->colStarts[h->cols-1]);
    if (h->colSizes[h->cols-1] > 1)
        xOffset += h->colSizes[h->cols-1];
    else
        xOffset += 1;
    int yOffset = y + (int)(h->rowHeight * (h->rows + 1));
    hvGfxOutlinedBox(hvg, h->colStarts[0], y + h->rowHeight,  // + rowHeight to avoid enclosing the track label
        xOffset- h->colStarts[0], yOffset - (y + h->rowHeight), hvGfxFindAlphaColorIx(hvg, 0,0,0,0), MG_BLACK);
}


void heatmapSetBounds(struct heatmap *h, double lowScore, struct rgbColor *lowColor,
        double midScore, struct rgbColor *midColor, double highScore, struct rgbColor *highColor)
/* Also dead code, and may well be removed soon */
{
if (lowScore > midScore || midScore > highScore)
    errAbort("attempting to make heatmap spectrum with invalid scores (low %lf, mid %lf, high %lf)",
            lowScore, midScore, highScore);

}

void heatmapMakeSpectrum(struct heatmap *h, struct hvGfx *hvg)
/* Take high, low, and midpoints and associated colors, and create two spectrums (one for low scores, one for high)
 * that can be used to shade cells in the heatmap.
 */
{
int i;
AllocArray(h->spectra, h->thresholdCount-1);
for (i=0; i < h->thresholdCount - 1; i++)
    {
    AllocArray(h->spectra[i], HEATMAP_COLOR_STEPS);
    struct rgbColor low = h->thresholdColors[i];
    struct rgbColor high = h->thresholdColors[i+1];
    hvGfxMakeColorGradient(hvg, &low, &high,
            HEATMAP_COLOR_STEPS, h->spectra[i]);
    }
}


static boolean isTooLightForTextOnWhite(struct hvGfx *hvg, Color color)
/* Return TRUE if text in this color would probably be invisible on a white background. */
/* Speculatively included as part of thoughts on adapting in-cell labels to be visible,
 * but this probably isn't the function we'll use */
{
struct rgbColor rgbColor =  hvGfxColorIxToRgb(hvg, color);
int colorTotal = rgbColor.r + 2*rgbColor.g + rgbColor.b;
return colorTotal >= 512;
}

void heatmapDrawItemLabel(struct track *tg, struct spaceNode *sn,
                          struct hvGfx *hvg, int xOff, int y, int width,
                          MgFont *font, Color color, Color labelColor, enum trackVisibility vis,
                          double scale, boolean withLeftLabels)
/* Draw the labels for a heatmap.  This includes the full heatmap label as well as the labels
 * for each row (and potentially column, though we're not doing column labels right now)
 * This is cribbed and adapted from the more generic DrawItemLabel function, and could stand to
 * be cleaned up.
 */
{
struct slList *item = sn->val;
int s = tg->itemStart(tg, item);
int sClp = (s < winStart) ? winStart : s;
int x1 = round((sClp - winStart)*scale) + xOff;
int textX = x1;

// can't draw item labels inside of a heatmap; withLeftLabels is always true
withLeftLabels = TRUE;

if (tg->itemNameColor != NULL)
    {
    color = tg->itemNameColor(tg, item, hvg);
    labelColor = color;
    if (withLeftLabels && isTooLightForTextOnWhite(hvg, color))
	labelColor = somewhatDarkerColor(hvg, color);
    }

/* pgSnpDrawAt may change withIndividualLabels between items */
boolean withLabels = (withLeftLabels && ((vis == tvPack) || (vis == tvFull && isTypeBedLike(tg))) && (!sn->noLabel) && !tg->drawName);
if (withLabels)
    {
    struct linkedFeatures *lf = (struct linkedFeatures *) item;
    struct heatmap *h = heatmapForLF(tg, lf);
    heatmapSetDrawSizes(h, tg->heightPer, (lf->end - lf->start)*scale/2.0); // 2.0 for now b/c hard-coded 2 columns

    // heatmap title
    if (isNotEmpty(h->label))
        {
        char *name = h->label;
        textX = x1;
        int nameWidth = mgFontStringWidth(font, name);
        int dotWidth = tl.nWidth/2;
        boolean snapLeft = FALSE;
        boolean drawNameInverted = highlightItem(tg, item);
        textX -= nameWidth + dotWidth;
        snapLeft = (textX < fullInsideX);
        snapLeft |= (vis == tvFull && isTypeBedLike(tg));

        #ifdef IMAGEv2_NO_LEFTLABEL_ON_FULL
            if (theImgBox == NULL && snapLeft)
        #else///ifndef IMAGEv2_NO_LEFTLABEL_ON_FULL
            if (snapLeft)        /* Snap label to the left. */
        #endif ///ndef IMAGEv2_NO_LEFTLABEL_ON_FULL
                {
                textX = fullInsideX - nameWidth - dotWidth;
                assert(hvgSide != NULL);
                int prevX, prevY, prevWidth, prevHeight;
                hvGfxGetClip(hvgSide, &prevX, &prevY, &prevWidth, &prevHeight);
                hvGfxUnclip(hvgSide);
                hvGfxSetClip(hvgSide, leftLabelX, y, fullInsideX - leftLabelX, tg->height);
                if(drawNameInverted)
                    {
                    int boxStart = leftLabelX + leftLabelWidth - 2 - nameWidth;
                    hvGfxBox(hvgSide, boxStart, y, nameWidth+1, tg->heightPer - 1, color);
                    hvGfxTextRight(hvgSide, leftLabelX, y, leftLabelWidth-1, tg->heightPer,
                                MG_WHITE, font, name);
                    }
                else
                    hvGfxTextRight(hvgSide, leftLabelX, y, leftLabelWidth-1, tg->heightPer,
                                labelColor, font, name);
                hvGfxUnclip(hvgSide);
                hvGfxSetClip(hvgSide, prevX, prevY, prevWidth, prevHeight);
                }
            else
                {
                // shift clipping to allow drawing label to left of currentWindow
                int pdfSlop=nameWidth/5;
                int prevX, prevY, prevWidth, prevHeight;
                hvGfxGetClip(hvgSide, &prevX, &prevY, &prevWidth, &prevHeight);
                hvGfxUnclip(hvg);
                hvGfxSetClip(hvg, textX-1-pdfSlop, y, nameWidth+1+pdfSlop, tg->heightPer);
                if(drawNameInverted)
                    {
                    hvGfxBox(hvg, textX - 1, y, nameWidth+1, tg->heightPer-1, color);
                    hvGfxTextRight(hvg, textX, y, nameWidth, tg->heightPer, MG_WHITE, font, name);
                    }
                else
                    // usual labeling
                    hvGfxTextRight(hvg, textX, y, nameWidth, tg->heightPer, labelColor, font, name);
                hvGfxUnclip(hvg);
                hvGfxSetClip(hvgSide, prevX, prevY, prevWidth, prevHeight);
                }

                mapBoxHgcOrHgGene(hvg, lf->start, lf->end, textX, y, nameWidth, tg->heightPer,
                       tg->track, lf->name, isNotEmpty(h->legend)?h->legend:lf->name, NULL, TRUE,
                       NULL);
        }

    if (isNotEmpty(h->legend))
        {
        int e = tg->itemEnd(tg, item);
        int eClp = (e > winEnd) ? winEnd : e;
        int x2 = round((eClp - winStart)*scale) + xOff; // rightmost edge of text box for legend
        int legendWidth = mgFontStringWidth(font, h->legend);
        if (legendWidth > x2 - x1)
            {
            // The full legend won't fit - we have to try cropping it
            char cropLegend[strlen(h->legend)+4];
            safef(cropLegend, sizeof(cropLegend), "%c...", h->legend[0]);
            if ((legendWidth = mgFontStringWidth(font, cropLegend)) <= x2-x1)
                {
                // We can at least display _something_.  Binary search to work out how much.
                int min = 1, max=strlen(h->legend);
                while (min < max-1)
                    {
                    int midpoint = (min + max)/2;
                    safef(cropLegend, sizeof(cropLegend), "%.*s...", midpoint, h->legend);
                    if (mgFontStringWidth(font, cropLegend) > x2 - x1)
                        max = midpoint;
                    else
                        min = midpoint;
                    }
                safef(cropLegend, sizeof(cropLegend), "%.*s...", min, h->legend);
                legendWidth = mgFontStringWidth(font, cropLegend);
                hvGfxText(hvg, x1, y, labelColor, font, cropLegend);
                mapBoxHgcOrHgGene(hvg, lf->start, lf->end, x1, y, legendWidth, tg->heightPer,
                       tg->track, lf->name, h->legend, NULL, TRUE,
                       NULL);
                }
            }
        else
            {
            hvGfxText(hvg, x1, y, labelColor, font, h->legend);
            mapBoxHgcOrHgGene(hvg, lf->start, lf->end, x1, y, legendWidth, tg->heightPer,
                   tg->track, lf->name, h->legend, NULL, TRUE,
                   NULL);
            }
        }
    y += h->rowHeight;

    int i = 0;
    for (i=0; i < h->rows; i++)
        {
        char *name = h->rowLabels[i];
        textX = x1;
        int nameWidth = mgFontStringWidth(font, name);
        int dotWidth = tl.nWidth/2;
        boolean snapLeft = FALSE;
        boolean drawNameInverted = highlightItem(tg, item);
        textX -= nameWidth + dotWidth;
        snapLeft = (textX < fullInsideX);
        snapLeft |= (vis == tvFull && isTypeBedLike(tg));

        /* Special tweak for expRatio in pack mode: force all labels
         * left to prevent only a subset from being placed right: */
        snapLeft |= (startsWith("expRatio", tg->tdb->type));

    #ifdef IMAGEv2_NO_LEFTLABEL_ON_FULL
        if (theImgBox == NULL && snapLeft)
    #else///ifndef IMAGEv2_NO_LEFTLABEL_ON_FULL
        if (snapLeft)        /* Snap label to the left. */
    #endif ///ndef IMAGEv2_NO_LEFTLABEL_ON_FULL
            {
            textX = leftLabelX;
            assert(hvgSide != NULL);
            int prevX, prevY, prevWidth, prevHeight;
            hvGfxGetClip(hvgSide, &prevX, &prevY, &prevWidth, &prevHeight);
            hvGfxUnclip(hvgSide);
            hvGfxSetClip(hvgSide, leftLabelX, y, fullInsideX - leftLabelX, tg->height);
            if(drawNameInverted)
                {
                int boxStart = leftLabelX + leftLabelWidth - 2 - nameWidth;
                hvGfxBox(hvgSide, boxStart, y, nameWidth+1, tg->heightPer - 1, color);
                hvGfxTextRight(hvgSide, leftLabelX, y, leftLabelWidth-1, tg->heightPer,
                            MG_WHITE, font, name);
                }
            else
                hvGfxTextRight(hvgSide, leftLabelX, y, leftLabelWidth-1, tg->heightPer,
                            labelColor, font, name);
            hvGfxUnclip(hvgSide);
            hvGfxSetClip(hvgSide, prevX, prevY, prevWidth, prevHeight);
            }
        else
            {
            // shift clipping to allow drawing label to left of currentWindow
            int pdfSlop=nameWidth/5;
            int prevX, prevY, prevWidth, prevHeight;
            hvGfxGetClip(hvgSide, &prevX, &prevY, &prevWidth, &prevHeight);
            hvGfxUnclip(hvg);
            hvGfxSetClip(hvg, textX-1-pdfSlop, y, nameWidth+1+pdfSlop, tg->heightPer);
            if(drawNameInverted)
                {
                hvGfxBox(hvg, textX - 1, y, nameWidth+1, tg->heightPer-1, color);
                hvGfxTextRight(hvg, textX, y, nameWidth, tg->heightPer, MG_WHITE, font, name);
                }
            else
                // usual labeling
                hvGfxTextRight(hvg, textX, y, nameWidth, tg->heightPer, labelColor, font, name);
            hvGfxUnclip(hvg);
            hvGfxSetClip(hvgSide, prevX, prevY, prevWidth, prevHeight);
            }
        y += h->rowHeight;
        }
    }
}


void heatmapMapItem(struct track *tg, struct hvGfx *hvg, void *item,
                    char *itemName, char *mapItemName, int start, int end,
                    int x, int y, int width, int height)
/* Draw all the heatmap boxes for a single heatmap, one per occupied cell (i.e. where
 * isNA = FALSE).  Mouseover text is draw from the itemLabels field if populated, otherwise
 * it's just the score value.
 * Duplicates some code from other places about coordinate calculations, but for the moment this
 * is sufficient to get the job done.
 */
{
double scale = (double)currentWindow->insideWidth/(currentWindow->winEnd - currentWindow->winStart);
struct linkedFeatures *lf = (struct linkedFeatures *) item;

struct heatmap *h = heatmapForLF(tg, lf);

heatmapSetDrawSizes(h, tg->heightPer, (lf->end - lf->start)*scale/2.0); // 2.0 for now b/c hard-coded 2 columns

struct simpleFeature *exon = NULL;
int i = 0;
int sClp = (lf->start < winStart) ? winStart : lf->start;
for (exon = lf->components; exon != NULL; exon = exon->next)
    {
    int r = (h->cols-1) - i;  // quick hack - exons are stored in reverse order!
    h->colStarts[r] = round((double)((int)exon->start - sClp)*scale) + x;
    h->colSizes[r] = round((double)((int)exon->end - exon->start)*scale);
    i++;
    }

// Filter out columns outside the draw window and truncate the first and last
// if they're partially outside the window.
int startCol = 0, endCol = h->cols-1;
while (startCol < h->cols && (h->colStarts[startCol] + h->colSizes[startCol] < insideX))
    startCol++;
while (endCol > 0 && (h->colStarts[endCol] > insideX + insideWidth))
    endCol--;

// heatmap.mouseOver: the page JS draws the cell mouseovers from the item's fields, so the
// cells get a map box even when their label is empty, and the hgc link says which cell it is.
// Without the setting, nothing changes.
char *mouseOverCfg = trackDbSetting(tg->tdb, MOUSEOVER_TDB_SETTING);
if (isNotEmpty(mouseOverCfg))
    heatmapMouseOverExportItem(tg, lf, mouseOverCfg);

int row_i, column_j;
for (row_i = 0; row_i < h->rows; row_i++)
    {
    for (column_j = startCol; column_j <= endCol; column_j++)
        {
        char *label = getItemLabel(h, row_i, column_j);
        char cellExtra[64];
        char *extra = NULL;
        if (isNotEmpty(mouseOverCfg))
            {
            safef(cellExtra, sizeof(cellExtra), "hmRow=%d&hmCol=%d", row_i, column_j);
            extra = cellExtra;
            if (isEmpty(label))  // plain-text fallback, replaced by the JS mouseover
                label = isNotEmpty(h->rowLabels[row_i]) ? h->rowLabels[row_i] : lf->name;
            }
        if (isNotEmpty(label))
            {
            int yOffset = (int)((row_i+1) * h->rowHeight);  // +1 to allow for the heatmap label
            int yEnd = (int)((row_i+1+1)*h->rowHeight)-1;   // +1 to allow for the heatmap label
            if (yEnd < yOffset)
                yEnd = yOffset;
            int height = yEnd - yOffset;
            int xOffset = (int)(h->colStarts[column_j]);
            int width = h->colSizes[column_j];
            if (xOffset < insideX)
                {
                // Truncate the first mapbox drawn to the image so it doesn't overlap with the label space
                // The last is automatically truncated by the edge of the image.
                width -= (insideX-xOffset);
                xOffset = insideX;
                }

            mapBoxHgcOrHgGene(hvg, lf->start, lf->end, xOffset, y+yOffset, width, height,
                       tg->track, lf->name, label, NULL, TRUE,
                       extra);
            }
        }
    }
}



void heatmapItemMapAndArrows(struct track *tg, struct spaceNode *sn,
                                    struct hvGfx *hvg, int xOff, int y, int width,
                                    MgFont *font, Color color, Color labelColor, enum trackVisibility vis,
                                    double scale, boolean withLeftLabels)
/* Heatmap-specific function for putting down a mapbox with a label */
{
struct slList *item = sn->val;
int s = tg->itemStart(tg, item);
int e = tg->itemEnd(tg, item);
int sClp = (s < winStart) ? winStart : s;
int eClp = (e > winEnd)   ? winEnd   : e;
int x1 = round((sClp - winStart)*scale) + xOff;
int x2 = round((eClp - winStart)*scale) + xOff;

int w = x2-x1;
tg->mapItem(tg, hvg, item, tg->itemName(tg, item),
            tg->mapItemName(tg, item), s, e, x1, y, w, tg->heightPer);
}


int heatmapLeftPixels(struct track *tg, void *item)
/* Return how many pixels left of the heatmap the row labels extend.  For packing. */
{
struct linkedFeatures *lf = (struct linkedFeatures *) item;
struct heatmap *h = heatmapForLF(tg, lf);

int i, maxWidth = 0;
int extraWidth = tl.nWidth/2;
MgFont *font = tl.font;
for (i=0; i<h->rows; i++)
    {
    int labelWidth = mgFontStringWidth(font, h->rowLabels[i]) + extraWidth;
    if (labelWidth > maxWidth)
        maxWidth = labelWidth;
    }
return maxWidth;
}


/* heatmap.cropLabels <minPixels> (opt-in; #38951):  labels are never cut at their start.  In
 * pack mode, a heatmap only reserves minPixels for its row labels when packing, so close
 * neighbors share a row, and the labels are cut to the space left of the heatmap.  In full mode,
 * and at the image edge, all labels of a heatmap go into the left label area, cut to its width.
 * Cut labels end in ".." and show the full label on mouseover.  Without the setting nothing
 * changes (MaveDB and other heatmap tracks draw as before). */

static int heatmapCropLabelsMinWidth(struct track *tg)
/* Return the minimum label width from heatmap.cropLabels, or 0 if the setting is absent,
 * "off" or not a positive number (heatmapMethods warns about the last case). */
{
char *setting = trackDbSetting(tg->tdb, CROP_LABELS_TDB_SETTING);
if (isEmpty(setting) || !isAllDigits(setting))
    return 0;
return atoi(setting);
}

static int heatmapMaxLabelWidth(struct heatmap *h, MgFont *font)
/* Return the width of the widest of the title and the row labels. */
{
int maxWidth = isNotEmpty(h->label) ? mgFontStringWidth(font, h->label) : 0;
int i;
for (i=0; i < h->rows; i++)
    {
    int labelWidth = mgFontStringWidth(font, h->rowLabels[i]);
    if (labelWidth > maxWidth)
        maxWidth = labelWidth;
    }
return maxWidth;
}

static int heatmapLeftPixelsCropped(struct track *tg, void *item)
/* Like heatmapLeftPixels, but reserve at most the heatmap.cropLabels width for the labels. */
{
int leftPixels = heatmapLeftPixels(tg, item);
int minWidth = heatmapCropLabelsMinWidth(tg) + tl.nWidth/2;
return (leftPixels < minWidth) ? leftPixels : minWidth;
}

static int heatmapLeftNeighborEnd(struct track *tg, struct spaceNode *sn, double scale, int xOff,
                                  int x1)
/* Return the x of the right end of the closest item that shares a row with sn and ends left
 * of x1, or -1 if there is none. */
{
int bestEnd = -1;
int snRows = heatmapItemRowCount(tg, sn->val);
struct spaceNode *other;
for (other = tg->ss->nodeList; other != NULL; other = other->next)
    {
    if (other == sn)
        continue;
    // a heatmap occupies the rows row .. row+n-1 (spaceNode.height is not filled in)
    if (other->row >= sn->row + snRows
        || sn->row >= other->row + heatmapItemRowCount(tg, other->val))
        continue;
    int s = tg->itemStart(tg, other->val);
    int e = tg->itemEnd(tg, other->val);
    if (e <= winStart || s >= winEnd)
        continue;  // another window in multi-region mode
    int eClp = (e > winEnd) ? winEnd : e;
    int x2 = round((eClp - winStart)*scale) + xOff;
    if (x2 <= x1 && x2 > bestEnd)
        bestEnd = x2;
    }
return bestEnd;
}

static void heatmapDrawCroppedLabel(struct track *tg, struct hvGfx *hvg, struct linkedFeatures *lf,
                                    MgFont *font, char *label, char *mouseOver, int rightX,
                                    int maxWidth, int y, Color color, Color labelColor,
                                    boolean inverted)
/* Draw label right-aligned so that it ends at rightX, cut to maxWidth with "..".  Add a map box
 * with mouseOver, or with the full label if the label was cut.  A label that is cut to less
 * than ".." is not drawn. */
{
char croppedLabel[CROPPED_LABEL_SIZE];
char *name = label;
int nameWidth = mgFontStringWidth(font, name);
boolean cropped = FALSE;
if (nameWidth > maxWidth)
    {
    if (!cropTextToWidth(font, label, maxWidth, croppedLabel, sizeof(croppedLabel)))
        return;
    name = croppedLabel;
    nameWidth = mgFontStringWidth(font, name);
    cropped = TRUE;
    }
int textX = rightX - nameWidth;
int prevX, prevY, prevWidth, prevHeight;
hvGfxGetClip(hvg, &prevX, &prevY, &prevWidth, &prevHeight);
hvGfxUnclip(hvg);
hvGfxSetClip(hvg, textX-1, y, nameWidth+1, tg->heightPer);
if (inverted)
    {
    hvGfxBox(hvg, textX - 1, y, nameWidth+1, tg->heightPer-1, color);
    hvGfxTextRight(hvg, textX, y, nameWidth, tg->heightPer, MG_WHITE, font, name);
    }
else
    hvGfxTextRight(hvg, textX, y, nameWidth, tg->heightPer, labelColor, font, name);
hvGfxUnclip(hvg);
hvGfxSetClip(hvg, prevX, prevY, prevWidth, prevHeight);
if (cropped)
    mouseOver = label;
if (mouseOver != NULL)
    mapBoxHgcOrHgGene(hvg, lf->start, lf->end, textX, y, nameWidth, tg->heightPer,
                      tg->track, lf->name, mouseOver, NULL, TRUE, NULL);
}

static void heatmapDrawLeftAreaLabel(struct track *tg, struct hvGfx *hvg, struct linkedFeatures *lf,
                                     MgFont *font, char *label, char *mouseOver, int y,
                                     Color color, Color labelColor, boolean inverted)
/* Draw label right-aligned in the left label area.  A label wider than that area is cut off and
 * ends in "..", instead of losing its start to the clipping (#38951); the map box then shows the
 * full label.  A label cut to less than ".." is not drawn. */
{
char croppedLabel[CROPPED_LABEL_SIZE];
char *name = label;
int nameWidth = mgFontStringWidth(font, name);
boolean cropped = FALSE;
int maxWidth = leftLabelWidth - 1;
if (nameWidth > maxWidth)
    {
    if (!cropTextToWidth(font, label, maxWidth, croppedLabel, sizeof(croppedLabel)))
        return;
    name = croppedLabel;
    nameWidth = mgFontStringWidth(font, name);
    cropped = TRUE;
    }
assert(hvgSide != NULL);
int prevX, prevY, prevWidth, prevHeight;
hvGfxGetClip(hvgSide, &prevX, &prevY, &prevWidth, &prevHeight);
hvGfxUnclip(hvgSide);
hvGfxSetClip(hvgSide, leftLabelX, y, fullInsideX - leftLabelX, tg->height);
if (inverted)
    {
    int boxStart = leftLabelX + leftLabelWidth - 2 - nameWidth;
    hvGfxBox(hvgSide, boxStart, y, nameWidth+1, tg->heightPer - 1, color);
    hvGfxTextRight(hvgSide, leftLabelX, y, leftLabelWidth-1, tg->heightPer, MG_WHITE, font, name);
    }
else
    hvGfxTextRight(hvgSide, leftLabelX, y, leftLabelWidth-1, tg->heightPer, labelColor, font, name);
hvGfxUnclip(hvgSide);
hvGfxSetClip(hvgSide, prevX, prevY, prevWidth, prevHeight);
if (cropped)
    mouseOver = label;
if (mouseOver != NULL)
    {
    int textX = leftLabelX + leftLabelWidth - 1 - nameWidth;
    mapBoxHgcOrHgGene(hvg, lf->start, lf->end, textX, y, nameWidth, tg->heightPer,
                      tg->track, lf->name, mouseOver, NULL, TRUE, NULL);
    }
}

static void heatmapDrawItemLabelCropped(struct track *tg, struct spaceNode *sn,
                          struct hvGfx *hvg, int xOff, int y, int width,
                          MgFont *font, Color color, Color labelColor, enum trackVisibility vis,
                          double scale, boolean withLeftLabels)
/* heatmap.cropLabels version of heatmapDrawItemLabel.  Pack mode: the title and row labels go
 * next to the heatmap, cut to the space up to the previous item on the same rows or the image
 * edge.  Full mode, and a heatmap at the image edge with less than the heatmap.cropLabels width
 * of room (no neighbor): all labels go into the left label area, together, cut to its width
 * (#38951).  Cut labels end in ".." and show the full label on mouseover.  expRatio is left to
 * heatmapDrawItemLabel. */
{
struct slList *item = sn->val;
struct linkedFeatures *lf = (struct linkedFeatures *) item;
boolean full = (vis == tvFull && isTypeBedLike(tg));
boolean withLabels = (withLeftLabels && (vis == tvPack || full) && !sn->noLabel && !tg->drawName);
if (!withLabels || startsWith("expRatio", tg->tdb->type))
    {
    heatmapDrawItemLabel(tg, sn, hvg, xOff, y, width, font, color, labelColor, vis, scale,
                         withLeftLabels);
    return;
    }
int s = tg->itemStart(tg, item);
int sClp = (s < winStart) ? winStart : s;
int x1 = round((sClp - winStart)*scale) + xOff;
int dotWidth = tl.nWidth/2;
int rightX = x1 - dotWidth;
struct heatmap *h = heatmapForLF(tg, lf);
int maxWidth = 0;
boolean leftArea = full;
if (!full)
    {
    int neighborEnd = heatmapLeftNeighborEnd(tg, sn, scale, xOff, x1);
    int leftX = (neighborEnd >= 0) ? neighborEnd + dotWidth : fullInsideX;
    maxWidth = rightX - leftX;
    // at the image edge with too little room: all labels into the left label area
    leftArea = (neighborEnd < 0 && maxWidth < heatmapCropLabelsMinWidth(tg)
                && maxWidth < heatmapMaxLabelWidth(h, font));
    }

if (tg->itemNameColor != NULL)
    {
    color = tg->itemNameColor(tg, item, hvg);
    labelColor = color;
    if (isTooLightForTextOnWhite(hvg, color))
        labelColor = somewhatDarkerColor(hvg, color);
    }
heatmapSetDrawSizes(h, tg->heightPer, (lf->end - lf->start)*scale/2.0); // as heatmapDrawItemLabel
boolean inverted = highlightItem(tg, item);

// heatmap title, and the legend to the right of it over the heatmap (as heatmapDrawItemLabel)
if (isNotEmpty(h->label))
    {
    char *mouseOver = isNotEmpty(h->legend) ? h->legend : lf->name;
    if (leftArea)
        heatmapDrawLeftAreaLabel(tg, hvg, lf, font, h->label, mouseOver, y, color, labelColor, inverted);
    else
        heatmapDrawCroppedLabel(tg, hvg, lf, font, h->label, mouseOver, rightX, maxWidth, y,
                                color, labelColor, inverted);
    }
if (isNotEmpty(h->legend))
    {
    int e = tg->itemEnd(tg, item);
    int eClp = (e > winEnd) ? winEnd : e;
    int x2 = round((eClp - winStart)*scale) + xOff;
    char cropLegend[CROPPED_LABEL_SIZE];
    char *legend = h->legend;
    if (mgFontStringWidth(font, legend) > x2 - x1)
        legend = cropTextToWidth(font, h->legend, x2 - x1, cropLegend, sizeof(cropLegend))
                 ? cropLegend : NULL;
    if (legend != NULL)
        {
        hvGfxText(hvg, x1, y, labelColor, font, legend);
        mapBoxHgcOrHgGene(hvg, lf->start, lf->end, x1, y, mgFontStringWidth(font, legend),
                          tg->heightPer, tg->track, lf->name, h->legend, NULL, TRUE, NULL);
        }
    }
y += h->rowHeight;

int i;
for (i=0; i < h->rows; i++)
    {
    if (leftArea)
        heatmapDrawLeftAreaLabel(tg, hvg, lf, font, h->rowLabels[i], NULL, y, color, labelColor,
                                 inverted);
    else
        heatmapDrawCroppedLabel(tg, hvg, lf, font, h->rowLabels[i], NULL, rightX, maxWidth, y,
                                color, labelColor, inverted);
    y += h->rowHeight;
    }
}


void heatmapMethods(struct track *tg)
/* This is intended to be invoked after commonBigBedMethods has already been applied to a track (really,
 * it's only expected to be invoked as part of bigBedMethods).
 * Cribbed from messageLineMethods, which also needs to check vis early on to decide what to do.
 * Here, we only want to set up to draw heatmaps if we're not in dense mode.
 */
{
//tg->mapsSelf = TRUE;  We're relying for now on the standard bigBed mapping, but might need to swap to mapsSelf
char *s = cartOptionalString(cart, tg->track);
if (cgiOptionalString("hideTracks"))
    {
    s = cgiOptionalString(tg->track);
    if (s != NULL && (hTvFromString(s) != tg->tdb->visibility))
        {
        cartSetString(cart, tg->track, s);
        }
    }
enum trackVisibility trackVis = tg->tdb->visibility;
if (s != NULL)
    trackVis = hTvFromString(s);
if (trackVis != tvDense)
    {
    tg->itemHeightRowsForPack = heatmapItemRowCount;
    tg->drawItemAt = heatmapDrawItemAt;
    tg->drawItemLabel = heatmapDrawItemLabel;
    tg->mapItem = heatmapMapItem;
    tg->doItemMapAndArrows = heatmapItemMapAndArrows;
    tg->itemLeftPixels = heatmapLeftPixels;
    // heatmap.cropLabels (opt-in, #38951)
    char *cropLabels = trackDbSetting(tg->tdb, CROP_LABELS_TDB_SETTING);
    if (heatmapCropLabelsMinWidth(tg) > 0)
        {
        tg->drawItemLabel = heatmapDrawItemLabelCropped;
        tg->itemLeftPixels = heatmapLeftPixelsCropped;
        }
    else if (isNotEmpty(cropLabels) && differentWord(cropLabels, "off"))
        warn("%s in track %s must be a number of pixels or off, not '%s'",
             CROP_LABELS_TDB_SETTING, tg->track, cropLabels);
    }
else if (differentWord(heatmapDenseMethod(tg), "off"))
    tg->drawItemAt = heatmapDenseDrawItemAt;
}
