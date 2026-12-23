/* hgTables - Main and utility functions for table browser. */

/* Copyright (C) 2014 The Regents of the University of California 
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "linefile.h"
#include "hash.h"
#include "memalloc.h"
#include "obscure.h"
#include "htmshell.h"
#include "cheapcgi.h"
#include "cart.h"
#include "cartTrackDb.h"
#include "decoratorUi.h"
#include "textOut.h"
#include "jksql.h"
#include "hdb.h"
#include "web.h"
#include "hui.h"
#include "hCommon.h"
#include "hgColors.h"
#include "trackDb.h"
#include "botDelay.h"
#include "grp.h"
#include "customTrack.h"
#include "dupTrack.h"
#include "pipeline.h"
#include "hgFind.h"
#include "hgTables.h"
#include "joiner.h"
#include "bedCart.h"
#include "hgMaf.h"
#include "gvUi.h"
#include "wikiTrack.h"
#include "trackHub.h"
#include "hubConnect.h"
#include "hgConfig.h"
#include "udc.h"
#include "chromInfo.h"
#include "knetUdc.h"
#include "trashDir.h"
#include "genbank.h"
#include "cleanPastedPosition.h"
#include "chromAlias.h"
#include "myVariants.h"

void usage()
/* Explain usage and exit. */
{
errAbort(
  "hgTables - Get table data associated with tracks and intersect tracks\n"
  "usage:\n"
  "   hgTables XXX\n"
  "options:\n"
  "   -xxx=XXX\n"
  );
}

/* Global variables. */
struct cart *cart;	/* This holds cgi and other variables between clicks. */
struct hash *oldVars;	/* The cart before new cgi stuff added. */
char *genome;		/* Name of genome - mouse, human, etc. */
char *database;		/* Current genome database - hg17, mm5, etc. */
char *freezeName;	/* Date of assembly. */
struct grp *fullGroupList;	/* List of all groups. */
struct grp *curGroup;	/* Currently selected group. */
struct trackDb *fullTrackList;	/* List of all tracks in database. */
struct hash *fullTableToTdbHash;        /* All tracks and subtracks keyed by tdb->table field. */
struct trackDb *curTrack;	/* Currently selected track. */
char *curTable;		/* Currently selected table. */
struct joiner *allJoiner;	/* Info on how to join tables. */

static struct pipeline *compressPipeline = (struct pipeline *)NULL;

static boolean issueBotWarning = FALSE;

char *gsTemp = NULL;
int saveStdout = -1;

/* --------------- HTML Helpers ----------------- */

void hPrintSpaces(int count)
/* Print a number of non-breaking spaces. */
{
int i;
for (i=0; i<count; ++i)
    hPrintf("&nbsp;");
}

static void stripHtmlTags(char *text)
/* remove HTML tags from text string, replacing in place by moving
 * the text up to take their place
 */
{
char *s = text;
char *e = text;
char c = *text;
for ( ; c != 0 ; )
    {
    c = *s++;
    if (c == 0)
	/*	input string is NULL, or it ended with '>' without any
	 *	opening '>'
	 */
	{
	*e = 0;
	break;
	}
    /* stays in the while loop for adjacent tags <TR><TD> ... etc */
    while (c == '<' && c != 0)
	{
	s = strchr(s,'>');
	if (s != NULL)
	    {
	    if (*s == '>') ++s; /* skip closing bracket > */
	    c = *s++;		/* next char after the closing bracket > */
	    }
	else
	    c = 0;	/* no closing bracket > found, end of string */
	}
    *e++ = c;	/*	copies all text outside tags, including ending NULL */
    }
}

void writeHtmlCell(char *text)
/* Write out a cell in an HTML table, making text not too big,
 * and stripping html tags and breaking spaces.... */
{
int maxLen = 128;
int len = strlen(text);
char *extra = "";
if (len > maxLen)
    {
    len = maxLen;
    extra = "&nbsp;...";
    }
char *s = cloneStringZ(text,len);
char *r;
stripHtmlTags(s);
eraseTrailingSpaces(s);
r = replaceChars(s, " ", "&nbsp;");
hPrintf("<TD>%s%s</TD>", r, extra);
freeMem(s);
freeMem(r);
}

static void earlyAbortHandler(char *format, va_list args)
{
// provide more explicit message when we run out of memory (#5147).
popWarnHandler();
if(strstr(format, "needLargeMem:") || strstr(format, "carefulAlloc:"))
    format = "Region selected is too large for calculation. Please specify a smaller region or try limiting to fewer data points.";
vaWarn(format, args);
if(isErrAbortInProgress())
    noWarnAbort();
}

static void errAbortHandler(char *format, va_list args)
{
// provide more explicit message when we run out of memory (#5147).
if(strstr(format, "needLargeMem:") || strstr(format, "carefulAlloc:"))
    htmlVaWarn("Region selected is too large for calculation. Please specify a smaller region or try limiting to fewer data points.", args);
else
    {
    // call previous handler
    popWarnHandler();
    vaWarn(format, args);
    }
if(isErrAbortInProgress())
    noWarnAbort();
}

static void vaHtmlOpen(char *format, va_list args)
/* Start up a page that will be in html format. */
{
cartWriteHeaderAndCont(cart, NULL, NULL);
cartVaWebStart(cart, database, format, args);
pushWarnHandler(errAbortHandler);
}

void htmlOpen(char *format, ...)
/* Start up a page that will be in html format. */
{
va_list args;
va_start(args, format);
vaHtmlOpen(format, args);
va_end(args);
// hgBotDelay(); function is now in earlyBotCheck() at the start of main()
}

void htmlClose()
/* Close down html format page. */
{
popWarnHandler();
cartWebEnd();
}


void explainWhyNoResults(FILE *f)
/* Put up a little explanation to user of why they got nothing. */
{
if (f == NULL)
    f = stdout;
fprintf(f, "# No results");
if (identifierFileName() != NULL)
    fprintf(f, " matching identifier list");
if (anyFilter())
    fprintf(f, " passing filter. To show all results: return to the table browser, under 'subset','filter' click 'clear'");
if (!fullGenomeRegion()) {
    char *region = cartUsualString(cart, "position", "undefined");
    fprintf(f, " in region '%s'. If you want to show results from the entire genome:\n", region);
    fprintf(f, "# go back to the table browser and switch the region of interest from 'position:%s' to 'genome'", region);
}
if (anyIntersection())
    fprintf(f, " after intersection");
fprintf(f, ".\n");
}

char *curTableLabel()
/* Return label for current table - track short label if it's a track */
{
if (curTrack != NULL && sameString(curTrack->table, curTable))
    return curTrack->shortLabel;
else
    return curTable;
}

char *getScriptName()
/* returns script name from environment or hardcoded for command line */
{
char *script = cgiScriptName();
if (script != NULL)
    return script;
else
    return hgTablesName();
}

void printDownloadLink(char *typeLabel, struct trackDb *tdb, char *fileName)
/* print a link to the file, so the user can download it right here */
{
if (fileName==NULL)
    return;

boolean disableGenome = (tdb && cartTrackDbIsNoGenome(database, tdb->table));

if (disableGenome) 
    printNoGenomeWarning(tdb);
else 
    {
    char *downPrefix = "";
    if (startsWith("/gbdb", fileName))
        downPrefix = "https://hgdownload.soe.ucsc.edu";

    hPrintf("<B>%s File Download:</B> <A HREF='%s%s'>%s%s</A>", typeLabel, downPrefix, fileName, downPrefix, fileName);
    }
}

boolean printTypeHelpDesc(char *type)
/* print a little link to our help docs given a track type. Return true if file type is a big* file format. */
{
boolean isBig = FALSE;

if (startsWith("vcf", type))
    {
    hPrintf("See the <A HREF=\"%s\" target=_blank>Variant Call Format specification</A> for more details<BR>\n",
            "http://www.1000genomes.org/wiki/analysis/vcf4.0");
    }
else if (startsWithWord("bigWig", type))
    {
    printf("<BR>The data is stored in the binary "
           "<A HREF=\"/goldenPath/help/bigWig.html\" TARGET=_BLANK>"
           "BigWig</A> format. Our <tt>bigWigToBedGraph</tt> and <tt>bigWigToWig</tt> tools accept a file or the URL above as the input and convert it to text.\n");
    isBig = TRUE;
    }
else if (startsWith("big", type))
    {
    printf("<BR>The data is stored in the binary "
           "<A HREF=\"/goldenPath/help/bigBed.html\" TARGET=_BLANK>"
           "BigBed</A> format. Our <tt>bigBedToBed</tt> tool accepts a file or the URL above as the input and converts it to text.<BR>\n");
    isBig = TRUE;
    }

return isBig;
}

void textOpen()
/* Start up page in text format. (No need to close this).
 *	In case of pipeline output to a compressor, it is closed
 *	at main() exit.
 */
{

// hgBotDelay function is now in earlyBotCheck() at the start of main(), and in
// this case, the issueBotWarning flag is ignored to avoid any output here
// hgBotDelayNoWarn();  // delay but suppress warning at 10-20 sec delay level because this is not html output.
char *fileName = textOutSanitizeHttpFileName(cartUsualString(cart, hgtaOutFileName, ""));
char *compressType = cartUsualString(cart, hgtaCompressType,
				     textOutCompressNone);

if (doGenomeSpace())
    {
    char hgsid[64];
    struct tempName tn;
    safef(hgsid, sizeof(hgsid), "%s", cartSessionId(cart));
    trashDirFile(&tn, "genomeSpace", hgsid, ".tmp");
    gsTemp = cloneString(tn.forCgi);
    fileName = gsTemp;
    }

compressPipeline = textOutInit(fileName, compressType, &saveStdout);
}


static boolean dbNameExists(char *db)
/* Return TRUE if db is the name of a database we can reach.  Cached, since a
 * page asks this of every table name it handles. */
{
static struct hash *checked = NULL;
if (checked == NULL)
    checked = newHash(8);
struct hashEl *hel = hashLookup(checked, db);
if (hel != NULL)
    return ptToInt(hel->val);
// a hub assembly has no database of its own, so do not try to connect to one
boolean exists = !trackHubDatabase(db) && sqlDatabaseExists(db);
hashAddInt(checked, db, exists);
return exists;
}

boolean tableHasDbPrefix(char *table)
/* Return TRUE when the text before the first dot in table is the name of a
 * database, as in uniProt.taxon.  A dot on its own does not mean that: a table
 * name can carry an assembly accession version, the way the HPRCv2 and GenArk
 * chain/net subtracks do in chainLiftOverGCA_018466835.2. */
{
char *dot = strchr(table, '.');
if (dot == NULL || dot == table)
    return FALSE;
char db[256];
if (dot - table >= (int)sizeof(db))
    return FALSE;
safencpy(db, sizeof(db), table, dot - table);
return dbNameExists(db);
}

static boolean dottedNameIsDenied(char *dbTable);

void dbOverrideFromTable(char buf[256], char **pDb, char **pTable)
/* If *pTable includes database, overrider *pDb with it, using
 * buf to hold string.  errAborts if *pTable names a database that may not be read. */
{
char *s;
if (dottedNameIsDenied(*pTable))
    errAbort("Sorry, the table %s is not available in the Table Browser.", *pTable);
if (!tableHasDbPrefix(*pTable))
    return;
safef(buf, 256, "%s", *pTable);
s = strchr(buf, '.');
if (s != NULL)
    {
    *pDb = buf;
    *s++ = 0;
    *pTable = s;
    }
if (!dbIsAllowed(*pDb, *pTable))
    errAbort("Sorry, the table %s.%s is not available in the Table Browser.", *pDb, *pTable);
}

void checkDbTableAllowed(char *db, char *table)
/* errAbort unless the Table Browser may read table, which may start with "db.", in db. */
{
char buf[256];
char *cartDb = db;
dbOverrideFromTable(buf, &db, &table);
/* Check both database names if there are two. */
if (db != cartDb && dbNameExists(cartDb) && !dbIsAllowed(cartDb, NULL))
    errAbort("Sorry, the database %s is not available in the Table Browser.", cartDb);
if (!dbIsAllowed(db, table))
    errAbort("Sorry, the table %s.%s is not available in the Table Browser.", db, table);
}

boolean fullGenomeRegion()
/* Return TRUE if region is full genome. */
{
char *regionType = cartUsualString(cart, hgtaRegionType, "genome");
return sameString(regionType, "genome");
}

boolean isNoGenomeDisabled(char *db, char *table)
/* Return TRUE if table (or a track with which it is associated) has 'tableBrowser noGenome'
 * and region is genome. */
{
return (fullGenomeRegion() && cartTrackDbIsNoGenome(db, table));
}

void checkNoGenomeDisabled(char *db, char *table)
/* Before producing output, make sure that the URL hasn't been hacked to make a
 * genome-wide query on a noGenome table. */
{
if (isNoGenomeDisabled(db, table))
    errAbort("Can't do genome-wide query on %s.  "
             "Please go back and choose a position range.", table);
}

void checkNoQuickLift(struct trackDb *track)
/* Before producing output, make sure the track isn't being remapped via
 * QuickLift -- the underlying data is in the source assembly's coordinates,
 * so output queries against the destination assembly's region won't make
 * sense. */
{
if (track != NULL && trackDbSetting(track, "quickLiftUrl") != NULL)
    errAbort("Get output is not supported for QuickLift tracks.  "
             "QuickLift remaps tracks from another assembly on the fly for display, "
             "but the underlying data is in the source assembly's coordinates.  "
             "Please go back to the genome browser and switch to the source assembly "
             "to retrieve this track's data.");
}

static int regionCmp(const void *va, const void *vb)
/* Compare to sort based on chrom,start */
{
const struct region *a = *((struct region **)va);
const struct region *b = *((struct region **)vb);
int dif;
dif = chrStrippedCmp(a->chrom, b->chrom);
if (dif == 0)
    dif = a->start - b->start;
return dif;
}

static struct region *getRegionsFullGenomeLocal()
/* get all the chrom ranges for a local database */
{
struct sqlConnection *conn = hAllocConn(database);
struct sqlResult *sr;
char **row;
struct region *region, *regionList = NULL;

char query[1024];
sqlSafef(query, sizeof query, "select chrom,size from chromInfo");
sr = sqlGetResult(conn, query);
while ((row = sqlNextRow(sr)) != NULL)
    {
    AllocVar(region);
    region->chrom = cloneString(row[0]);
    region->end = sqlUnsigned(row[1]);
    region->fullChrom = TRUE;
    region->name = NULL;		/* unused for full chrom */
    slAddHead(&regionList, region);
    }
slSort(&regionList, regionCmp);
sqlFreeResult(&sr);
hFreeConn(&conn);
return regionList;
}

static struct region *getRegionsFullGenomeHub()
/* get all the chrom ranges for a hub database */
{
struct chromInfo *ci = trackHubAllChromInfo(database);
struct region *region, *regionList = NULL;

AllocVar(region);
for(; ci; ci = ci->next)
    {
    AllocVar(region);
    region->chrom = cloneString(ci->chrom);
    region->end = ci->size;
    region->fullChrom = TRUE;
    region->name = NULL;		/* unused for full chrom */
    slAddHead(&regionList, region);
    }
slSort(&regionList, regionCmp);
return regionList;
}

struct region *getRegionsFullGenome()
/* Get a region list that covers all of each chromosome. */
{
if (trackHubDatabase(database))
    return getRegionsFullGenomeHub();
return getRegionsFullGenomeLocal();
}

struct region *getEncodeRegions()
/* Get encode regions from encodeRegions table. */
{
struct sqlConnection *conn = hAllocConn(database);
struct sqlResult *sr;
char **row;
struct region *list = NULL, *region;

char query[1024];
sqlSafef(query, sizeof query, "select chrom,chromStart,chromEnd,name from encodeRegions order by name desc");
sr = sqlGetResult(conn, query);
while ((row = sqlNextRow(sr)) != NULL)
    {
    AllocVar(region);
    region->chrom = cloneString(row[0]);
    region->start = atoi(row[1]);
    region->end = atoi(row[2]);
    region->name = cloneString(row[3]);	/* encode region name	*/
    slAddHead(&list, region);
    }
sqlFreeResult(&sr);
hFreeConn(&conn);
return list;
}

struct hgPositions *lookupPosition(struct dyString *dyWarn)
/* Look up position (aka range) if need be.  Return a container of matching tables and positions.
 * Warnings/errors are appended to dyWarn. */
{
char *range = cleanPastedPosition(cloneString(cartUsualString(cart, hgtaRange, "")));
range = trimSpaces(range);
/* "default" comes from position=default URLs, it is not a search term, as in cartGetPosition() */
if (isEmpty(range) || sameString(range, "default"))
    range = hDefaultPos(database);
struct hgPositions *hgp = hgFindSearch(cart, &range, NULL, NULL, NULL, getScriptName(), dyWarn, NULL);
cartSetString(cart, hgtaRange, range);
return hgp;
}

boolean isRegionWholeGenome()
/* Return TRUE if the current region is the whole genome. */
{
char *regionType = cartUsualString(cart, hgtaRegionType, hgtaRegionTypeGenome);

if (sameString(regionType, hgtaRegionTypeGenome))
    return TRUE;

return FALSE;
}

struct region *getRegions()
/* Consult cart to get list of regions to work on. */
{
char *regionType = cartUsualString(cart, hgtaRegionType, "genome");
struct region *regionList = NULL, *region;
if (sameString(regionType, hgtaRegionTypeGenome))
    {
    regionList = getRegionsFullGenome();
    }
else if (sameString(regionType, hgtaRegionTypeRange))
    {
    char *range = cartString(cart, hgtaRange);
    boolean parseOk = FALSE;
    regionList = AllocVar(region);
    if (! strchr(range, ':'))
	parseOk = ((region->chrom = hgOfficialChromName(database, range)) != NULL);
    else
	parseOk = hgParseChromRange(database, range, &region->chrom, &region->start,
				    &region->end);
    if (! parseOk)
	{
	errAbort("Bad position %s, please enter something else in position box",
		 range);
	}
    region->name = NULL;	/*	unused for range	*/
    }
else if (sameString(regionType, hgtaRegionTypeEncode))
    {
    regionList = getEncodeRegions();
    }
else if (sameString(regionType, hgtaRegionTypeUserRegions) &&
	(NULL != userRegionsFileName()))
    {
    regionList = getUserRegions(userRegionsFileName());
    }
else
    {
    regionList = getRegionsFullGenome();
    }
return regionList;
}

char *getRegionName()
/* Get a name for selected region.  Don't free this. */
{
char *region = cartUsualString(cart, hgtaRegionType, "genome");
if (sameString(region, "range"))
    region = cartUsualString(cart, hgtaRange, "n/a");
return region;
}

static char *qualifyFields(char *fields, char *table)
/* Return a copy of the comma-separated field list with each plain column name
 * written as table.column.  A column named after a reserved word (offset, in
 * every maf and wiggle table since MariaDB 10.6) is a syntax error on its own,
 * but is accepted after a dot.  Leaves alone a field that already has a dot or
 * is not a name, such as *, or the '.' and 0 placeholders bedList.c asks for.
 * Returns NULL for a NULL list. */
{
if (fields == NULL)
    return NULL;
struct dyString *dy = dyStringNew(0);
struct slName *el, *list = slNameListFromComma(fields);
for (el = list; el != NULL; el = el->next)
    {
    char *f = trimSpaces(el->name);
    if (isEmpty(f))
        continue;
    if (dy->stringSize > 0)
        dyStringAppendC(dy, ',');
    if ((isalpha(f[0]) || f[0] == '_') && strchr(f, '.') == NULL)
        dyStringPrintf(dy, "%s.%s", table, f);
    else
        dyStringAppend(dy, f);
    }
slFreeList(&list);
return dyStringCannibalize(&dy);
}

struct sqlResult *regionQuery(struct sqlConnection *conn, char *table,
	char *fields, struct region *region, boolean isPositional,
	char *extraWhere)
/* Construct and execute query for table on region. Returns NULL if
 * table doesn't exist (e.g. missing split table for region->chrom). */
{
struct sqlResult *sr;
if (isPositional)
    {
    /* Check for missing split tables before querying: */
    char *db = sqlGetDatabase(conn);
    struct hTableInfo *hti = hFindTableInfo(db, region->chrom, table);
    char fullTableName[256];
    if (hti == NULL)
	return NULL;
    else if (hti->isSplit)
	{
	safef(fullTableName, sizeof(fullTableName),
	      "%s_%s", region->chrom, table);
	if (!sqlTableExists(conn, fullTableName))
	    return NULL;
	}
    else
        safecpy(fullTableName, sizeof(fullTableName), hti->rootName);
    // name the table exactly as hExtendedRangeQuery() puts it in the FROM clause
    char *qualified = qualifyFields(fields, fullTableName);
    if (region->fullChrom) /* Full chromosome. */
	{
	sr = hExtendedChromQuery(conn, table, region->chrom,
		extraWhere, FALSE, qualified, NULL);
	}
    else
	{
	sr = hExtendedRangeQuery(conn, table, region->chrom, region->start, region->end,
		extraWhere, TRUE, qualified, NULL);
	}
    freeMem(qualified);
    }
else
    {
    struct dyString *query = dyStringNew(0);
    char *qualified = qualifyFields(fields, table);
    sqlCkIl(fieldsSafe,qualified)
    freeMem(qualified);
    sqlDyStringPrintf(query, "select %-s from %s", fieldsSafe, table);
    if (extraWhere)
         {
	 sqlDyStringPrintf(query, " where %-s", extraWhere);
	 }
    sr = sqlGetResult(conn, query->string);
    dyStringFree(&query);
    }
return sr;
}

char *getDbTable(char *db, char *table)
/* If table already contains its real database as a dot-prefix, then
 * return a clone of table; otherwise alloc and return db.table . */
{
if (sameString(table, WIKI_TRACK_TABLE))
    {
    char dbTable[256];
    safef(dbTable, sizeof(dbTable), "%s.%s", wikiDbName(), WIKI_TRACK_TABLE);
    return cloneString(dbTable);
    }
else if (tableHasDbPrefix(table))
    return cloneString(table);
else
    {
    char dbTable[256];
    safef(dbTable, sizeof(dbTable), "%s.%s", db, table);
    return cloneString(dbTable);
    }
}


char *connectingTableForTrack(char *rawTable)
/* Return table name to use with all.joiner for track.
 * You can freeMem this when done. */
{
return cloneString(rawTable);
}

char *chromTable(struct sqlConnection *conn, char *table)
/* Get chr1_table if it exists, otherwise table.
 * You can freeMem this when done. */
{
if (isHubTrack(table))
    return cloneString(table);
else
    {
    if (sqlTableExists(conn, table))
	return cloneString(table);
    else
	{
	// A split table is named for a chrom of the database it is in, which on a
	// schema page is not always the cart's (sacCer2's tables are chrI_intronEst).
	char *db = sqlGetDatabase(conn);
	if (sameOk(db, CUSTOM_TRASH))
	    return cloneString(table);
	char *chrom = hDefaultChrom(db != NULL ? db : database);
	if (chrom == NULL)
	    return cloneString(table);
	char buf[256];
	safef(buf, sizeof(buf), "%s_%s", chrom, table);
	return cloneString(buf);
	}
    }
}

struct hTableInfo *hubTrackTableInfo(struct trackDb *tdb)
/* Given trackDb entry for a hub track, wrap table info around it. */
{
struct hTableInfo *hti = NULL;
if (tdb->subtracks == NULL)
    {
    if (startsWithWord("bigBed", tdb->type) || startsWithWord("bigGenePred", tdb->type) ||
        startsWithWord("bigNarrowPeak", tdb->type))
	hti = bigBedToHti(tdb->table, NULL);
    else if (startsWithWord("longTabix", tdb->type))
	hti = longTabixToHti(tdb->table);
    else if (startsWithWord("bam", tdb->type))
	hti = bamToHti(tdb->table);
    else if (startsWithWord("vcfTabix", tdb->type))
	hti = vcfToHti(tdb->table, TRUE);
    else if (sameWord("hic", tdb->type))
	hti = hicToHti(tdb->table);
    }
if (hti == NULL)
    {
    AllocVar(hti);
    hti->rootName = cloneString(tdb->track);
    hti->isPos = TRUE;
    hti->type = cloneString(tdb->type);
    }
return hti;
}

struct hTableInfo *maybeGetHti(char *db, char *table, struct sqlConnection *conn)
/* Return primary table info, but don't abort if table not there. Conn should be open to db. */
{
struct hTableInfo *hti = NULL;
boolean isTabix = FALSE;

if (isHubTrack(table))
    {
    struct trackDb *tdb = hashMustFindVal(fullTableToTdbHash, table);
    hti = hubTrackTableInfo(tdb);
    }
else if (isBigBed(database, table, curTrack, ctLookupName))
    hti = bigBedToHti(table, conn);
else if (isBigWigTable(table))
    hti = bigWigToHti(table);
else if (isLongTabixTable(table))
    hti = longTabixToHti(table);
else if (isBamTable(table))
    hti = bamToHti(table);
else if (isVcfTable(table, &isTabix))
    {
    boolean isTabix = trackIsType(database, table, curTrack, "vcfTabix", ctLookupName);
    hti = vcfToHti(table, isTabix);
    }
else if (isHicTable(table))
    hti = hicToHti(table);
else if (isCustomTrack(table) || isMyVariantsTrack(table) ||
         (strchr(table, '.') != NULL &&
          isMyVariantsTrack(strchr(table, '.') + 1)))
    {
    char *dot = strchr(table, '.');
    if (dot != NULL && isMyVariantsTrack(dot + 1))
        /* The qualified storage form ("customDataNN.myVariants_<user>_<suffix>")
         * names the SQL table this describes rather than picking out a track to
         * ask.  Read the fields off the table, the way getRegionAsBed does. */
        hti = hFindTableInfo(db, hDefaultChrom(database), table);
    else
        hti = ctToHti(ctLookupName(table));
    }
else if (sameWord(table, WIKI_TRACK_TABLE))
    {
    hti = wikiHti();
    }
else if (trackHubDatabase(db))
    {
    /* Hub assemblies have no SQL database; can't look up table via hFindTableInfo. */
    hti = NULL;
    }
else
    {
    char *track;
    if (startsWith("chrN_", table))
	track = table + strlen("chrN_");
    else
	track = table;
    hti = hFindTableInfo(db, NULL, track);
    }
return(hti);
}

struct hTableInfo *getHti(char *db, char *table, struct sqlConnection *conn)
/* Return primary table info. */
{
struct hTableInfo *hti = maybeGetHti(db, table, conn);

if (hti == NULL)
    {
    errAbort("Could not find table info for table %s in db %s",
	     table, db);
    }
return(hti);
}

struct hTableInfo *getHtiOnDb(char *db, char *table)
/* Return primary table info. */
{
struct sqlConnection *conn = hAllocConn(db);
struct hTableInfo *hti = getHti(db, table, conn);
hFreeConn(&conn);
return hti;
}

struct hTableInfo *maybeGetHtiOnDb(char *db, char *table)
/* Return primary table info, but don't abort if table not there. */
{
struct sqlConnection *conn = NULL;

if (!trackHubDatabase(database))
    conn = hAllocConn(db);
struct hTableInfo *hti = maybeGetHti(db, table, conn);
hFreeConn(&conn);
return hti;
}


boolean isPositional(char *db, char *table)
/* Return TRUE if it looks to be a positional table. */
{
boolean result = FALSE;
struct sqlConnection *conn = hAllocConn(db);
if (sqlTableExists(conn, "chromInfo"))
    {
    char chromName[64];
    struct hTableInfo *hti;
    char query[1024];
    sqlSafef(query, sizeof query, "select chrom from chromInfo limit 1");
    sqlQuickQuery(conn, query, chromName, sizeof(chromName));
    hti = hFindTableInfo(db, chromName, table);
    if (hti != NULL)
	{
	result = htiIsPositional(hti);
	}
    }
hFreeConn(&conn);
return result;
}

boolean isSqlStringType(char *type)
/* Return TRUE if type is a stringish SQL type. */
{
return strstr(type, "char") || strstr(type, "text")
       || strstr(type, "blob");
}

boolean isSqlEnumType(char *type)
/* Return TRUE if type is an enum. */
{
return startsWith("enum", type);
}

boolean isSqlSetType(char *type)
/* Return TRUE if type is a set. */
{
return startsWith("set", type);
}

boolean isSqlNumType(char *type)
/* Return TRUE if it is a numerical SQL type. */
{
return strstr(type, "int") || strstr(type, "float") || strstr(type, "double");
}

boolean isSqlIntType(char *type)
/* Return TRUE if it is an integer SQL type. */
{
return (strstr(type, "int") != NULL);
}

static struct trackDb *findTrackInGroup(char *name, struct trackDb *trackList,
	struct grp *group)
/* Find named track that is in group (NULL for any group).
 * Return NULL if can't find it. */
{
struct trackDb *track;
if (group != NULL && sameString(group->name, "all"))
    group = NULL;
for (track = trackList; track != NULL; track = track->next)
    {
    if (sameString(name, track->track) &&
       (group == NULL || sameString(group->name, track->grp)))
       return track;
    if (track->subtracks)
        {
	struct trackDb *subtrack = findTrackInGroup(name, track->subtracks, group);
	if (subtrack != NULL)
            // Return composite track if given a subtrack name (e.g. hg19 refGene track to
            // hg38 refSeqComposite, #19920)
	    return track;
	}
    }
return NULL;
}

struct trackDb *findTrack(char *name, struct trackDb *trackList)
/* Find track, or return NULL if can't find it. */
{
return findTrackInGroup(name, trackList, NULL);
}

struct trackDb *mustFindTrack(char *name, struct trackDb *trackList)
/* Find track or squawk and die. */
{
struct trackDb *track = findTrack(name, trackList);
if (track == NULL)
    {
    if (isCustomTrack(name))
        errAbort("Can't find custom track %s. "
	         "If it's been 8 hours since you accessed this track you "
		 "may just need to upload it again.", name);
    else
	errAbort("Track %s doesn't exist in database %s.", name, database);
    }
return track;
}

static char *undupedTrackName(struct cart *cart, char *varName)
/* Return cartString for varName after removing any dup_N_ prefixes */
{
char *s = cartOptionalString(cart, varName);

if (s == NULL)
    return NULL;

return dupTrackSkipToSourceName(s);
}

struct trackDb *findSelectedTrack(struct trackDb *trackList,
	struct grp *group, char *varName)
/* Find selected track - from CGI variable if possible, else
 * via various defaults. */
{
char *name = undupedTrackName(cart, varName);
struct trackDb *track = NULL;

if (name != NULL)
    {
    track = findTrackInGroup(name, trackList, group);
    }
if (track == NULL)
    {
    if (group == NULL || sameString(group->name, "all"))
        track = trackList;
    else
	{
	for (track = trackList; track != NULL; track = track->next)
	    if (sameString(track->grp, group->name))
	         break;
	}
    }
return track;
}

static struct grp *findGroup(struct grp *groupList, char *name)
/* Return named group in list, or NULL if not found. */
{
struct grp *group;
for (group = groupList; group != NULL; group = group->next)
    if (sameString(name, group->name))
        return group;
return NULL;
}

struct grp *findSelectedGroup(struct grp *groupList, char *cgiVar)
/* Find user-selected group if possible.  If not then
 * go to various levels of defaults. */
{
char *defaultGroup = "genes";
char *name = cartUsualString(cart, cgiVar, defaultGroup);
struct grp *group = findGroup(groupList, name);
if (group == NULL)
    group = findGroup(groupList, defaultGroup);
if (group == NULL)
    group = groupList;
return group;
}

static char *findSelectedTable(struct trackDb *track, char *var)
/* Find selected table.  Default to main track table if none
 * found. */
{
if (track == NULL)
    return cartString(cart, var);
else if (isCustomTrack(track->table) || isMyVariantsTrack(track->table))
    return track->table;
else
    {
    struct slName *tableList = cartTrackDbTablesForTrack(database, track, TRUE);
    char *table = cartUsualString(cart, var, tableList->name);
    if (slNameInList(tableList, table))
	return table;
    return tableList->name;
    }
}



void addWhereClause(struct dyString *query, boolean *gotWhere)
/* Add where clause to query.  If already have a where clause
 * add 'and' to it. */
{
if (*gotWhere)
    {
    sqlDyStringPrintf(query, " and ");
    }
else
    {
    sqlDyStringPrintf(query, " where ");
    *gotWhere = TRUE;
    }
}

boolean htiIsPositional(struct hTableInfo *hti)
/* Return TRUE if hti looks like it's from a positional table. */
{
return isCustomTrack(hti->rootName) || isMyVariantsTrack(hti->rootName) || hti->isPos;
#ifdef OLD
    ((hti->startField[0] && hti->endField[0]) &&
	(hti->chromField[0] || sameString(hti->rootName, "gl")));
#endif /* OLD */
}

char *getIdField(char *db, struct trackDb *track, char *table,
	struct hTableInfo *hti)
/* Get ID field for table, or NULL if none.  FreeMem result when done */
{
char *idField = NULL;
if (hti != NULL && hti->nameField[0] != 0)
    idField = cloneString(hti->nameField);
else if (track != NULL && !tdbIsComposite(track))
    {
    struct hTableInfo *trackHti = maybeGetHtiOnDb(db, track->table);
    if (trackHti != NULL && (isCustomTrack(table) || isMyVariantsTrack(table)))
        idField = cloneString(trackHti->nameField);
    else if (hti != NULL && trackHti != NULL && trackHti->nameField[0] != 0)
        {
        struct joinerPair *jp, *jpList;
        jpList = joinerRelate(allJoiner, db, track->table, NULL);
        for (jp = jpList; jp != NULL; jp = jp->next)
            {
            if (sameString(jp->a->field, trackHti->nameField))
                {
                if ( sameString(jp->b->database, db)
                && sameString(jp->b->table, table) )
                    {
                    idField = cloneString(jp->b->field);
                    break;
                    }
                }
            }
        joinerPairFreeList(&jpList);
        }
    }
/* If we haven't found the answer but this looks like a non-positional table,
 * use the first field.  Skip for hub assemblies, which have no SQL database, and
 * for anything else with no SQL table to describe.  showMainControlTable() only
 * looks up hTableInfo when the table name has no dot in it, taking a dot to mean
 * another database, so a file-backed track whose name carries an accession
 * version -- chainLiftOverGCA_018466835.2 and the rest of the HPRCv2 and GenArk
 * chain/net subtracks -- arrives here with hti NULL.  Describing a table that
 * does not exist aborts in the middle of the page, leaving unclosed table rows
 * behind. */
if (idField == NULL && !isCustomTrack(table) && !isMyVariantsTrack(table)
    && (hti == NULL || !hti->isPos) && !trackHubDatabase(db))
    {
    struct sqlConnection *conn = track ? hAllocConnTrack(db, track) : hAllocConn(db);
    if (sqlTableExists(conn, table))
        {
        struct slName *fieldList = sqlListFields(conn, table);
        if (fieldList == NULL)
            errAbort("getIdField: Can't find fields of table %s", table);
        idField = cloneString(fieldList->name);
        slFreeList(&fieldList);
        }
    hFreeConn(&conn);
    }
return idField;
}

int countTableColumns(struct sqlConnection *conn, char *table)
/* Count columns in table. */
{
char *splitTable = chromTable(conn, table);
int count = sqlCountColumnsInTable(conn, splitTable);
freez(&splitTable);
return count;
}

#if defined(__GNUC__)
static void hOrFPrintf(FILE *f, char *format, ...)
__attribute__((format(printf, 2, 3)));
#endif

static void hOrFPrintf(FILE *f, char *format, ...)
/* fprintf if f is non-null, else hPrintf. */
{
va_list(args);
va_start(args, format);
if (f != NULL)
    {
    vfprintf(f, format, args);
    if (ferror(f))
	noWarnAbort();
    }
else
    hvPrintf(format, args);
va_end(args);
}



static void itemRgbDataOut(FILE *f, char **row, int lastCol, int itemRgbCol)
/*	display bed data, show "reserved" column as r,g,b	*/
{
int colIx;
int rgb;

/*	Print up to itemRgbCol	*/
for (colIx = 0; (colIx < itemRgbCol) && (colIx < lastCol); ++colIx)
    hOrFPrintf(f, "%s\t", emptyForNull(row[colIx]));

/*	Print out the itemRgbCol column	*/
rgb = atoi(row[itemRgbCol]);
hOrFPrintf(f, "%d,%d,%d", (rgb & 0xff0000) >> 16,
	(rgb & 0xff00) >> 8, (rgb & 0xff));

/*	Print the rest if there are any	*/
if (itemRgbCol < lastCol)
    {
    hOrFPrintf(f, "\t");
    for (colIx = itemRgbCol+1; colIx < lastCol; ++colIx)
	hOrFPrintf(f, "%s\t", emptyForNull(row[colIx]));
    hOrFPrintf(f, "%s\n", emptyForNull(row[lastCol]));
    }
else
    hOrFPrintf(f, "\n");	/*	itemRgbCol was the last column	*/
}

static int itemRgbHeader(FILE *f, struct sqlResult *sr, int lastCol, char outSep)
/*	print out bed header, recognize "reserved" column, return which
 *	column it is, or -1 if not found
 */
{
int colIx;
int ret = -1;
char *field = sqlFieldName(sr);
for (colIx = 0; colIx < lastCol; ++colIx)
    {
    if (sameWord("reserved",field))
	{
	hOrFPrintf(f, "itemRgb%c", outSep);
	ret = colIx;
	}
    else
	hOrFPrintf(f, "%s%c", field, outSep);
    field = sqlFieldName(sr);
    }
if (sameWord("reserved",field))
    {
    hOrFPrintf(f, "itemRgb\n");
    ret = lastCol;
    }
else
    hOrFPrintf(f, "%s\n", field);

return(ret);
}

static void tabOutCell(FILE *f, char *val, char outSep, boolean escapeText)
/* Write one cell of tab or comma separated output, a NULL as an empty cell.
 * With escapeText, tabs and newlines are written as \t and \n and a quote in
 * comma separated output is doubled, so free text cannot split a row. */
{
char *s = emptyForNull(val);
char *escaped = NULL;
if (escapeText)
    {
    escaped = sqlEscapeTabFileString(s);
    if (outSep == ',')
        {
        char *doubled = replaceChars(escaped, "\"", "\"\"");
        freeMem(escaped);
        escaped = doubled;
        }
    s = escaped;
    }
if (outSep == ',')
    hOrFPrintf(f, "\"%s\"", s);
else
    hOrFPrintf(f, "%s", s);
freeMem(escaped);
}

void doTabOutDb( char *db, char *dbVarName, char *table, char *tableVarName,
        FILE *f, struct sqlConnection *conn, char *fields, char outSep)
/* Do tab-separated output on fields of a single table. */
{
struct region *regionList = getRegions();
struct region *region;
struct hTableInfo *hti = NULL;
struct dyString *fieldSpec = dyStringNew(256);
struct hash *idHash = NULL;
int outCount = 0;
boolean isPositional;
int fieldCount;
char *idField;
boolean showItemRgb = FALSE;
int itemRgbCol = -1;        /*        -1 means not found        */
boolean printedColumns = FALSE;
struct trackDb *tdb = findTdbForTable(db, curTrack, table, ctLookupName);
/* My Annotations values are typed by the user, and a description can hold a
 * tab or a newline that would split one record across lines. */
boolean escapeText = isMyVariantsTrack(tableVarName);

hti = getHti(db, table, conn);
idField = getIdField(db, curTrack, table, hti);

showItemRgb=bedItemRgb(tdb);        /* should we expect itemRgb instead of "reserved" */

/* If they didn't pass in a field list assume they want all fields. */
if (fields != NULL)
    {
    dyStringAppend(fieldSpec, fields);
    fieldCount = countChars(fields, ',') + 1;
    }
else
    {
    dyStringAppend(fieldSpec, "*");
    fieldCount = countTableColumns(conn, table);
    }

/* If can find id field for table then get
 * uploaded list of identifiers, create identifier hash
 * and add identifier column to end of result set. */
char *identifierFilter = NULL;
if (idField != NULL)
    {
    /* Pasted identifiers are kept under the name the user picked, which for a
     * custom track is not its SQL table. */
    idHash = identifierHash(dbVarName, tableVarName);
    if (idHash != NULL)
        {
        identifierFilter = identifierWhereClause(idField, idHash);
        if (isEmpty(identifierFilter))
            {
            dyStringAppendC(fieldSpec, ',');
            dyStringAppend(fieldSpec, idField);
            }
        }
    }
isPositional = htiIsPositional(hti);

/* Loop through each region. */
for (region = regionList; region != NULL; region = region->next)
    {
    struct sqlResult *sr;
    char **row;
    int colIx, lastCol = fieldCount-1;
    char *filter = filterClause(dbVarName, tableVarName, region->chrom, identifierFilter);

    sr = regionQuery(conn, table, fieldSpec->string,
            region, isPositional, filter);
    if (sr == NULL)
        continue;

    /* First time through print column names. */
    if (! printedColumns)
        {
        // Show only the SQL filter built from filter page options, not identifierFilter,
        // because identifierFilter can get enormous (like 126kB for 12,500 rsIDs).
        char *filterNoIds = filterClause(dbVarName, tableVarName, region->chrom, NULL);
        if (filterNoIds != NULL)
            {
            /* A custom track's SQL table name is internal; show the track name. */
            char *shown = filterNoIds+NOSQLINJ_SIZE;
            if (differentString(table, tableVarName))
                shown = replaceChars(shown, table, tableVarName);
            hOrFPrintf(f, "#filter: %s\n", shown);
            }
        hOrFPrintf(f, "#");
        if (showItemRgb)
            {
            itemRgbCol = itemRgbHeader(f, sr, lastCol, outSep);
            if (itemRgbCol == -1)
                showItemRgb = FALSE;        /*  did not find "reserved" */
            }
        else
            {
            for (colIx = 0; colIx < lastCol; ++colIx)
                {
                if (outSep == ',') hOrFPrintf(f, "\"");
                hOrFPrintf(f, "%s", sqlFieldName(sr));
                if (outSep == ',') hOrFPrintf(f, "\"");
                hOrFPrintf(f, "%c", outSep);
                }
            if (outSep == ',') hOrFPrintf(f, "\"");
            hOrFPrintf(f, "%s", sqlFieldName(sr));
            if (outSep == ',') hOrFPrintf(f, "\"");
            hOrFPrintf(f, "\n");
            }
        printedColumns = TRUE;
        }
    while ((row = sqlNextRow(sr)) != NULL)
        {
        if (idHash == NULL || isNotEmpty(identifierFilter) || hashLookup(idHash, row[fieldCount]))
            {
            if (showItemRgb)
                itemRgbDataOut(f, row, lastCol, itemRgbCol);
            else
                {
                for (colIx = 0; colIx < lastCol; ++colIx)
                    {
                    tabOutCell(f, row[colIx], outSep, escapeText);
                    hOrFPrintf(f, "%c", outSep);
                    }
                tabOutCell(f, row[lastCol], outSep, escapeText);
                hOrFPrintf(f, "\n");
                }
            ++outCount;
            }
        }
    sqlFreeResult(&sr);
    if (!isPositional)
        break;        /* No need to iterate across regions in this case. */
    freez(&filter);
    }

/* Do some error diagnostics for user. */
if (outCount == 0)
    explainWhyNoResults(f);
hashFree(&idHash);
}


void doTabOutTable( char *db, char *table, FILE *f, struct sqlConnection *conn, char *fields, char outSep)
/* Do tab-separated output on fields of a single table. */
{
boolean isTabix = FALSE;
if (isBigBed(database, table, curTrack, ctLookupName))
    bigBedTabOut(db, table, conn, fields, f, outSep);
else if (isLongTabixTable(table))
    longTabixTabOut(db, table, conn, fields, f, outSep);
else if (isBamTable(table))
    bamTabOut(db, table, conn, fields, f, outSep);
else if (isVcfTable(table, &isTabix))
    vcfTabOut(db, table, conn, fields, f, isTabix);
else if (isHicTable(table))
    hicTabOut(db, table, conn, fields, f, outSep);
else if (isCustomTrack(table) || isMyVariantsTrack(table))
    {
    doTabOutCustomTracks(db, table, conn, fields, f, outSep);
    }
else
    doTabOutDb(db, db, table, table, f, conn, fields, outSep);
}

struct slName *fullTableFields(char *db, char *table)
/* Return list of fields in db.table.field format. */
{
char dtBuf[256];
struct sqlConnection *conn=NULL;
struct slName *fieldList = NULL, *dtfList = NULL, *field, *dtf;
if (isBigBed(database, table, curTrack, ctLookupName))
    {
    if (!trackHubDatabase(database))
	conn = hAllocConn(db);
    fieldList = bigBedGetFields(table, conn);
    hFreeConn(&conn);
    }
else if (isLongTabixTable(table))
    fieldList = getLongTabixFields(6);
else if (isHalTable(table))
    fieldList = getBedFields(6);
else if (isBamTable(table))
    fieldList = bamGetFields(table);
else if (isVcfTable(table, NULL))
    fieldList = vcfGetFields(table);
else if (isHicTable(table))
    fieldList = hicGetFields(table);
else if (isCustomTrack(table) || isMyVariantsTrack(table))
    {
    struct customTrack *ct = ctLookupName(table);
    char *type = ct->dbTrackType;
    if (type != NULL)
        {
        conn = hAllocConn(CUSTOM_TRASH);
        if (startsWithWord("maf", type) ||
                isMyVariantsType(type) ||
                sameWord("bedDetail", type) ||
                sameWord("barChart", type) ||
                sameWord("interact", type) ||
                sameWord("bedMethyl", type) ||
                sameWord("pgSnp", type))
            {
            fieldList = sqlListFields(conn, ct->dbTableName);
            if (isMyVariantsTrack(table))
                myVariantsStripHiddenFields(&fieldList);
            }
        hFreeConn(&conn);
        }
    if (fieldList == NULL)
	fieldList = getBedFields(ct->fieldCount);
    }
else
    {
    char *splitTable;
    dbOverrideFromTable(dtBuf, &db, &table);
    conn = hAllocConn(db);
    splitTable = chromTable(conn, table);
    fieldList = sqlListFields(conn, splitTable);
    freez(&splitTable);
    hFreeConn(&conn);
    }
for (field = fieldList; field != NULL; field = field->next)
    {
    char buf[256];
    safef(buf, sizeof(buf), "%s.%s.%s", db, table, field->name);
    dtf = slNameNew(buf);
    slAddHead(&dtfList, dtf);
    }
slReverse(&dtfList);
slFreeList(&fieldList);
return dtfList;
}

void doOutPrimaryTable(char *table, struct sqlConnection *conn)
/* Dump out primary table. */
{
if (anySubtrackMerge(database, table))
    errAbort("Can't do all fields output when subtrack merge is on. "
    "Please go back and select another output type (BED or custom track is good), or clear the subtrack merge.");
if (anyIntersection())
    errAbort("Can't do all fields output when intersection is on. "
    "Please go back and select another output type (BED or custom track is good), or clear the intersection.");
textOpen();
char sep = sameString(cartUsualString(cart, hgtaOutSep, outTab), outTab) ? '\t' : ',';
if (sameWord(table, WIKI_TRACK_TABLE))
    sepOutSelectedFields(wikiDbName(), table, NULL, fullTableFields(wikiDbName(), table), sep);
else
    sepOutSelectedFields(database, table, NULL, fullTableFields(database, table), sep);
}

void ensureVisibility(char *db, char *table, struct trackDb *tdb)
/* Check track visibility; if hide, print out CGI to set it to pack or full. */
{
enum trackVisibility vis = tvHide;
char *cartVis = cartOptionalString(cart, table);
if (isNotEmpty(cartVis))
    vis = hTvFromString(cartVis);
else
    {
    if (tdb == NULL)
	tdb = hTrackDbForTrackAndAncestors(db, table);
    if (tdb != NULL)
	{
	cartVis = cartOptionalString(cart, tdb->track);
	if (isNotEmpty(cartVis))
	    vis = hTvFromString(cartVis);
	else
	    vis = tdb->visibility;
	}
    }
if (vis == tvHide)
    {
    enum trackVisibility openVis = tvFull;
    if (tdb != NULL)
	{
	if (tdb->canPack)
	    openVis = tvPack;
	hPrintf("&%s=%s", table, hStringFromTv(openVis));
	if (!sameString(table, tdb->track))
	    hPrintf("&%s_sel=1", table);
	}
    else
	hPrintf("&%s=%s", table, hStringFromTv(openVis));
    }
}

void doOutHyperlinks(char *table, struct sqlConnection *conn)
/* Output as genome browser hyperlinks. */
{
char *table2 = cartOptionalString(cart, hgtaIntersectTrack);
int outputPad = cartUsualInt(cart, hgtaOutputPad,0);
struct region *region, *regionList = getRegions();
char posBuf[64];
int count = 0;

htmlOpen("Hyperlinks to Genome Browser");
for (region = regionList; region != NULL; region = region->next)
    {
    struct lm *lm = lmInit(64*1024);
    struct bed *bedList, *bed;
    bedList = cookedBedList(conn, table, region, lm, NULL);
    for (bed = bedList; bed != NULL; bed = bed->next)
	{
	char *name;
        int start = max(0,bed->chromStart+1-outputPad);
        int end = min(hChromSize(database, bed->chrom),bed->chromEnd+outputPad);
	safef(posBuf, sizeof(posBuf), "%s:%d-%d",
		    bed->chrom, start, end);
	/* Construct browser anchor URL with tracks we're looking at open. */
	hPrintf("<A HREF=\"%s?db=%s", hgTracksName(), database);
	hPrintf("&position=%s", posBuf);
	ensureVisibility(database, table, curTrack);
	if (table2 != NULL)
            {
            struct trackDb *tdb2 = findTrack(table2, fullTrackList);
            ensureVisibility(database, table2, tdb2);
            }
	hPrintf("\" TARGET=_blank>");
	name = bed->name;
	if (bed->name == NULL)
	    name = posBuf;
	if (sameString(name, posBuf))
	    hPrintf("%s", posBuf);
	else
	    {
	    char *tmp = htmlEncode(name);
	    hPrintf("%s at %s", tmp, posBuf);
	    freeMem(tmp);
	    }
	hPrintf("</A><BR>\n");
	++count;
	}
    lmCleanup(&lm);
    }
if (count == 0)
    explainWhyNoResults(stdout);

htmlClose();
}

/* Remove any meta data variables from the cart. (Copied from above!) */
void removeMetaData()
{
cartRemove(cart, "hgta_metaStatus");
cartRemove(cart, "hgta_metaVersion");
cartRemove(cart, "hgta_metaDatabases");
cartRemove(cart, "hgta_metaTables");
}

void doMetaData(struct sqlConnection *conn)
/* Get meta data for a database. */
{
cartWriteHeaderAndCont(cart, NULL, "text/plain");
char query[1024];
sqlSafef(query, sizeof query, "%s", "");
if (cartVarExists(cart, hgtaMetaStatus))
    {
    printf("Table status for database %s\n", database);
    sqlSafef(query, sizeof query, "SHOW TABLE STATUS");
    }
else if (cartVarExists(cart, hgtaMetaVersion))
    {
    sqlSafef(query, sizeof query, "SELECT @@VERSION");
    }
else if (cartVarExists(cart, hgtaMetaDatabases))
    {
    sqlSafef(query, sizeof query, "SHOW DATABASES");
    }
else if (cartVarExists(cart, hgtaMetaTables))
    {
    sqlSafef(query, sizeof query, "SHOW TABLES");
    }
struct sqlResult *sr;
char **row;
char *sep="";
int c = 0;
int numCols = 0;
sr = sqlGetResult(conn, query);
numCols = sqlCountColumns(sr);
char *field;
while ((field = sqlFieldName(sr)) != NULL)
    printf("%s \t", field);
printf("\n");
while ((row = sqlNextRow(sr)) != NULL)
    {
    sep="";
    for (c=0;c<numCols;++c)
	{
	printf("%s%s",sep,row[c]);
	sep = "\t";
	}
    fprintf(stdout, "\n");
    }
sqlFreeResult(&sr);
removeMetaData();
}

void dispatch();

void doTopSubmit(struct sqlConnection *conn)
/* Respond to submit button on top level page.
 * This basically just dispatches based on output type. */
{
char *output = cartString(cart, hgtaOutputType);
char *trackName = NULL;
char *table = cartString(cart, hgtaTable);
struct trackDb *track = NULL;

if (!sameString(curGroup->name, "allTables"))
    {
    trackName = undupedTrackName(cart, hgtaTrack);
    track = mustFindTrack(trackName, fullTrackList);
    }
else
    {
    struct trackDb *cTdb = NULL;
    track = hTrackDbForTrack(database, table);
    cTdb = hCompositeTrackDbForSubtrack(database, track);
    if (cTdb)
	track = cTdb;
    }
checkNoGenomeDisabled(database, table);
checkNoQuickLift(track);
if (track != NULL)
    {
    if (sameString(track->table, "gvPos") &&
	!cartVarExists(cart, "gvDisclaimer"))
	{
	/* display disclaimer and add flag to cart, program exits from here */
	htmlStart("Table Browser");
	gvDisclaimer();
	}
    else if (sameString(track->table, "gvPos") &&
	     sameString(cartString(cart, "gvDisclaimer"), "Disagree"))
	{
	cartRemove(cart, "gvDisclaimer");
	cartRemove(cart, hgtaDoTopSubmit);
	cartSetString(cart, hgtaDoMainPage, "return to table browser");
	dispatch();
	return;
	}
    }
if (doGenomeSpace())
    {
    if (!checkGsReady())
	return;
    }
if (doGreat())
    verifyGreatFormat(output);
if (doGalaxy())
    verifyGalaxyFormat(output);
if (sameString(output, outPrimaryTable))
    {
    if (doGalaxy() && !cgiOptionalString(hgtaDoGalaxyQuery))
        sendParamsToGalaxy(hgtaDoTopSubmit, "get output");
    else
        doOutPrimaryTable(table, conn);
    }
else if (sameString(output, outSelectedFields))
    doOutSelectedFields(table, conn);
else if (sameString(output, outSequence))
    doOutSequence(conn);
else if (sameString(output, outMicroarrayNames))
    doOutMicroarrayNames(track);
else if (sameString(output, outBed))
    doOutBed(table, conn);
else if (sameString(output, outCustomTrack))
    doOutCustomTrack(table, conn);
else if (sameString(output, outPalOptions))
    doOutPalOptions( conn);
else if (sameString(output, outGff))
    {
    if (doGalaxy() && !cgiOptionalString(hgtaDoGalaxyQuery))
        sendParamsToGalaxy(hgtaDoTopSubmit, "get output");
    else
        doOutGff(table, conn, TRUE);
    }
else if (sameString(output, outHyperlinks))
    {
    if (doGalaxy() && !cgiOptionalString(hgtaDoGalaxyQuery))
	{
        // sendParamsToGalaxy(hgtaDoTopSubmit, "get output");  not supported anymore
	}
    else
        doOutHyperlinks(table, conn);
    }
else if (sameString(output, outWigData))
    {
    if (doGalaxy() && !cgiOptionalString(hgtaDoGalaxyQuery))
        sendParamsToGalaxy(hgtaDoTopSubmit, "get output");
    else
        doOutWigData(track, table, conn);
    }
else if (sameString(output, outWigBed))
    {
    if (doGalaxy() && !cgiOptionalString(hgtaDoGalaxyQuery))
        sendParamsToGalaxy(hgtaDoTopSubmit, "get output");
    else if (doGreat() && !cgiOptionalString(hgtaDoGreatQuery))
        doGreatTopLevel();
    else
        doOutWigBed(track, table, conn);
    }
else if (sameString(output, outMaf))
    {
    if (doGalaxy() && !cgiOptionalString(hgtaDoGalaxyQuery))
        sendParamsToGalaxy(hgtaDoTopSubmit, "get output");
    else if (isHalTable(table))
        doHalMaf(track, table, conn);
    else
        doOutMaf(track, table, conn);
    }
else if (sameString(output, outChromGraphData))
    {
    if (doGalaxy() && !cgiOptionalString(hgtaDoGalaxyQuery))
        sendParamsToGalaxy(hgtaDoTopSubmit, "get output");
    else
        doOutChromGraphDataCt(track, table);
    }
else
    errAbort("Don't know how to handle %s output yet", output);
}

static boolean myVariantsTableIsMine(char *table)
/* TRUE if table, a My Annotations track or table name, bare or as db.table, is
 * one of the custom tracks this user has: their own project, or a project
 * shared with them. */
{
char *bare = strrchr(table, '.');
bare = (bare != NULL) ? bare + 1 : table;
struct customTrack *ct;
for (ct = getCustomTracks(); ct != NULL; ct = ct->next)
    {
    if (ct->tdb == NULL || !isMyVariantsType(ct->tdb->type))
        continue;
    char *ctBare = (ct->dbTableName != NULL) ? strrchr(ct->dbTableName, '.') : NULL;
    ctBare = (ctBare != NULL) ? ctBare + 1 : ct->dbTableName;
    if (sameOk(ct->tdb->track, table) || sameOk(ct->tdb->track, bare)
        || sameOk(ct->dbTableName, table) || sameOk(ctBare, bare))
        return TRUE;
    }
return FALSE;
}

static boolean ctTableIsMine(char *db, char *table)
/* TRUE if table in db is the database table of one of this user's custom tracks.  That
 * name is a bare table in customTrash, or "db.table" once a saved session has moved the
 * table to a sessionDataDbPrefix database. */
{
char dbTable[512];
safef(dbTable, sizeof(dbTable), "%s.%s", db, table);
struct customTrack *ct;
for (ct = getCustomTracks(); ct != NULL; ct = ct->next)
    if (sameOk(ct->dbTableName, table) || sameOk(ct->dbTableName, dbTable))
        return TRUE;
return FALSE;
}

static boolean isSessionDataDb(char *db)
/* TRUE if db is one of the databases saved sessions move custom track tables to. */
{
char *prefix = cfgOption("sessionDataDbPrefix");
return isNotEmpty(prefix) && startsWith(prefix, db);
}

boolean isCartDatabase(char *db)
/* Return TRUE if db is the cart's database.  The schema pages name a hub assembly without
 * its hub_N_ prefix.  That short name counts only if it is not also the name of a MySQL
 * database other than an assembly, since a hub may call its genome anything. */
{
if (isEmpty(db))
    return FALSE;
if (sameString(db, database))
    return TRUE;
return trackHubDatabase(database) && sameString(db, trackHubSkipHubName(database))
       && (!dbNameExists(db) || hDbExists(db));
}

boolean dbIsAllowed(char *db, char *table)
/* Return TRUE if the Table Browser may read table in db.  That is any table of the cart's
 * assembly, of another assembly, of a database that all.joiner links to, of an older
 * knownGene archive or of ultra; the user's own custom track and My Annotations tables;
 * and the wiki track's table, which is in the central database. */
{
if (isEmpty(db))
    return FALSE;
if (isCartDatabase(db))
    return TRUE;
if (trackHubDatabase(db) || hDbExists(db))
    return TRUE;
if (allJoiner != NULL && hashLookup(allJoiner->databasesChecked, db) != NULL)
    return TRUE;
// older knownGene archives, and the database the All Tables menu offers on some mirrors
if (startsWith("knownGeneV", db) || sameString(db, "ultra"))
    return TRUE;
if (isEmpty(table))
    return FALSE;
if (isMyVariantsTrack(table) && (sameString(db, CUSTOM_TRASH) || isSessionDataDb(db)))
    return myVariantsTableIsMine(table);
if (sameString(db, CUSTOM_TRASH) || isSessionDataDb(db))
    return ctTableIsMine(db, table);
char *wikiDb = wikiDbName();
return wikiDb != NULL && sameString(db, wikiDb) && sameWord(table, WIKI_TRACK_TABLE);
}

static boolean dottedNameIsDenied(char *dbTable)
/* Return TRUE if dbTable starts with "name." and name is a database the Table Browser may
 * not read, if a second database name follows, or if the name before a dot is empty.  A dot
 * followed by a digit is an assembly accession version (chainLiftOverGCA_018466835.2), not a
 * database.  A prefix MySQL does not know is refused too, since a failed connection looks the
 * same. */
{
char *name = dbTable;
for (;;)
    {
    char *dot = strchr(name, '.');
    if (dot == NULL || isHubTrack(name) || isCustomTrack(name))
        return FALSE;
    if (dot == name)
        return TRUE;
    char *rest = dot + 1;
    char *prefix = cloneStringZ(name, dot - name);
    boolean denied = !dbIsAllowed(prefix, rest)
                     && (dbNameExists(prefix) || !isdigit((unsigned char)rest[0]));
    freeMem(prefix);
    if (denied || tableHasDbPrefix(rest))
        return TRUE;
    name = rest;
    }
}

boolean dbTableIsDenied(char *db, char *table)
/* Return TRUE if the Table Browser may not read table, which may start with "db.", in db. */
{
return dottedNameIsDenied(table) || (!tableHasDbPrefix(table) && !dbIsAllowed(db, table));
}

boolean tableIsDenied(char *db, char *table)
/* Return TRUE if table in db, or in the database named by a "db." prefix of table,
 * may not be used in the Table Browser. */
{
if (isEmpty(table) || isCustomTrack(table))
    return FALSE;
if (isEmpty(db))
    db = database;
/* A My Annotations table holds one user's own data, and its name can reach other
 * people, so it is readable only through the custom tracks the user has. */
char *bareTable = strrchr(table, '.');
if (isMyVariantsTrack((bareTable != NULL) ? bareTable + 1 : table))
    return !myVariantsTableIsMine(table);
char *dot = strchr(table, '.');
char *prefix = NULL;
if (dot != NULL && !isHubTrack(table))
    {
    if (dottedNameIsDenied(table))
        return TRUE;
    // the "db." prefix names the database whatever the cart's database is, a hub included
    prefix = cloneStringZ(table, dot - table);
    if (hDbExists(prefix))
        {
        db = prefix;
        table = dot + 1;
        }
    }
boolean denied = !dbIsAllowed(db, table) || cartTrackDbIsAccessDenied(db, table) ||
                 cartTrackDbIsAccessDenied(db, unsplitTableName(table));
freeMem(prefix);
return denied;
}

static boolean prefixedTableIsDenied(char *varName, char *prefix)
/* Return TRUE if a cart variable whose name starts with prefix names a table that may not
 * be used in the Table Browser.  The rest of the name is split as the code that reads it
 * splits it: <db>.<table> for a linked table, where the table runs to the end,
 * <db>.<table>.<field>.<type> for a filter, and <db>.<table>.<field> for a field checkbox,
 * where the table runs to the last dot and so may itself start with "db.". */
{
char *dbTableField = varName + strlen(prefix);
char *db = NULL, *table = NULL;
if (endsWith(prefix, "check."))
    {
    struct joinerDtf *dtf = joinerDtfFromDottedTripleMaybe(dbTableField);
    if (dtf == NULL)
        return FALSE;
    db = cloneString(dtf->database);
    table = cloneString(dtf->table);
    joinerDtfFree(&dtf);
    }
else
    {
    db = cloneString(dbTableField);
    table = strchr(db, '.');
    if (table == NULL)
        {
        freeMem(db);
        return FALSE;
        }
    *table++ = 0;
    if (!endsWith(prefix, "linked."))
        {
        char *end = strchr(table, '.');
        if (end != NULL)
            *end = 0;
        }
    table = cloneString(table);
    }
// a "db." at the start of the table is checked even when the database part is not a database
boolean denied = dottedNameIsDenied(table)
              || (dbNameExists(db) && !dbIsAllowed(db, table))
              || (hDbExists(db) && tableIsDenied(db, table));
freeMem(db);
freeMem(table);
return denied;
}

static char *selectedDb()
/* Return the database of the table picked on the filter and other pages, hgta_database,
 * or the current database if hgta_database is not set or names a database that does not
 * exist here, e.g. one left in the cart from a hub assembly. */
{
char *selDb = cartUsualString(cart, hgtaDatabase, database);
if (differentString(selDb, database) && !trackHubDatabase(selDb) && !hDbExists(selDb))
    return database;
return selDb;
}

static boolean tableVarIsDenied(char *var)
/* Return TRUE if the table named by cart variable var may not be used in the Table Browser. */
{
char *table = cartOptionalString(cart, var);
return tableIsDenied(database, table) || tableIsDenied(selectedDb(), table);
}

static void dropDeniedMenuChoices()
/* A table that may not be used can be left in the cart by an older session, as the choice
 * in the intersection or correlation menu, or as a ticked box on the selected fields page.
 * Those only remember what the menu or box showed, so remove them rather than refuse every
 * page.  The intersection and correlation pages that read the menu choice still refuse it. */
{
char *menuVars[] = {hgtaNextIntersectTable, hgtaNextInvertTable, hgtaNextInvertTable2,
                    hgtaNextCorrelateTable};
boolean readsMenu = cartVarExists(cart, hgtaDoIntersectSubmit) ||
                    cartVarExists(cart, hgtaDoIntersectMore) ||
                    cartVarExists(cart, hgtaDoCorrelateSubmit) ||
                    cartVarExists(cart, hgtaDoCorrelateMore);
int i;
for (i = 0; i < ArraySize(menuVars); i++)
    {
    if (!tableVarIsDenied(menuVars[i]))
        continue;
    if (readsMenu)
        errAbort("Sorry, the table %s is not available in the Table Browser.",
                 cartString(cart, menuVars[i]));
    cartRemove(cart, menuVars[i]);
    }
/* The value and range links set hgta_histoTable.  Only those two pages read it, and they
 * check the table themselves, so on any other page a refused one is only removed. */
if (!cartVarExists(cart, hgtaDoValueHistogram) && !cartVarExists(cart, hgtaDoValueRange)
    && tableVarIsDenied(hgtaHistoTable))
    cartRemove(cart, hgtaHistoTable);
// selected fields name their tables in the variable name: <prefix><db>.<table>.<field>
char *prefixes[] = {hgtaFieldSelectPrefix "check.", hgtaFieldSelectPrefix "linked.",
                    hgtaFilterPrefix "linked."};
for (i = 0; i < ArraySize(prefixes); i++)
    {
    struct hashEl *var, *varList = cartFindPrefix(cart, prefixes[i]);
    for (var = varList; var != NULL; var = var->next)
        if (prefixedTableIsDenied(var->name, prefixes[i]))
            cartRemove(cart, var->name);
    hashElFreeList(&varList);
    }
}

static void checkTableAccess()
/* errAbort if any table that this request reads may not be used in the Table Browser. */
{
char *tableVars[] = {hgtaTable, hgtaHistoTable, hgtaIdentifierTable, hgtaFieldSelectTable,
                     hgtaMafTable};
// set up on the intersection, correlation and filter pages, removed by their clear buttons
char *setupVars[] = {hgtaFilterTable, hgtaIntersectTable, hgtaInvertTable, hgtaInvertTable2,
                     hgtaCorrelateTable};
int i;
for (i = 0; i < ArraySize(tableVars); i++)
    if (tableVarIsDenied(tableVars[i]))
        errAbort("Sorry, the table %s is not available in the Table Browser.",
                 cartString(cart, tableVars[i]));
for (i = 0; i < ArraySize(setupVars); i++)
    if (tableVarIsDenied(setupVars[i]))
        errAbort("Sorry, the table %s is not available in the Table Browser. To remove it from "
                 "your intersection, correlation or filter, use the clear button on the main "
                 "Table Browser page.", cartString(cart, setupVars[i]));
if (curTable != NULL && tableIsDenied(database, curTable))
    errAbort("Sorry, the table %s is not available in the Table Browser.", curTable);
char *schemaTable = cartOptionalString(cart, hgtaDoSchemaTable);
if (tableIsDenied(cartUsualString(cart, hgtaDoSchemaDb, database), schemaTable))
    errAbort("Sorry, the table %s is not available in the Table Browser.", schemaTable);
// filters name their tables in the variable name: <prefix><db>.<table>.<field>
struct hashEl *var, *varList = cartFindPrefix(cart, hgtaFilterVarPrefix);
for (var = varList; var != NULL; var = var->next)
    if (prefixedTableIsDenied(var->name, hgtaFilterVarPrefix))
        errAbort("Sorry, a table in %s is not available in the Table Browser. To remove it "
                 "from your filter, use the clear button on the main Table Browser page.",
                 var->name);
hashElFreeList(&varList);
}

static boolean isTableAccessFree()
/* Return TRUE if this request only shows the main page, which may name a restricted table
 * but does not read from it, or only clears an intersection, correlation or filter and then
 * shows the main page. */
{
char *freeDoVars[] = {hgtaDoMainPage, hgtaDoClearIntersect, hgtaDoClearCorrelate,
                      hgtaDoClearFilter};
struct hashEl *var, *varList = cartFindPrefix(cart, "hgta_do");
boolean isFree = TRUE;
for (var = varList; var != NULL; var = var->next)
    if (stringArrayIx(var->name, freeDoVars, ArraySize(freeDoVars)) < 0)
        isFree = FALSE;
hashElFreeList(&varList);
return isFree;
}

void dispatch()
/* Scan for 'do' variables and dispatch to appropriate page-generator.
 * By default head to the main page. */
{
dropDeniedMenuChoices();
if (!isTableAccessFree())
    checkTableAccess();
struct hashEl *varList;
struct sqlConnection *conn = NULL;
if (!trackHubDatabase(database))
    conn = curTrack ? hAllocConnTrack(database, curTrack) : hAllocConn(database);
pushWarnHandler(earlyAbortHandler);
if (cartVarExists(cart, hgtaDoTest))
    doTest();
else if (cartVarExists(cart, hgtaDoMainPage))
    doMainPage(conn);
else if (cartVarExists(cart, hgtaDoSchema))
    doSchema(conn);
else if (cartVarExists(cart, hgtaDoCurl))
    doCurlCommand(conn, hgtaDoTopSubmit);
else if ((varList = cartFindPrefix(cart, hgtaDoCurlPrefix)) != NULL)
    doCurlCommand(conn, varList->name + strlen(hgtaDoCurlPrefix));
else if (cartVarExists(cart, hgtaDoTopSubmit))
    doTopSubmit(conn);
else if (cartVarExists(cart, hgtaDoSummaryStats))
    doSummaryStats(conn);
else if (cartVarExists(cart, hgtaDoIntersectPage))
    doIntersectPage(conn);
else if (cartVarExists(cart, hgtaDoPalOut))
    doGenePredPal(conn);
else if (cartVarExists(cart, hgtaDoPal))
    doOutPalOptions( conn);
else if (cartVarExists(cart, hgtaDoClearIntersect))
    doClearIntersect(conn);
else if (cartVarExists(cart, hgtaDoIntersectMore))
    doIntersectMore(conn);
else if (cartVarExists(cart, hgtaDoIntersectSubmit))
    doIntersectSubmit(conn);
else if (cartVarExists(cart, hgtaDoCorrelatePage))
    doCorrelatePage(conn);
else if (cartVarExists(cart, hgtaDoClearCorrelate))
    doClearCorrelate(conn);
else if (cartVarExists(cart, hgtaDoClearContinueCorrelate))
    doClearContinueCorrelate(conn);
else if (cartVarExists(cart, hgtaDoCorrelateMore))
    doCorrelateMore(conn);
else if (cartVarExists(cart, hgtaDoCorrelateSubmit))
    doCorrelateSubmit(conn);
else if (cartVarExists(cart, hgtaDoPasteIdentifiers))
    doPasteIdentifiers(conn);
else if (cartVarExists(cart, hgtaDoClearPasteIdentifierText))
    doClearPasteIdentifierText(conn);
/* Respond to clear within paste identifier page. */
else if (cartVarExists(cart, hgtaDoPastedIdentifiers))
    doPastedIdentifiers(conn);
else if (cartVarExists(cart, hgtaDoUploadIdentifiers))
    doUploadIdentifiers(conn);
else if (cartVarExists(cart, hgtaDoClearIdentifiers))
    doClearIdentifiers(conn);
else if (cartVarExists(cart, hgtaDoFilterPage))
    doFilterPage(conn);
else if (cartVarExists(cart, hgtaDoFilterMore))
    doFilterMore(conn);
else if (cartVarExists(cart, hgtaDoFilterSubmit))
    doFilterSubmit(conn);
else if (cartVarExists(cart, hgtaDoClearFilter))
     doClearFilter(conn);
else if (cartVarExists(cart, hgtaDoSchemaTable))
    {
    doTableSchema( cartString(cart, hgtaDoSchemaDb),
    	cartString(cart, hgtaDoSchemaTable), conn);
    }
else if (cartVarExists(cart, hgtaDoValueHistogram))
    doValueHistogram(cartString(cart, hgtaDoValueHistogram));
else if (cartVarExists(cart, hgtaDoValueRange))
    doValueRange(cartString(cart, hgtaDoValueRange));
else if (cartVarExists(cart, hgtaDoSelectFieldsMore))
    doSelectFieldsMore();
else if (cartVarExists(cart, hgtaDoPrintSelectedFields))
    doPrintSelectedFields();
else if (cartVarExists(cart, hgtaDoGalaxySelectedFields))
    sendParamsToGalaxy(hgtaDoPrintSelectedFields, "get output");
else if ((varList = cartFindPrefix(cart, hgtaDoClearAllFieldPrefix)) != NULL)
    doClearAllField(varList->name + strlen(hgtaDoClearAllFieldPrefix));
else if ((varList = cartFindPrefix(cart, hgtaDoSetAllFieldPrefix)) != NULL)
    doSetAllField(varList->name + strlen(hgtaDoSetAllFieldPrefix));
else if (cartVarExists(cart, hgtaDoGenePredSequence))
    doGenePredSequence(conn);
else if (cartVarExists(cart, hgtaDoGenomicDna))
    if (doGalaxy() && !cgiOptionalString(hgtaDoGalaxyQuery))
        sendParamsToGalaxy(hgtaDoGenomicDna, "submit");
    else
        doGenomicDna(conn);
else if (cartVarExists(cart, hgtaDoGetBed) || cartUsualBoolean(cart, hgtaDoGreatOutput, FALSE))
    doGetBed(conn);
else if (cartVarExists(cart, hgtaDoGetCustomTrackTb))
    doGetCustomTrackTb(conn);
else if (cartVarExists(cart, hgtaDoGetCustomTrackGb))
    doGetCustomTrackGb(conn);
else if (cartVarExists(cart, hgtaDoGetCustomTrackFile))
    doGetCustomTrackFile(conn);
else if (cartVarExists(cart, hgtaDoRemoveCustomTrack))
    doRemoveCustomTrack(conn);
else if (cartVarExists(cart, hgtaDoClearSubtrackMerge))
    doClearSubtrackMerge(conn);
/* Hack but I don't know what else to do now: hCompositeUi makes a hidden
 * var for hgtaDoSubtrackMergePage, so that javascript can submit and it will
 * look like that button was pressed.  However when the real submit button is
 * pressed, it will look like both were pressed... so check the real submit
 * button first (and check doMainPage before this too, for "cancel"!): */
else if (cartVarExists(cart, hgtaDoSubtrackMergeSubmit))
    doSubtrackMergeSubmit(conn);
else if (cartVarExists(cart, hgtaDoSubtrackMergePage))
    doSubtrackMergePage(conn);
else if (cartVarExists(cart, hgtaDoSetUserRegions))
    doSetUserRegions(conn);
else if (cartVarExists(cart, hgtaDoSubmitUserRegions))
    doSubmitUserRegions(conn);
else if (cartVarExists(cart, hgtaDoClearSetUserRegionsText))
    doClearSetUserRegionsText(conn);
else if (cartVarExists(cart, hgtaDoClearUserRegions))
    doClearUserRegions(conn);
else if (cartVarExists(cart, hgtaDoMetaData))
    doMetaData(conn);
else if (cartVarExists(cart, hgtaDoGsLogin))
    {
    doGsLogin(conn);
    dispatch();
    }
else	/* Default - put up initial page. */
    doMainPage(conn);
cartRemovePrefix(cart, hgtaDo);
hFreeConn(&conn);
}

// noCookie: the curl commands send it, see tableBrowserCaptchaSkip() in hg/lib/cart.c
char *excludeVars[] = {"Submit", "submit", "noCookie", NULL};

static void rAddTablesToHash(struct trackDb *tdbList, struct hash *hash)
/* Add tracks in list to hash, keyed by tdb->table.  The decorations of a decorated track
 * are added as a bigBed track of their own, see decoratorTableTdb. */
{
struct trackDb *tdb;
for (tdb = tdbList; tdb != NULL; tdb = tdb->next)
    {
    hashAdd(hash, tdb->table, tdb);
    if (tdb->subtracks)
        rAddTablesToHash(tdb->subtracks, hash);
    else
        {
        struct trackDb *decTdb = decoratorTableTdb(tdb);
        if (decTdb != NULL && !hashLookup(hash, decTdb->table))
            hashAdd(hash, decTdb->table, decTdb);
        }
    }
}

static boolean isTrackNamed(struct trackDb *tdb, char *name)
/* Is tdb the track called name?  On a curated hub assembly such as hs1 the description pages
 * name the track without the hub_<id>_ prefix the CGIs use, so accept that too. */
{
return sameString(tdb->track, name) || sameString(trackHubSkipHubName(tdb->track), name);
}

static struct trackDb *findLinkedTrack(char *name)
/* Find the Table Browser track a link's hgta_track names, or NULL.  A container that is not
 * listed itself (a superTrack) gives its first listed child. */
{
struct trackDb *tdb, *anc;
for (tdb = fullTrackList; tdb != NULL; tdb = tdb->next)
    if (isTrackNamed(tdb, name))
        return tdb;
for (tdb = fullTrackList; tdb != NULL; tdb = tdb->next)
    for (anc = tdb->parent; anc != NULL; anc = anc->parent)
        if (isTrackNamed(anc, name))
            return tdb;
return NULL;
}

void initGroupsTracksTables()
/* Get list of groups that actually have something in them, prepare hashes
 * containing all tracks and all tables. Set global variables that correspond
 * to the group, track, and table specified in the cart. */
{
// with searchable dropdowns, restricted tracks are listed and get a note when selected
cartTrackDbShowDenied(searchableDropdowns());
cartTrackDbInit(cart, &fullTrackList, &fullGroupList, TRUE);
fullTableToTdbHash = hashNew(0);
rAddTablesToHash(fullTrackList, fullTableToTdbHash);
curTrack = findSelectedTrack(fullTrackList, NULL, hgtaTrack);

// A link that names a track but no group (e.g. hgta_track=$track on a track description page)
// opens the track's own group, so the link does not need to know which group that is.
if (cgiVarExists(hgtaTrack) && !cgiVarExists(hgtaGroup))
    {
    char *linkName = undupedTrackName(cart, hgtaTrack);
    struct trackDb *linkTrack = findTrack(linkName, fullTrackList);
    if (linkTrack == NULL)
        {
        linkTrack = findLinkedTrack(linkName);
        if (linkTrack != NULL)
            {
            cartSetString(cart, hgtaTrack, linkTrack->track);
            curTrack = linkTrack;
            }
        }
    if (linkTrack != NULL && linkTrack->grp != NULL && findGroup(fullGroupList, linkTrack->grp))
        cartSetString(cart, hgtaGroup, linkTrack->grp);
    }

// if there isn't a current track, then use the default group
if (curTrack != NULL)
    curGroup = findSelectedGroup(fullGroupList, hgtaGroup);
else
    curGroup = fullGroupList;
if (sameString(curGroup->name, "allTables"))
    curTrack = NULL;
curTable    = findSelectedTable(curTrack, hgtaTable);
if (curTrack == NULL)
    {
    struct trackDb *tdb  = hTrackDbForTrack(database, curTable);
    struct trackDb *cTdb = hCompositeTrackDbForSubtrack(database, tdb);
    if (cTdb)
        curTrack = cTdb;
    else
        curTrack = tdb;
    }
}


void hgTables()
/* hgTables - Get table data associated with tracks and intersect tracks.
 * Here we set up cart and some global variables, dispatch the command,
 * and put away the cart when it is done. */
{

char *clade = NULL;

oldVars = hashNew(10);

char *checkDb = cgiOptionalString("db");
char *checkGenome = cgiOptionalString("org");

if (checkGenome && differentString(checkGenome, "0") && checkDb && sameString(checkDb, "0"))
    {
    char *newDb = hDefaultDbForGenome(checkGenome);
    if (newDb)
        cgiChangeVar("db", newDb);
    }

/* Sometimes we output HTML and sometimes plain text; let each outputter
 * take care of headers instead of using a fixed cart*Shell(). */
cart = cartAndCookieNoContent(hUserCookie(), excludeVars, oldVars);

// Try to deal with virt chrom position used by hgTracks.
if (startsWith(    MULTI_REGION_CHROM, cartUsualString(cart, "position", ""))
 || startsWith(OLD_MULTI_REGION_CHROM, cartUsualString(cart, "position", "")))
    cartSetString(cart, "position", cartUsualString(cart, "nonVirtPosition", ""));

/* Set up global variables. */
allJoiner = joinerRead("all.joiner");
getDbGenomeClade(cart, &database, &genome, &clade, oldVars);
chromAliasSetup(database);
freezeName = hFreezeFromDb(database);

initGenbankTableNames(database);

int timeout = cartUsualInt(cart, "udcTimeout", 300);
if (udcCacheTimeout() < timeout)
    udcSetCacheTimeout(timeout);
knetUdcInstall();

char *backgroundStatus = cartUsualString(cart, "backgroundStatus", NULL);
if (backgroundStatus)
    {
    getBackgroundStatus(backgroundStatus);
    exit(0);
    }

char *backgroundExec = cgiUsualString("backgroundExec", NULL);
if (sameOk(backgroundExec,"gsSendToDM"))
    {
    gsSendToDM();
    exit(0);
    }

/* Init track and group lists and figure out what page to put up. */
initGroupsTracksTables();

/* A searchable table dropdown asks for the tables matching what the user typed.
 * Answer with JSON and do not save the cart: nothing in it changed. */
if (searchableDropdowns() && cartVarExists(cart, hgtaDoTableList))
    {
    doTableListJson();
    return;
    }

struct dyString *dyWarn = dyStringNew(0);
boolean noShort = (cartOptionalString(cart, "noShort") != NULL); // is this the second page of results
char *range = cleanPastedPosition(cloneString(cartUsualString(cart, hgtaRange, "")));
/* Schema pages do not use the position, so do not let a position search, e.g. for
 * "default" left in the cart by a position=default URL, turn them into a search results page. */
boolean isSchemaPage = cartVarExists(cart, hgtaDoSchema) || cartVarExists(cart, hgtaDoSchemaTable);
struct hgPositions *hgp = NULL;
if (!isSchemaPage)
    hgp = lookupPosition(dyWarn);
if (isSchemaPage || (hgp->singlePos && isEmpty(dyWarn->string) && !noShort))
    {
    if (cartUsualBoolean(cart, hgtaDoGreatOutput, FALSE))
	doGetGreatOutput(dispatch);
    else
	dispatch();
    }
else
    {
    cartWebStartHeader(cart, database, "Table Browser");
    if (isNotEmpty(dyWarn->string))
        {
        if (noShort) // we're on the second page of results
            hgp->posCount = 0;  // hgFindSearch gives us a bogus hgp if the warn string is set
        else
            warn("%s", dyWarn->string);
        }
    if ((hgp->posCount > 1) || noShort) // if we're on the second page we want to put out HTML even if there are no results.
        {
        hgPositionsHtml(database, hgp, hgTablesName(), cart);
        cartSetString(cart, hgtaRange, range); // we need to reset the position because lookupPosition above trashes it
        }
    else
        {
        struct sqlConnection *conn = NULL;
        if (!trackHubDatabase(database))
            conn = curTrack ? hAllocConnTrack(database, curTrack) : hAllocConn(database);
        mainPageAfterOpen(conn);
        hFreeConn(&conn);
        }
    cartWebEnd();
    }

textOutClose(&compressPipeline, &saveStdout);

if (doGenomeSpace())
    {
    if (gsTemp)
	{
	cartSetString(cart, "gsTemp", gsTemp);
	char *workUrl = NULL;
	startBackgroundWork("./hgTables backgroundExec=gsSendToDM", &workUrl);

	htmlOpen("Uploading Output to GenomeSpace");

	jsInlineF(
	    "setTimeout(function(){location = 'hgTables?backgroundStatus=%s';},2000);\n", // was 10000?
	    cgiEncode(workUrl));
	htmlClose();
	fflush(stdout);

	gsTemp = NULL;
	}	
    }


/* Save variables. */
cartCheckout(&cart);
}

int main(int argc, char *argv[])
/* Process command line. */
{

long enteredMainTime = clock1000();
issueBotWarning = earlyBotCheck(enteredMainTime, "hgTables", 0.0, 0, 0, "html");

pushCarefulMemHandler(LIMIT_2or6GB);
htmlPushEarlyHandlers(); /* Make errors legible during initialization. */
cgiSpoof(&argc, argv);

hgTables();

cgiExitTime("hgTables", enteredMainTime);

return 0;
}
