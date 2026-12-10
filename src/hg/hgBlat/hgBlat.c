/* hgBlat - CGI-script to manage fast human genome sequence searching.
 *
 * NOTE: The hubApi /blat endpoint (src/hg/hubApi/blat.c) derives its
 * alignment logic (server lookup, sequence filtering, gfAlign* calls,
 * temp-file round-trip) from this file.  If you fix a bug or change
 * behaviour here, check whether hubApi/blat.c needs the same fix. */

/* Copyright (C) 2014 The Regents of the University of California 
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */
#include <pthread.h>
#include "common.h"
#include "errAbort.h"
#include "hCommon.h"
#include "jksql.h"
#include "portable.h"
#include "linefile.h"
#include "dnautil.h"
#include "fa.h"
#include "psl.h"
#include "genoFind.h"
#include "cheapcgi.h"
#include "htmshell.h"
#include "hdb.h"
#include "hui.h"
#include "cart.h"
#include "dbDb.h"
#include "blatServers.h"
#include "web.h"
#include "hash.h"
#include "botDelay.h"
#include "trashDir.h"
#include "customTrack.h"
#include "trackHub.h"
#include "hgConfig.h"
#include "errCatch.h"
#include "portable.h"
#include "portable.h"
#include "dystring.h"
#include "chromInfo.h"
#include "net.h"
#include "fuzzyFind.h"
#include "chromAlias.h"
#include "subText.h"
#include "jsHelper.h"
#include "obscure.h"
#include "jsonWrite.h"
#include "bigBed.h"
#include "bigPsl.h"
#include "blatShare.h"
#include "perfTimer.h"
#include "hubConnect.h"

struct cart *cart;	/* The user's ui state. */
struct hash *oldVars = NULL;
struct perfTimer *hgBlatTiming = NULL;	/* Non-NULL when &measureTiming is set; times the request
					 * and is emitted as hgBlatData.timing for the JS dialog. */
boolean orgChange = FALSE;
boolean dbChange = FALSE;
boolean allGenomes = FALSE;
boolean allResults = FALSE;
boolean autoRearr = FALSE;
static long enteredMainTime = 0;


boolean autoBigPsl = TRUE;  // hg.conf autoBlatBigPsl=off turns it off

/* for earlyBotCheck() function at the beginning of main() */
#define delayFraction   0.5    /* standard penalty is 1.0 for most CGIs; this one is 0.5 */

/* Per-sequence query size limits, enforced below and shown by the new form's character counter
 * (emitted into hgBlatFormData so the C and JS numbers cannot drift apart).  The total limit for
 * a multi-sequence submission is 2.5x the per-sequence limit. */
#define maxSingleSizeDna 75000
#define maxSingleSizeTx  10000    /* protein and translated queries */

static boolean issueBotWarning = FALSE;

struct gfResult
/* Detailed gfServer results, this is a span of several nearby tiles, minimum 2 for dna. */
    {
    struct gfResult *next;
    /* have to multiply translated coordinates by 3 */
    int qStart;    /* Query Start Coordinate */  
    int qEnd;      /* Query End Coordinate */
    char *chrom;   /* Target Chrom Name */
    int tStart;    /* Target Start Coordinate */  
    int tEnd;      /* Target End Coordinate */
    int numHits;   /* number of tile hits, minimum  2 for dna */ 
    char tStrand;  /* + or - Target Strand used with prot, rnax, dnax */ 
    int tFrame;    /* Target Frame 0,1,2 (mostly ignorable?) used with prot, rnax, dnax */ 
    int qFrame;    /* Query  Frame 0,1,2 (mostly ignorable?) used with rnax, dnax*/ 
   
    char qStrand;  /* + or - Query Strand used with prot, rnax, dnax, 
		      given by caller rather than returned by gfServer. */ 
    };

struct genomeHits
/* Information about hits on a genome assembly */
    {
    struct genomeHits *next;
    char *host;		/* Host. */
    char *port;	        /* Port. */
    char *db;		/* Database name. */
    char *genome;	/* Genome name. */
    int seqNumber;      /* Submission order */
    char *faName;       /* fasta name */
    char *dna;          /* query dna */
    int dnaSize;        /* query dna size */
    char *type;         /* query type = query, protQuery, transQuery */
    char *xType;        /* query type = dna, prot, rnax, dnax */
    boolean queryRC;    /* is the query reverse-complemented */
    boolean complex;    /* is the query complex */
    boolean isProt;     /* is the protein query */
    boolean isDynamic;  /* is a dynamic server */
    char *genomeDataDir; /* dynamic server root-relative directory */
   
    int maxGeneHits;    /* Highest gene hit-count */
    char *maxGeneChrom; /* Target Chrom for gene with max gene hits */
    int maxGeneChromSize; /* Target Chrom Size for only prot, rnax, dnax */
    int maxGeneTStart;  /* Target Start Coordinate for gene with max hits */  
    int maxGeneTEnd;    /* Target End Coordinate for gene with max hits*/
    int maxGeneExons;   /* Number of Exons in gene with max hits */
    char maxGeneStrand[3]; /* + or - or ++ +- -+ -- Strand for gene with max hits */ 
    char maxGeneTStrand;/* + or - TStrand for gene with max hits */ 
    boolean done;       /* Did the job get to finish */
    boolean error;      /* Some error happened */
    char *networkErrMsg;      /* Network layer error message */
    struct dyString *dbg;     /* Output debugging info */
    struct gfResult *gfList;  /* List of gfResult records */
    boolean hide;      /* To not show both strands, suppress the weaker-scoring one */
    };

boolean debuggingGfResults = FALSE; //TRUE;

int gfResultsCmp(const void *va, const void *vb)
/* Compare two gfResults. */
{
const struct gfResult *a = *((struct gfResult **)va);
const struct gfResult *b = *((struct gfResult **)vb);
int result = a->tStrand - b->tStrand;
if (result == 0)
    {
    result = strcmp(a->chrom, b->chrom);
    if (result == 0)
	{
	return (a->tStart - b->tStart);
	}
    else
	return result;
    }
else
    return result;
}

int rcPairsCmp(const void *va, const void *vb)
/* Recombine Reverse-complimented Pairs (to hide the weaker one). */
{
const struct genomeHits *a = *((struct genomeHits **)va);
const struct genomeHits *b = *((struct genomeHits **)vb);
// int result = strcmp(a->faName, b->faName); order by faName alphabetical
int result = a->seqNumber - b->seqNumber;
if (result == 0)
    {
    result = strcmp(a->db, b->db);
    if (result == 0)
	{
	return (a->queryRC - b->queryRC); 
	}
    else
	return result;
    }
else
    return result;
}


int genomeHitsCmp(const void *va, const void *vb)
/* Compare two genomeHits. */
{
const struct genomeHits *a = *((struct genomeHits **)va);
const struct genomeHits *b = *((struct genomeHits **)vb);
// int result = strcmp(a->faName, b->faName); order by faName alphabetical
int result = a->seqNumber - b->seqNumber;
if (result == 0)
    {
    if (a->error && b->error)
	return 0;
    else if (b->error && !a->error)
	return -1;
    else if (!b->error && a->error)
	return 1;
    else
	{
	return (b->maxGeneHits - a->maxGeneHits);
	}
    }
else
    return result;
}

// === parallel code ====

void queryServerFinish(struct genomeHits *gH);   // Forward declaration

static pthread_mutex_t pfdMutex = PTHREAD_MUTEX_INITIALIZER;
static struct genomeHits *pfdList = NULL, *pfdRunning = NULL, *pfdDone = NULL, *pfdNeverStarted = NULL;

static void *remoteParallelLoad(void *x)
/* Each thread loads tracks in parallel until all work is done. */
{
struct genomeHits *pfd = NULL;
boolean allDone = FALSE;
while(1)
    {
    pthread_mutex_lock( &pfdMutex );
    if (!pfdList)
	{
	allDone = TRUE;
	}
    else
	{  // move it from the waiting queue to the running queue
	pfd = slPopHead(&pfdList);
	slAddHead(&pfdRunning, pfd);
        }
    pthread_mutex_unlock( &pfdMutex );
    if (allDone)
	return NULL;

    if (!pfd->networkErrMsg)  // we may have already had a connect error.
	{
	/* protect against errAbort */
	struct errCatch *errCatch = errCatchNew();
	if (errCatchStart(errCatch))
	    {
	    pfd->done = FALSE;

	    // actually do the parallel work
	    queryServerFinish(pfd);

	    pfd->done = TRUE;
	    }
	errCatchEnd(errCatch);
	if (errCatch->gotError)
	    {
	    pfd->networkErrMsg = cloneString(errCatch->message->string);
	    pfd->error = TRUE;
	    pfd->done = TRUE;
	    }
	errCatchFree(&errCatch);
	}

    pthread_mutex_lock( &pfdMutex );
    slRemoveEl(&pfdRunning, pfd);  // this list will not be huge
    slAddHead(&pfdDone, pfd);
    pthread_mutex_unlock( &pfdMutex );

    }
}

static int remoteParallelLoadWait(int maxTimeInSeconds)
/* Wait, checking to see if finished (completed or errAborted).
 * If timed-out or never-ran, record error status.
 * Return error count. */
{
int maxTimeInMilliseconds = 1000 * maxTimeInSeconds;
struct genomeHits *pfd;
int errCount = 0;
int waitTime = 0;
while(1)
    {
    sleep1000(50); // milliseconds, give the threads some time to work
    waitTime += 50;
    // check if they are done
    boolean done = TRUE;
    pthread_mutex_lock( &pfdMutex );
    if (pfdList || pfdRunning)  // lists not empty, stuff to do still
	done = FALSE;
    pthread_mutex_unlock( &pfdMutex );
    if (done)
        break;
    // check if max allowed time has been exceeded
    if (waitTime >= maxTimeInMilliseconds)
        break;
    }
pthread_mutex_lock( &pfdMutex );
pfdNeverStarted = pfdList;
pfdList = NULL;  // stop the workers from starting any more waiting track loads
for (pfd = pfdNeverStarted; pfd; pfd = pfd->next)
    {
    // query was never even started
    char temp[1024];
    safef(temp, sizeof temp, "Ran out of time (%d milliseconds) unable to process %s %s", maxTimeInMilliseconds, pfd->genome, pfd->db);
    pfd->networkErrMsg = cloneString(temp);
    pfd->error = TRUE;
    ++errCount;
    }
for (pfd = pfdRunning; pfd; pfd = pfd->next)
    {
    // unfinished query
    char temp[1024];
    safef(temp, sizeof temp, "Timeout %d milliseconds exceeded processing %s %s", maxTimeInMilliseconds, pfd->genome, pfd->db);
    pfd->networkErrMsg = cloneString(temp);
    pfd->error = TRUE;
    ++errCount;
    }
for (pfd = pfdDone; pfd; pfd = pfd->next)
    {
    // some done queries may have errors
    if (pfd->error)
        ++errCount;
    }
slCat(pfdDone, pfdRunning);
pfdRunning = NULL;
slCat(pfdDone, pfdNeverStarted);
pfdNeverStarted = NULL;
pthread_mutex_unlock( &pfdMutex );
return errCount;
}

// ==================

int nonHubDynamicBlatServerCount = 0;
int hubDynamicBlatServerCount   = 0;

struct serverTable
/* Information on a server. */
    {
    char *db;		/* Database name. */
    char *genome;	/* Genome name. */
    boolean isTrans;	/* Is tranlated to protein? */
    char *host;		/* Name of machine hosting server. */
    char *port;		/* Port that hosts server. */
    char *nibDir;	/* Directory of sequence files. */
    int tileSize;       /* gfServer -tileSize */
    int stepSize;       /* gfServer -stepSize */
    int minMatch;       /* gfServer -minMatch */
    boolean isDynamic;  /* is a dynamic server */
    char* genomeDataDir; /* genome name for dynamic gfServer  */
    };

char *typeList[] = {"BLAT's guess", "DNA", "protein", "translated RNA", "translated DNA"};
char *outputList[] = {"hyperlink", "psl", "psl no header", "JSON"};

int minMatchShown = 0;
/* The minimum score of the results track a blatCt= page reopens: the track carries the search's
 * minimum as its filter.match setting, since its file holds every hit. */
static int blatBigPslMin = 0;

struct serverTable *findServer(char *db, boolean isTrans)
/* Return server for given database.  Db can either be database name or
 * description.  Server lookup delegated to findBlatServer() in hg/lib/blatServers.c. */
{
struct blatServerParams *p = findBlatServer(db, isTrans);
if (p == NULL)
    errAbort("Can't find a server for %s database %s.  Click "
	     "<A HREF=\"/cgi-bin/hgBlat?%s&command=start&db=%s\">here</A> "
	     "to reset to default database.",
	     (isTrans ? "translated" : "DNA"), db,
	     cartSidUrlString(cart), hDefaultDb());
struct serverTable *st;
AllocVar(st);
st->db          = p->db;
st->genome      = p->genome;
st->isTrans     = p->isTrans;
st->host        = p->host;
st->port        = p->port;
st->nibDir      = p->nibDir;
st->isDynamic   = p->isDynamic;
st->genomeDataDir = p->genomeDataDir;
if (p->isDynamic)
    {
    if (trackHubDatabase(db))
        ++hubDynamicBlatServerCount;
    else
        ++nonHubDynamicBlatServerCount;
    }
return st;
}

void findClosestServer(char **pDb, char **pOrg)
/* If db doesn't have a blat server, look for the closest db (or org) that has one,
 * as hgPcr does. */
{
char *db = *pDb, *org = *pOrg;

if (trackHubDatabase(db) && (findBlatServer(db, FALSE) != NULL))
    {
    *pDb = db;
    *pOrg = hGenome(db);
    return;
    }

struct sqlConnection *conn = hConnectCentral();
char query[256];
sqlSafef(query, sizeof(query), "select db from blatServers where db = '%s'", db);
if (!sqlExists(conn, query))
    {
    sqlSafef(query, sizeof(query), "select blatServers.db from blatServers,dbDb "
	  "where blatServers.db = dbDb.name and dbDb.genome = '%s'", org);
    char *db = sqlQuickString(conn, query);
    if (db == NULL)
	{
	sqlSafef(query, sizeof(query), "select blatServers.db from blatServers,dbDb "
	      "where blatServers.db = dbDb.name order by dbDb.orderKey,dbDb.name desc");
	char *db = sqlQuickString(conn, query);
	if (db == NULL)
	    errAbort("central database tables blatServers and dbDb are disjoint/empty");
	else
	    {
	    *pDb = db;
	    *pOrg = hGenome(db);
	    }
	}
    else
	{
	*pDb = db;
	*pOrg = hGenome(db);
	}
    }
hDisconnectCentral(&conn);
}

void usage()
/* Explain usage and exit. */
{
errAbort(
  "hgBlat - CGI-script to manage fast human genome sequence searching\n");
}

int countSameNonDigit(char *a, char *b)
/* Return count of characters in a,b that are the same
 * up until first digit in either one. */
{
char cA, cB;
int same = 0;
for (;;)
   {
   cA = *a++;
   cB = *b++;
   if (cA != cB)
       break;
   if (cA == 0 || cB == 0)
       break;
   if (isdigit(cA) || isdigit(cB))
       break;
   ++same;
   }
return same;
}

boolean allDigits(char *s)
/* Return TRUE if s is all digits */
{
char c;
while ((c = *s++) != 0)
    if (!isdigit(c))
        return FALSE;
return TRUE;
}


void printLuckyRedirect(char *browserUrl, struct psl *psl, char *database, char *pslName, 
			char *faName, char *uiState, char *unhideTrack)
/* Print out a very short page that redirects us. */
{
char url[1024];
/* htmlStart("Redirecting"); */
/* Odd it appears that we've already printed the Content-Typ:text/html line
   but I can't figure out where... */
if (autoBigPsl)
    {
    // skip ss variable
    safef(url, sizeof(url), "%s?position=%s:%d-%d&db=%s&%s%s",
      browserUrl, psl->tName, psl->tStart + 1, psl->tEnd, database, 
      uiState, unhideTrack);
    jsInlineF("luckyLocation = '%s';\n", url);
   }
else
    {
    safef(url, sizeof(url), "%s?position=%s:%d-%d&db=%s&ss=%s+%s&%s%s",
      browserUrl, psl->tName, psl->tStart + 1, psl->tEnd, database, 
      pslName, faName, uiState, unhideTrack);
    htmStart(stdout, "Redirecting"); 
    jsInlineF("location.replace('%s');\n", url);
    printf("<noscript>No javascript support:<br>Click <a href='%s'>here</a> for browser.</noscript>\n", url);
    htmlEnd();
    }
}


/* forward declaration to reduce churn */
static void getCustomName(char *database, struct cart *cart, struct psl *psl, char *pslName,
                          char **pName, char **pDescription);

static void printBlatHitLinks(struct psl *psl, char *database, char *browserUrl, char *hgcUrl,
    char *pslName, char *faName, char *customText, char *uiState, char *unhideTrack)
/* Print the "browser", "new tab" and "details" hyperlinks for a single BLAT hit.
 * Used by the classic <pre> "Hyperlink" listing. */
{
char *browserHelp = "Open a Genome Browser showing this match";
char *helpText = "Open a Genome Browser with the BLAT results, but in a new internet browser tab";
// new-tab icon (Font Awesome "arrow-up-right-from-square", CC BY 4.0)
char *icon = "<svg style='height:10px; padding-left:2px' xmlns='http://www.w3.org/2000/svg' viewBox='0 0 512 512'><!--!Font Awesome Free 6.5.2 by @fontawesome - https://fontawesome.com License - https://fontawesome.com/license/free Copyright 2024 Fonticons, Inc.--><path d='M320 0c-17.7 0-32 14.3-32 32s14.3 32 32 32h82.7L201.4 265.4c-12.5 12.5-12.5 32.8 0 45.3s32.8 12.5 45.3 0L448 109.3V192c0 17.7 14.3 32 32 32s32-14.3 32-32V32c0-17.7-14.3-32-32-32H320zM80 32C35.8 32 0 67.8 0 112V432c0 44.2 35.8 80 80 80H400c44.2 0 80-35.8 80-80V320c0-17.7-14.3-32-32-32s-32 14.3-32 32V432c0 8.8-7.2 16-16 16H80c-8.8 0-16-7.2-16-16V112c0-8.8 7.2-16 16-16H192c17.7 0 32-14.3 32-32s-14.3-32-32-32H80z'/></svg>";

if (customText)
    {
    printf("<A TITLE='%s' HREF=\"%s?position=%s:%d-%d&db=%s&hgt.customText=%s&%s%s\">browser</A>&nbsp;",
        browserHelp, browserUrl, psl->tName, psl->tStart + 1, psl->tEnd, database,
        customText, uiState, unhideTrack);
    printf("<A TITLE='%s' TARGET=_BLANK HREF=\"%s?position=%s:%d-%d&db=%s&hgt.customText=%s&%s\">new tab%s</A>&nbsp;",
        helpText, browserUrl, psl->tName, psl->tStart + 1, psl->tEnd, database,
        customText, unhideTrack, icon);
    }
else
    {
    if (autoBigPsl)
        {
        // skip ss variable
        printf("<A TITLE='%s' HREF=\"%s?position=%s:%d-%d&db=%s&%s%s\">browser</A>&nbsp;",
            browserHelp, browserUrl, psl->tName, psl->tStart + 1, psl->tEnd, database,
            uiState, unhideTrack);
        printf("<A TITLE='%s' TARGET=_BLANK HREF=\"%s?position=%s:%d-%d&db=%s&%s\">new tab%s</A>&nbsp;",
            helpText, browserUrl, psl->tName, psl->tStart + 1, psl->tEnd, database,
            unhideTrack, icon);
        }
    else
        {
        printf("<A TITLE='%s' HREF=\"%s?position=%s:%d-%d&db=%s&ss=%s+%s&%s%s\">browser</A>&nbsp;",
            browserHelp, browserUrl, psl->tName, psl->tStart + 1, psl->tEnd, database,
            pslName, faName, uiState, unhideTrack);
        printf("<A TITLE='%s' TARGET=_BLANK HREF=\"%s?position=%s:%d-%d&db=%s&ss=%s+%s&%s\">new tab%s</A>&nbsp;",
            helpText, browserUrl, psl->tName, psl->tStart + 1, psl->tEnd, database,
            pslName, faName, unhideTrack, icon);
        }
    }
printf("<A title='Show query sequence, genome hit and sequence alignment' "
        "HREF=\"%s?o=%d&g=htcUserAli&i=%s+%s+%s&c=%s&l=%d&r=%d&db=%s&%s\">",
    hgcUrl, psl->tStart, pslName, cgiEncode(faName), psl->qName,  psl->tName,
    psl->tStart, psl->tEnd, database, uiState);
printf("details</A> ");
}

/* The notes for patch sequences, compared by pointer to tell an alt/fix hit from the others. */
static char *fixNote = "Assembly fix patch: corrects an error in the reference assembly.";
static char *altNote = "Alternate haplotype: an alternate sequence for this region.";

static char *chromTypeNote(char *tName)
/* Return a short explanation for special sequence names (alt/fix/random/hap/unplaced), or NULL for a
 * normal chromosome.  tName should be the display name the user sees. */
{
if (endsWith(tName, "_fix"))
    return fixNote;
if (endsWith(tName, "_alt") || stringIn("_hap", tName))
    return altNote;
if (endsWith(tName, "_random"))
    return "Unlocalized sequence: known chromosome, position not determined.";
if (startsWith("chrUn", tName))
    return "Unplaced sequence: chromosome of origin unknown.";
return NULL;
}

static char *blatSeqNote(char *tName, char *displayName)
/* The info-icon note for one hit.  chromTypeNote() only sees the single display name, but a
 * sequence can have several aliases and the chosen display name may not be the chrUn/alt/fix one
 * (e.g. a GenArk hub shows a GenBank accession while "chrUn_..." is only an alias).  So if the
 * display name looks ordinary, scan the sequence's other aliases too. */
{
char *note = chromTypeNote(displayName);
if (note == NULL)
    {
    struct slName *al;   /* chromAliasFindAliases returns a cached list - do not free it */
    for (al = chromAliasFindAliases(tName);  al != NULL;  al = al->next)
        if ((note = chromTypeNote(al->name)) != NULL)
            break;
    }
return note;
}

static char *blatBrowserUrl(struct psl *psl, char *database, char *browserUrl,
    char *pslName, char *faName, char *customText, char *uiState, char *unhideTrack, boolean withUiState)
/* Return a Genome Browser URL for one BLAT hit.  withUiState appends the hgsid; it is included on
 * the in-tab link but omitted from the new-tab link, matching the classic hyperlink behavior. */
{
struct dyString *dy = dyStringNew(256);
dyStringPrintf(dy, "%s?position=%s:%d-%d&db=%s", browserUrl, psl->tName, psl->tStart + 1, psl->tEnd, database);
if (customText)
    dyStringPrintf(dy, "&hgt.customText=%s", customText);
else if (!autoBigPsl && pslName != NULL)
    dyStringPrintf(dy, "&ss=%s+%s", pslName, faName);
if (withUiState)
    dyStringPrintf(dy, "&%s", uiState);
dyStringPrintf(dy, "%s", unhideTrack);
return dyStringCannibalize(&dy);
}

static boolean pslListMultiQuery(struct psl *pslList)
/* Return TRUE if the list contains more than one distinct query (qName). */
{
struct psl *psl;
for (psl = pslList->next; psl != NULL; psl = psl->next)
    if (!sameString(psl->qName, pslList->qName))
        return TRUE;
return FALSE;
}

static struct sqlConnection *blatLocusConn(char *database, struct subText **retSubList)
/* If the database has a "locusName" table, return a fresh connection for its range queries and
 * build the abbreviation-expansion subList; otherwise return NULL with an empty subList. */
{
struct subText *subList = NULL;
struct sqlConnection *locusConn = NULL;
if (sqlDatabaseExists(database))
    {
    struct sqlConnection *conn = hAllocConn(database);
    if (sqlTableExists(conn, "locusName"))
        {
        locusConn = hAllocConn(database);
        slSafeAddHead(&subList, subTextNew("ig:", "intergenic "));
        slSafeAddHead(&subList, subTextNew("ex:", "exon "));
        slSafeAddHead(&subList, subTextNew("in:", "intron "));
        slSafeAddHead(&subList, subTextNew("|", "-"));
        }
    hFreeConn(&conn);
    }
*retSubList = subList;
return locusConn;
}

static void jsonWriteQuerySeqs(struct jsonWrite *jw, struct dnaSeq *seqList)
/* Write the query sequences for the "Show Query Sequence" button, if there are any. */
{
if (seqList == NULL)
    return;
struct dnaSeq *seq;
jsonWriteListStart(jw, "querySeqs");
for (seq = seqList; seq != NULL; seq = seq->next)
    {
    jsonWriteObjectStart(jw, NULL);
    jsonWriteString(jw, "name", seq->name);
    jsonWriteString(jw, "seq", seq->dna);
    jsonWriteObjectEnd(jw);
    }
jsonWriteListEnd(jw);
}

static void printBlatResultsApp(struct psl *pslList, char *database, char *organism, char *browserUrl,
    char *hgcUrl, char *pslName, char *faName, char *customText, char *uiState, char *unhideTrack,
    struct sqlConnection *locusConn, struct subText *subList, struct trackDb *ctTdb,
    struct dnaSeq *ctQuerySeqs)
/* "Table" output mode: emit the hit data as an inline JSON object plus an empty container, and let
 * hgBlat.js build the UI (summary strip, DataTable with identity/coverage bars, detail panel).
 * All presentation lives in hgBlat.js; this function only assembles data.
 * On a fresh search the per-hit "Alignment details" links go to hgc's htcUserAli (which reads the
 * ephemeral trash .pslx/.fa); on a shared-link reopen (pslName NULL) there is no trash, so they go
 * to htcBlatAlign instead, which rebuilds each alignment from the durable bigPsl custom track.
 * ctTdb is the results custom track when the page was reopened from it (blatCt= or a shared
 * link), else NULL, and ctQuerySeqs the query sequences stored in that track. */
{
struct psl *psl;
char *ctName = ctTdb != NULL ? ctTdb->track : NULL;
jsIncludeDataTablesLibs();
webIncludeResourceFile("gbModern.css");   // shared house-style components (.gbPill, .gbCard, ...)
webIncludeResourceFile("hgBlat.css");
jsIncludeFile("hgBlat.js", NULL);

struct jsonWrite *jw = jsonWriteNew();
jsonWriteObjectStart(jw, NULL);

jsonWriteObjectStart(jw, "config");
/* For assembly/GenArk hubs the internal names carry a "hub_NNN_" prefix; drop it so the Assembly
 * field reads cleanly (and doesn't show the prefix twice), matching the BLAT Results page title. */
jsonWriteString(jw, "db", trackHubSkipHubName(database));
/* The real database name, hub prefix included, for requests that act on this assembly's cart. */
jsonWriteString(jw, "fullDb", database);
jsonWriteString(jw, "organism", trackHubSkipHubName(organism));
jsonWriteString(jw, "queryName", pslList->qName);
jsonWriteNumber(jw, "querySize", pslList->qSize);
/* Query lengths of a protein search are amino acids, so hgBlat.js labels them "aa", not "bp". */
jsonWriteBoolean(jw, "isProt", pslIsProtein(pslList));
jsonWriteNumber(jw, "hitCount", slCount(pslList));
jsonWriteBoolean(jw, "multiQuery", pslListMultiQuery(pslList));
jsonWriteBoolean(jw, "hasLocus", locusConn != NULL);
/* The "Hide alt/fix patches" filter is only offered on human assemblies for now. */
jsonWriteBoolean(jw, "altFixFilter", sameWord(trackHubSkipHubName(organism), "Human"));
/* Sharing a link only makes sense when a durable bigPsl custom track was made from the results
 * (autoBigPsl); otherwise there is nothing for the shared session to reopen from. */
jsonWriteBoolean(jw, "canShare", autoBigPsl);
/* Renaming the results custom track needs the bigPsl track (autoBigPsl).  On a page built from the
 * trash files (pslName set) the track is rebuilt under the new name by the C blatRenameCt() helper;
 * on a page reopened from the track (ctName set) hgBlat renames it in place (doRenameCt).  hgBlat.js
 * shows its own "Rename BLAT Track" button + modal, pre-filled with the track's current
 * name/description (below) so it needs no page-global. */
jsonWriteBoolean(jw, "canRename", autoBigPsl && (pslName != NULL || ctName != NULL));
/* Deleting needs the name of the results track: on a page rendered from the trash files hgBlat.js
 * gets it from the track this page builds (window.blatCtName in showAliPlaces), on a reopen from
 * the track it is ctName.  A reopen from a shared session whose track is gone has neither. */
jsonWriteBoolean(jw, "canDelete", autoBigPsl && (pslName != NULL || ctName != NULL));
if (ctName != NULL)
    jsonWriteString(jw, "ctName", ctName);
if (ctTdb != NULL)
    {
    jsonWriteString(jw, "trackName", ctTdb->shortLabel);
    jsonWriteString(jw, "trackDescription", ctTdb->longLabel);
    }
else if (autoBigPsl)
    {
    char *trackName = NULL, *trackDescription = NULL;
    getCustomName(database, cart, pslList, pslName, &trackName, &trackDescription);
    jsonWriteString(jw, "trackName", trackName);
    jsonWriteString(jw, "trackDescription", trackDescription);
    }
/* The classic "Old BLAT result page" view re-reads the trash .pslx from the current search, so it
 * is only offered on a fresh search (pslName set), not on a shared-link reopen rebuilt from the
 * durable custom track (where the trash files may be long gone). */
jsonWriteBoolean(jw, "canOldPage", pslName != NULL);
jsonWriteString(jw, "hgsid", cartSessionId(cart));
jsonWriteStringf(jw, "newSearchUrl", "hgBlat?db=%s&%s", database, uiState);
/* Stable, shareable page URL: it reopens straight from the trash .pslx/.fa (no saved session, no
 * sessionData - the link works until trash is cleaned).  Carry only the random basenames as tokens;
 * the reopen reconstructs the trash paths, so no filesystem path or session id is exposed in the URL,
 * and the recipient uses their own cart.  Present whenever the trash files exist (fresh search or a
 * trash reopen), so hgBlat.js can pin it into the address bar with history.replaceState(). */
if (pslName != NULL && faName != NULL)
    {
    char *pslId = cloneString(strrchr(pslName, '/') ? strrchr(pslName, '/') + 1 : pslName);
    char *faId  = cloneString(strrchr(faName,  '/') ? strrchr(faName,  '/') + 1 : faName);
    chopSuffix(pslId);   /* drop ".pslx" -> bare token */
    chopSuffix(faId);    /* drop ".fa"   -> bare token */
    /* blatMin: the search's minimum score, since the reader's cart does not have it.  The assembly
     * goes in as hubConnectDbUrlArgs() spells it, so a hub assembly reconnects in a cart without the
     * hub instead of opening as the default assembly. */
    char *dbArgs = hubConnectDbUrlArgs(database);
    jsonWriteStringf(jw, "shareUrl", "hgBlat?blatNewPage=1&%s&blatPslId=%s&blatFaId=%s&blatMin=%d",
        dbArgs, pslId, faId, minMatchShown);
    freeMem(dbArgs);
    freeMem(pslId);
    freeMem(faId);
    }
char *posStr = cartOptionalString(cart, "position");
if (posStr != NULL)
    {
    jsonWriteString(jw, "backUrl", browserUrl);
    jsonWriteString(jw, "backPos", posStr);
    }
struct dyString *va = dyStringNew(128);
dyStringPrintf(va, "%s?db=%s", browserUrl, database);
if (customText)
    dyStringPrintf(va, "&hgt.customText=%s", customText);
else if (!autoBigPsl && pslName != NULL)
    dyStringPrintf(va, "&ss=%s+%s", pslName, faName);
dyStringPrintf(va, "&%s%s", uiState, unhideTrack);
jsonWriteString(jw, "viewAllUrl", va->string);
dyStringFree(&va);
/* The query sequence(s) for the "Show Query Sequence" button: the uploaded FASTA while it is in
 * trash (faName), else the sequences stored in the results track.  With neither, the button is
 * omitted client-side. */
if (faName != NULL && fileExists(faName))
    {
    struct dnaSeq *qSeqList = faReadAllMixed(faName);
    jsonWriteQuerySeqs(jw, qSeqList);
    dnaSeqFreeList(&qSeqList);
    }
else
    jsonWriteQuerySeqs(jw, ctQuerySeqs);
jsonWriteObjectEnd(jw);   // config

jsonWriteListStart(jw, "hits");
int rank = 0;
for (psl = pslList; psl != NULL; psl = psl->next)
    {
    ++rank;
    double ident = 100.0 - pslCalcMilliBad(psl, TRUE) * 0.1;
    char *displayChromName = chromAliasGetDisplayChrom(database, cart, psl->tName);
    char *inTabUrl = blatBrowserUrl(psl, database, browserUrl, pslName, faName, customText,
        uiState, unhideTrack, TRUE);
    char *newTabUrl = blatBrowserUrl(psl, database, browserUrl, pslName, faName, customText,
        uiState, unhideTrack, FALSE);

    jsonWriteObjectStart(jw, NULL);
    jsonWriteNumber(jw, "rank", rank);
    jsonWriteString(jw, "qName", psl->qName);
    jsonWriteNumber(jw, "score", pslScore(psl));
    jsonWriteDouble(jw, "identity", ident);
    jsonWriteString(jw, "chrom", displayChromName);
    char *note = blatSeqNote(psl->tName, displayChromName);   /* check the display name and its aliases */
    if (note != NULL)
        jsonWriteString(jw, "chromNote", note);
    /* for the "Hide alt/fix patches" checkbox */
    if (note == altNote || note == fixNote)
        jsonWriteBoolean(jw, "altFix", TRUE);
    jsonWriteString(jw, "strand", psl->strand);
    jsonWriteNumber(jw, "tStart", psl->tStart + 1);
    jsonWriteNumber(jw, "tEnd", psl->tEnd);
    jsonWriteNumber(jw, "span", psl->tEnd - psl->tStart);
    jsonWriteNumber(jw, "qStart", psl->qStart + 1);
    jsonWriteNumber(jw, "qEnd", psl->qEnd);
    jsonWriteNumber(jw, "qSize", psl->qSize);
    jsonWriteNumber(jw, "matches", psl->match + psl->repMatch);
    jsonWriteNumber(jw, "misMatch", psl->misMatch);
    jsonWriteNumber(jw, "gaps", psl->qNumInsert + psl->tNumInsert);
    jsonWriteNumber(jw, "blocks", psl->blockCount);
    /* The PSL block lists, 0-based and comma-terminated exactly as in a .psl file, so that the
     * "Download Table" file carries enough to rebuild the alignment.  tSize is needed for that on
     * a minus-strand genome (translated searches). */
    jsonWriteNumber(jw, "tSize", psl->tSize);
    struct dyString *sizes = dyStringNew(0), *qStarts = dyStringNew(0), *tStarts = dyStringNew(0);
    int b;
    for (b = 0; b < psl->blockCount; ++b)
        {
        dyStringPrintf(sizes, "%u,", psl->blockSizes[b]);
        dyStringPrintf(qStarts, "%u,", psl->qStarts[b]);
        dyStringPrintf(tStarts, "%u,", psl->tStarts[b]);
        }
    jsonWriteString(jw, "blockSizes", sizes->string);
    jsonWriteString(jw, "qStarts", qStarts->string);
    jsonWriteString(jw, "tStarts", tStarts->string);
    dyStringFree(&sizes);
    dyStringFree(&qStarts);
    dyStringFree(&tStarts);
    jsonWriteString(jw, "browserUrl", inTabUrl);
    jsonWriteString(jw, "newTabUrl", newTabUrl);
    if (pslName != NULL)
        jsonWriteStringf(jw, "detailsUrl", "%s?o=%d&g=htcUserAli&i=%s+%s+%s&c=%s&l=%d&r=%d&db=%s&%s",
            hgcUrl, psl->tStart, pslName, cgiEncode(faName), cgiEncode(psl->qName), psl->tName,
            psl->tStart, psl->tEnd, database, uiState);
    else
        /* Shared-link reopen: there is no trash .pslx, but the durable bigPsl custom track (now in
         * this cart) lets hgc's htcBlatAlign rebuild the base alignment from the stored query seq.
         * chrom/start/qName select the hit; db and the browser window come from the loaded cart. */
        jsonWriteStringf(jw, "detailsUrl", "%s?g=htcBlatAlign&db=%s&c=%s&o=%d&i=%s&%s",
            hgcUrl, database, psl->tName, psl->tStart, cgiEncode(psl->qName), uiState);
    if (locusConn)
        {
        struct sqlResult *sr = hRangeQuery(locusConn, "locusName", psl->tName, psl->tStart, psl->tEnd, NULL, 0);
        char **row = sqlNextRow(sr);
        if (row != NULL)
            {
            char *raw = row[4];
            char *full = hLocusNameExpand(raw);   // shared with hgSession, see hdb.c
            jsonWriteString(jw, "locusText", full);
            freeMem(full);
            char *type = NULL, *genes = raw;
            if (startsWith("ig:", raw))
                { type = "intergenic"; genes = raw + 3; }
            else if (startsWith("ex:", raw))
                { type = "exon"; genes = raw + 3; }
            else if (startsWith("in:", raw))
                { type = "intron"; genes = raw + 3; }
            if (type != NULL)
                {
                jsonWriteString(jw, "locusType", type);
                jsonWriteListStart(jw, "locusGenes");
                char *dupe = cloneString(genes);
                char *words[128];
                int n = chopByChar(dupe, '|', words, ArraySize(words));
                int i;
                for (i = 0; i < n; ++i)
                    jsonWriteString(jw, NULL, words[i]);
                freeMem(dupe);
                jsonWriteListEnd(jw);
                }
            }
        sqlFreeResult(&sr);
        }
    jsonWriteObjectEnd(jw);
    freeMem(inTabUrl);
    freeMem(newTabUrl);
    }
jsonWriteListEnd(jw);    // hits
/* When &measureTiming is set, hand the per-phase timings to hgBlat.js (it shows them in a
 * dialog).  This step covers building the results JSON, including the per-hit locusName lookups. */
perfTimerStep(hgBlatTiming, "assemble results JSON + locus lookups");
perfTimerJson(hgBlatTiming, jw, "timing");
jsonWriteObjectEnd(jw);  // root

printf("<div id='blatResults' class='gbApp'></div>\n");
jsInlineF("var hgBlatData = %s;\n", jw->dy->string);
jsonWriteFree(&jw);
perfTimerFree(&hgBlatTiming);
}

static void printBlatBannerStyle()
/* Emit the .blatBanner rule for the classic, C-rendered pages.  Those don't load hgBlat.js, which
 * is where the new pages get this class from, so define the same thing here; keep the values in
 * sync with the .blatBanner rule in hgBlat.js.  Only the first call emits anything, so a page may
 * carry more than one banner without repeating the stylesheet. */
{
static boolean styleDone = FALSE;
if (styleDone)
    return;
styleDone = TRUE;
printf("<style>"
       ".blatBanner{background:#fbf3e2;border:1px solid #d9bd82;padding:10px 14px;margin:12px 0 20px;"
       "font-size:14px;color:#1e2833}"
       ".blatBanner a{color:#003a72}"
       ".blatBanner a:hover{color:#8b1a1a}"
       "</style>");
}

static void printNewFormBanner()
/* On the classic search form, offer the JavaScript-built one.  Without this the new form's "go back
 * to the original page" link is a one-way door.
 * Shown wherever the new form is enabled (blatNewForm), which is what makes the round trip work;
 * blatNewFormBanner overrides that in either direction.  On a machine where the new form is off
 * there is nothing to advertise, so nothing is printed. */
{
if (!cfgOptionBooleanDefault("blatNewFormBanner",
			     cfgOptionBooleanDefault("blatNewForm", FALSE)))
    return;
printBlatBannerStyle();
/* Once a switch-over date is announced (hg.conf blatNewFormSwitchDate, e.g. "October 21"), the
 * banner names it, so a slipped date is an hg.conf change rather than a CGI build patch.  With no
 * date set, the original "we are testing" invitation is shown. */
char *switchDate = cfgOption("blatNewFormSwitchDate");
if (isNotEmpty(switchDate))
    {
    /* Where "news announcement" points; defaults to the news archive until the announcement is
     * drafted, then hg.conf can aim it at the item's anchor without a CGI rebuild. */
    char *newsUrl = cfgOptionDefault("blatNewFormNewsUrl", "../goldenPath/newsarch.html");
    printf("<div class=\"blatBanner\">"
           "We will be updating this BLAT page on <b>%s</b>. "
           "You can <a href=\"hgBlat?blatNewForm=1&%s=%s\">try the new page now</a> and provide "
           "feedback to <a href=\"mailto:genome@soe.ucsc.edu\">genome@soe.ucsc.edu</a>. "
           "See our <a href=\"%s\">news announcement</a> for more "
           "information.</div>\n",
           switchDate, cartSessionVarName(), cartSessionId(cart), newsUrl);
    }
else
    printf("<div class=\"blatBanner\">"
           "We are testing a <a href=\"hgBlat?blatNewForm=1&%s=%s\">new BLAT search page</a>. "
           "If you have feedback on this new page, do not hesitate to let us know via "
           "<a href=\"mailto:genome@soe.ucsc.edu\">genome@soe.ucsc.edu</a>.</div>\n",
           cartSessionVarName(), cartSessionId(cart));
}

static void printNewDisplayBanner(char *uiState)
/* On the classic hyperlink results page, offer a one-click switch to the modern Table display.
 * The link sets the blatNewPage cart variable (so the choice sticks for future searches) and
 * reopens the current results (blatReopen) in the new format.
 * The banner is OFF by default while the new page is still being tested; set blatNewPageBanner=on
 * in hg.conf to advertise the new page - without releasing new CGIs.  The new display itself stays
 * reachable by users who already opted in or use a direct blatNewPage=1 link. */
{
if (!cfgOptionBooleanDefault("blatNewPageBanner", FALSE))
    return;
printBlatBannerStyle();
printf("<div class=\"blatBanner\">"
       "We are testing a BLAT results page, with a sortable and filterable table of hits, "
       "gene loci and query coverage. "
       "<a href=\"hgBlat?blatNewPage=1&blatReopen=1&%s\">Try the new page</a>.</div>\n", uiState);
}

static char *customTrackFormMethod()
/* Return the method for the custom track rename form: GET if the cart asks for it,
 * otherwise POST. */
{
if (sameWord(cartUsualString(cart, "formMethod", "POST"), "GET"))
    return "GET";
return "POST";
}

void showAliPlaces(char *pslName, char *faName, char *customText, char *database,
           enum gfType qType, enum gfType tType, 
           char *organism, boolean feelingLucky)
/* Show all the places that align. */
{
struct lineFile *lf = pslFileOpen(pslName);
struct psl *pslList = NULL, *psl;
char *browserUrl = hgTracksName();
char *hgcUrl = hgcName();
char uiState[64];
char *vis;
char unhideTrack[64];
char *sort = cartUsualString(cart, "sort", pslSortList[0]);
char *output = cartUsualString(cart, "output", outputList[0]);
boolean pslOut = startsWith("psl", output);
boolean pslRawOut = sameWord("pslRaw", output);
boolean jsonOut = sameWord(output, "json");
/* The modern table is an opt-in replacement for the classic "hyperlink" results page, controlled by
 * the blatNewPage cart variable (set by the "Try the new display" banner, cleared by the table's
 * "Old BLAT result page" link).  It does not apply to the raw psl/JSON download formats. */
boolean tableOut = !pslOut && !pslRawOut && !jsonOut && cartUsualBoolean(cart, "blatNewPage", FALSE);

sprintf(uiState, "%s=%s", cartSessionVarName(), cartSessionId(cart));

/* If user has hidden BLAT track, add a setting that will unhide the 
   track if user clicks on a browser link. */
vis = cartOptionalString(cart, "hgUserPsl");
if (vis != NULL && sameString(vis, "hide"))
    snprintf(unhideTrack, sizeof(unhideTrack), "&hgUserPsl=dense");
else
    unhideTrack[0] = 0;

while ((psl = pslNext(lf)) != NULL)
    {
    if (psl->match >= minMatchShown)
	slAddHead(&pslList, psl);
    }
lineFileClose(&lf);
if (pslList == NULL && !jsonOut)
    {
    printf("<table><tr><td><hr>Sorry, no matches found");
    if (!allResults)
	printf(" (with a score of at least %d)", minMatchShown);
    printf("<hr><td></tr></table>\n");
    return;
    }

pslSortListByVar(&pslList, sort);

if (feelingLucky && autoBigPsl)
    {  // ignore and pass-through to hyperlink.
    pslOut = FALSE;
    jsonOut = FALSE;    
    }


if(feelingLucky && ! autoBigPsl)  // IDEA test pslOut and jsonOut
    {
    /* If we found something jump browser to there. */
    if(slCount(pslList) > 0)
	printLuckyRedirect(browserUrl, pslList, database, pslName, faName, uiState, unhideTrack);
    /* Otherwise call ourselves again not feeling lucky to print empty 
       results. */
    else 
	{
	cartWebStart(cart, trackHubSkipHubName(database), "%s (%s) BLAT Results", trackHubSkipHubName(organism), trackHubSkipHubName(database));
	showAliPlaces(pslName, faName, customText, database, qType, tType, organism, FALSE);
	cartWebEnd();
	}
    }
else if (pslOut)
    {
    if (!pslRawOut)
        printf("<TT><PRE>");
    if (!sameString(output, "psl no header"))
	pslxWriteHead(stdout, qType, tType);

    for (psl = pslList; psl != NULL; psl = psl->next)
	pslTabOut(psl, stdout);

    if (pslRawOut)
        exit(0);
    printf("<TT><PRE>");
    printf("</PRE></TT>");
    }
else if (jsonOut)  
    {
    webStartText();
    pslWriteAllJson(pslList, stdout, database, TRUE);
    exit(0);
    }
else  // hyperlink
    {
    if (!tableOut)
        {
        printNewDisplayBanner(uiState);
        printf("<H2>BLAT Search Results</H2>");
        }
    char* posStr = cartOptionalString(cart, "position");
    if (posStr != NULL && !tableOut)
        printf("<P>Go back to <A HREF=\"%s\">%s</A> on the Genome Browser.</P>\n", browserUrl, posStr);

    if (autoBigPsl)
	{
        char *trackName = NULL;
        char *trackDescription = NULL;
        getCustomName(database, cart, pslList, pslName, &trackName, &trackDescription);

        psl = pslList;
        char item[1024];
        safef(item, sizeof item, "%s %s %s", pslName,faName,psl->qName);

        struct dyString *url = dyStringNew(256);
        dyStringPrintf(url, "http%s://%s", sameOk(getenv("HTTPS"), "on") ? "s" : "", getenv("HTTP_HOST"));
        dyStringPrintf(url, "%s",    hgcUrl+2);
        dyStringPrintf(url, "?o=%d", psl->tStart);
        dyStringPrintf(url, "&t=%d", psl->tEnd);
        dyStringPrintf(url, "&g=%s", "buildBigPsl");
        dyStringPrintf(url, "&i=%s", cgiEncode(item));
        dyStringPrintf(url, "&c=%s", cgiEncode(psl->tName));
        dyStringPrintf(url, "&l=%d", psl->tStart);
        dyStringPrintf(url, "&r=%d", psl->tEnd);
        dyStringPrintf(url, "&%s=%s",  cartSessionVarName(), cartSessionId(cart));
        /* the assembly of this search: the cart's db may change in another tab (hgc doMiddle) */
        dyStringPrintf(url, "&blatBuildDb=%s", cgiEncode(database));
        /* the track filters on the search's minimum score */
        dyStringPrintf(url, "&blatTrackMin=%d", minMatchShown);
        dyStringPrintf(url, "&Submit=%s", cgiEncode("Create a stable custom track with these results"));
        if (pslIsProtein(psl))
            dyStringPrintf(url, "&isProt=on");

        jsInlineF(
	    "var luckyLocation = '';\n"
        );
	if(feelingLucky)
	    {
	    /* If we found something jump browser to there. */
	    if(slCount(pslList) > 0)
	    printLuckyRedirect(browserUrl, pslList, database, pslName, faName, uiState, unhideTrack);
            }

	//  RENAME BLAT CT FORM
	// new re-submit code with new trackname and decription
        if (!feelingLucky)
	    {
	    printf("<div id=renameFormItem style='display: none'>\n");
	    printf("<FORM ACTION=>\n");
	    printf("<INPUT TYPE=SUBMIT NAME=Submit id='showRenameForm' VALUE=\"Rename BLAT Track\" "
	           "title=\"Give the BLAT results custom track a name and description of your choosing\">\n");
	    printf("</FORM>\n");
	    printf("</div>\n");

	    printf("<div id=renameForm style='display: none'>\n");
	    char *hgcUrl = hgcName();
	    printf( "<DIV STYLE=\"display:block;\"><FORM ACTION=\"%s\"  METHOD=\"%s\" NAME=\"customTrackForm\">\n", hgcUrl, customTrackFormMethod());

	    printf("<TABLE><TR><TD>Custom track name: ");
	    cgiMakeTextVar( "trackName", "FAKETRACKNAME", 30); 
	    printf("</TD></TR>");

	    printf("<TR><TD> Custom track description: ");
	    cgiMakeTextVar( "trackDescription", "FAKETRACKDESCRIPTION",50);  // track description or longLabel
	    printf("</TD></TR>");

	    // remove the current blat ct so we can create a new one.
	    cgiMakeHiddenVar(CT_DO_REMOVE_VAR, "Remove Custom track");
	    cgiMakeHiddenVar(CT_SELECTED_TABLE_VAR, "FAKETRACKNAME");

	    printf("<TR><TD><INPUT TYPE=SUBMIT NAME=Submit id=submitTrackNameDescr VALUE=\"Submit\">\n");
	    puts("</TD></TR>");
	    printf("</TABLE></FORM></DIV>");

	    printf("</div>\n");
	    }

        /* The standalone "Delete Custom Track" button was removed from the new table page: users had
	 * no clear reason to delete the track they just made.  (The rename flow still removes/replaces
	 * the old track internally via CT_DO_REMOVE_VAR.) */

        jsInlineF(
	    
	    "var ct_blat = '';\n"
	    "var ctBuildFailed = false;\n"
	    "\n"
	    "function buildBigPslCtSuccess (content, status)\n"
	    "{ // Finishes the successful creation of blat ct bigPsl.  Called by ajax return.\n"
	    "  // saves the ct name so it can be used later for rename or delete.\n"
	    "\n"
	    "var matchWord = '&table=';\n"
	    /* hgc serves an errAbort page with a 200, so jQuery hands it to us as a success and the
	     * name of the track it was supposed to make is simply absent.  Test indexOf itself: the
	     * old test added the match length first, so a missing name read as -1 + 7 and passed,
	     * and a build that had died looked exactly like one that had worked (RM #38680). */
	    "var matchStart = content.indexOf(matchWord);\n"
	    "\n"
	    "if (matchStart < 0)\n"
	    "    {\n"
	    "    ctBuildFailed = true;\n"
	    "    warn('The BLAT results could not be turned into a track, so the genome browser "
	           "will not show them.  The hits below are still good.');\n"
	    "    return;\n"
	    "    }\n"
	    "ctBuildFailed = false;\n"
	    "var ct_blatPos = matchStart + matchWord.length;\n"
	    "var ct_blatPosEnd = content.indexOf('\"', ct_blatPos);\n"
	    "ct_blat = content.slice(ct_blatPos, ct_blatPosEnd);\n"
	    "if (luckyLocation == '')\n"
	    "    {\n"
	    /* set the ct name on whatever CT_SELECTED_TABLE_VAR inputs are present (the rename form has
	     * one; the old delete form that had a second was removed), so no [1] undefined error */
	    "    $('input[name=\""CT_SELECTED_TABLE_VAR"\"]').each(function(){ this.value = ct_blat; });\n"
	    "    }\n"
	    "}\n"
	    "\n"
	    "function buildBigPslCt (url, trackName, trackDescription)\n"
	    "{ // call hgc to buildBigPsl from blat result.\n"
	    "\n"
	    /* Only a build that hands back the new track's name clears this (buildBigPslCtSuccess): an
	     * error page or a failed request leaves it set. */
	    "ctBuildFailed = true;\n"
	    "var cgiVars = 'trackName='+encodeURIComponent(trackName)+'&trackDescription='+encodeURIComponent(trackDescription);\n"
	    "if (ct_blat !== '')\n"
	    "    {\n"  	
	    "    cgiVars += '&"CT_DO_REMOVE_VAR"='+encodeURIComponent('Remove Custom Track');\n"
	    "    cgiVars += '&"CT_SELECTED_TABLE_VAR"='+encodeURIComponent(ct_blat);\n"
	    "    }\n"  	
	    "\n"
	    "$.ajax({\n"
	    "    type: 'GET',\n"
	    "    url: url,\n"
	    "    data: cgiVars,\n"
	    "    dataType: 'html',\n"
	    "    trueSuccess: buildBigPslCtSuccess,\n"
	    "    success: catchErrorOrDispatch,\n"
	    "    error: errorHandler,\n"
	    "    cache: false,\n"
	    "    async: false\n"
	    "    });\n"
	    "}\n"
	    "\n"
	    "var url='%s';\n"
	    "var trackName='%s';\n"
	    "var trackDescription='%s';\n"
	    /* Exposed for hgBlat.js's rename modal: rebuild the custom track under a new name/description,
	     * reusing the same buildBigPslCt() call and closed-over url, so the client needs no globals. */
	    "window.blatRenameCt = function(name, description) {\n"
	    "    trackName = name; trackDescription = description;\n"
	    "    buildBigPslCt(url, name, description);\n"
	    "    return !ctBuildFailed;\n"   /* the ajax call is synchronous */
	    "};\n"
	    /* Exposed for hgBlat.js's "Delete track" button: the name of the track built above. */
	    "window.blatCtName = function() { return ct_blat; };\n"
            "$(document).ready(function() {\n"
	    "\n"
	    "buildBigPslCt(url, trackName, trackDescription);\n"
	    /* The ajax above is synchronous, so a failed build has already warned by here.  Staying
	     * put lets the user read that warning; jumping would land them on a browser with no
	     * track and nothing said. */
	    "if (luckyLocation !== '' && !ctBuildFailed)\n"
	    "    {\n"
            "    location.replace(luckyLocation);\n"
	    "    }\n"
	    /* The rename item is only on the page when the search was not "I'm feeling lucky", and a
	     * lucky search that failed to build its track now stays here instead of jumping. */
	    "else if ($('#renameFormItem').length > 0)\n"
	    "    {\n"
	    "    $('#renameFormItem')[0].style.display = 'block';\n"
	    "    }\n"
            "});\n", url->string, trackName, trackDescription);
 

            // RENAME CT JS CODE
	    if (!feelingLucky)
		jsInline("$('#showRenameForm').click(function(){\n"
		    "  $('#renameForm')[0].style.display = 'block';\n"
		    "  $('#renameFormItem')[0].style.display = 'none';\n"
		    "  $('#showRenameForm')[0].style.display = 'none';\n"
		    "  $('input[name=\"trackName\"]')[0].value = trackName;\n"
		    "  $('input[name=\"trackDescription\"]')[0].value = trackDescription;\n"
		    "return false;\n"
		    "});\n");

            // RENAME CT JS CODE
	    if (!feelingLucky)
		jsInline("$('#submitTrackNameDescr').click(function(){\n"
		    "  $('#renameForm')[0].style.display = 'none';\n"
		    "  $('#renameFormItem')[0].style.display = 'block';\n"
		    "  $('#showRenameForm')[0].style.display = 'block';\n"
		    "  trackName = $('input[name=\"trackName\"]')[0].value;\n"
		    "  trackDescription = $('input[name=\"trackDescription\"]')[0].value;\n"
		    "buildBigPslCt(url, trackName, trackDescription);\n"
		    "return false;\n"
		    "});\n");

        dyStringFree(&url);

       
        }
    else
        {
        char *trackName = NULL;
        char *trackDescription = NULL;
        getCustomName(database, cart, pslList, pslName, &trackName, &trackDescription);
        psl = pslList;
        printf( "<DIV STYLE=\"display:block;\"><FORM ACTION=\"%s\"  METHOD=\"%s\" NAME=\"customTrackForm\">\n", hgcUrl, customTrackFormMethod());
        printf("<INPUT TYPE=\"hidden\" name=\"o\" value=\"%d\" />\n",psl->tStart);
        printf("<INPUT TYPE=\"hidden\" name=\"t\" value=\"%d\" />\n",psl->tEnd);
        printf("<INPUT TYPE=\"hidden\" name=\"g\" value=\"%s\" />\n","buildBigPsl");
        printf("<INPUT TYPE=\"hidden\" name=\"i\" value=\"%s %s %s\" />\n",pslName,faName,psl->qName);
        printf("<INPUT TYPE=\"hidden\" name=\"c\" value=\"%s\" />\n",psl->tName);
        printf("<INPUT TYPE=\"hidden\" name=\"l\" value=\"%d\" />\n",psl->tStart);
        printf("<INPUT TYPE=\"hidden\" name=\"r\" value=\"%d\" />\n",psl->tEnd);
        printf("<INPUT TYPE=\"hidden\" name=\"%s\" value=\"%s\" />\n",  cartSessionVarName(), cartSessionId(cart));
        if (pslIsProtein(psl))
            printf("<INPUT TYPE=\"hidden\" name=\"isProt\" value=\"on\" />\n");

        printf("<TABLE><TR><TD>Custom track name: ");
        cgiMakeTextVar( "trackName", trackName, 30);
        printf("</TD></TR>");

        printf("<TR><TD> Custom track description: ");
        cgiMakeTextVar( "trackDescription", trackDescription,50);
        printf("</TD></TR>");
        printf("<TR><TD><INPUT TYPE=SUBMIT NAME=Submit VALUE=\"Create a stable custom track with these results\">\n");
        printInfoIcon("The BLAT results below are temporary and will be replaced by your next BLAT search. "
                "However, when saved as a custom track with the button on the left, BLAT results are stored on our "
                "servers and can be saved as stable session (View &gt; My Sessions) links that can be shared via email or in manuscripts. "
                "\n<p>We have never cleaned up the data under stable session links so far. "
                "To reduce track clutter in your own sessions, you can delete BLAT custom tracks from the main Genome Browser "
                "view using the little trash icon next to each custom track.</p>");
        puts("</TD></TR>");
        printf("</TABLE></FORM></DIV>");
        }

        struct sqlConnection *locusConn = NULL;
        struct subText *subList = NULL;
        if (tableOut || cfgOptionBooleanDefault("blatShowLocus", FALSE))
            locusConn = blatLocusConn(database, &subList);

    if (tableOut)
        printBlatResultsApp(pslList, database, organism, browserUrl, hgcUrl, pslName, faName, customText, uiState, unhideTrack, locusConn, subList, NULL, NULL);
    else
        {
        printf("<DIV STYLE=\"display:block;\"><PRE>");

    // find maximum query name size for padding calculations and
    // find maximum target chrom name size for padding calculations
    int maxQChromNameSize = 0;
    int maxTChromNameSize = 0;
    for (psl = pslList; psl != NULL; psl = psl->next)
	{
	int qLen = strlen(psl->qName);
	maxQChromNameSize = max(maxQChromNameSize,qLen);
	int tLen = strlen(psl->tName);
	maxTChromNameSize = max(maxTChromNameSize,tLen);
	}
    maxQChromNameSize = max(maxQChromNameSize,5);
    maxTChromNameSize = max(maxTChromNameSize,5);

    printf("   ACTIONS ");
    if (locusConn)
        // 25 characters wide
        printf("               LOCUS ");

    printf("                 QUERY ");
    
    spaceOut(stdout, maxQChromNameSize - 5);

    printf("SCORE START   END QSIZE IDENTITY  CHROM ");
    spaceOut(stdout, maxTChromNameSize - 5);

    printf(" STRAND  START       END   SPAN\n");

    printf("----------------------------------------------------------------------------------------------------------");
    if (locusConn)
        repeatCharOut(stdout, '-', 25);
    repeatCharOut(stdout, '-', maxQChromNameSize - 5);
    repeatCharOut(stdout, '-', maxTChromNameSize - 5);

    printf("\n");

    for (psl = pslList; psl != NULL; psl = psl->next)
	{
	printBlatHitLinks(psl, database, browserUrl, hgcUrl, pslName, faName, customText, uiState, unhideTrack);

        // print name of this locus
        if (locusConn)
            {
            struct sqlResult *sr = hRangeQuery(locusConn, "locusName", psl->tName, psl->tStart, psl->tEnd, NULL, 0);
            char **row;
            row = sqlNextRow(sr);
            if (row != NULL)
                {
                char *desc = row[4];
                char *descLong = subTextString(subList, desc);
                printf("%-25s", descLong);
                freeMem(descLong);
                }
            sqlFreeResult(&sr);
            }

	printf("%s",psl->qName);
	spaceOut(stdout, maxQChromNameSize - strlen(psl->qName));
	printf(" %5d %5d %5d %5d   %5.1f%%  ",
	    pslScore(psl), psl->qStart+1, psl->qEnd, psl->qSize,
	    100.0 - pslCalcMilliBad(psl, TRUE) * 0.1);
        char *displayChromName = chromAliasGetDisplayChrom(database, cart, psl->tName);
	printf("%s",displayChromName);
	spaceOut(stdout, maxTChromNameSize - strlen(displayChromName));
	printf("  %-2s  %9d %9d %6d",
	    psl->strand, psl->tStart+1, psl->tEnd,
	    psl->tEnd - psl->tStart);

        // if you modify this, also modify hgPcr.c:doQuery, which implements a similar feature
        char *seq = psl->tName;
        if (endsWith(seq, "_fix"))
            printf("   <A target=_blank HREF=\"../FAQ/FAQdownloads.html#downloadFix\">What is chrom_fix?</A>");
        else if (endsWith(seq, "_alt"))
            printf("   <A target=_blank HREF=\"../FAQ/FAQdownloads.html#downloadAlt\">What is chrom_alt?</A>");
        else if (endsWith(seq, "_random"))
            printf("   <A target=_blank HREF=\"../FAQ/FAQdownloads.html#download10\">What is chrom_random?</A>");
        else if (startsWith("chrUn", seq))
            printf("   <A target=_blank HREF=\"../FAQ/FAQdownloads.html#download11\">What is a chrUn sequence?</A>");
        printf("\n");
	}
    printf("</PRE>\n");
        webNewSection("Help");
        puts("<P style=\"text-align:left\"><A target=_blank HREF=\"../FAQ/FAQblat.html#blat1b\">Missing a match?</A><br>");
        puts("<A target=_blank HREF=\"../FAQ/FAQblat.html#blat1c\">What is chr_alt & chr_fix?</A></P>\n");
        puts("</DIV>\n");
        }
    }
pslFreeList(&pslList);

}

void trimUniq(bioSeq *seqList)
/* Check that all seq's in list have a unique name.  Try and
 * abbreviate longer sequence names. */
{
struct hash *hash = newHash(0);
bioSeq *seq;

for (seq = seqList; seq != NULL; seq = seq->next)
    {
    char *saferString = needMem(strlen(seq->name)+1);
    char *c, *s;

    /*	Some chars are safe to allow through, other chars cause
     *	problems.  It isn't necessarily a URL safe string that is
     *	being calculated here.  The original problem was a user had
     *	the fasta header line of:
     *	chr8|59823648:59825047|+
     *	The plus sign was being taken as the query name and this
     *	created problems as that name was passed on to hgc via
     *	the ss cart variable.  The + sign became part of a URL
     *	eventually.  This loop allows only isalnum and =_/.:;_|
     *	to get through as part of the header name.  These characters
     *	all proved to be safe as single character names, or all
     *	together.
     */
    s = saferString;
    for (c = seq->name; *c != '\0'; ++c)
	{
	if (c && (*c != '\0'))
	    {
	    if ( isalnum(*c) || (*c == '=') || (*c == '-') || (*c == '/') ||
		(*c == '.') || (*c == ':') || (*c == ';') || (*c == '_') ||
		    (*c == '|') )
		*s++ = *c;
	    }
	}
    *s = '\0';
    freeMem(seq->name);
    if (*saferString == '\0')
	{
	freeMem(saferString);
	saferString = cloneString("YourSeq");
	}
    seq->name = saferString;

    if (strlen(seq->name) > 14)	/* Try and get rid of long NCBI .fa cruft. */
        {
	char *nameClone = NULL;
	char *abbrv = NULL;
	char *words[32];
	int wordCount;
	boolean isEns = (stringIn("ENSEMBL:", seq->name) != NULL);

	nameClone = cloneString(seq->name);
	wordCount = chopString(nameClone, "|", words, ArraySize(words));
	if (wordCount > 1)	/* Looks like it's an Ensembl/NCBI 
		                 * long name alright. */
	    {
	    if (isEns)
		{
	        abbrv = words[0];
		if (abbrv[0] == 0) abbrv = words[1];
		}
	    else if (sameString(words[1], "dbSNP"))
	        {
		if (wordCount > 2)
		    abbrv = words[2];
		else
		    abbrv = nameClone;
		}
	    else
		{
		abbrv = words[wordCount-1];
		if (abbrv[0] == 0) abbrv = words[wordCount-2];
		}
	    if (hashLookup(hash, abbrv) == NULL)
	        {
		freeMem(seq->name);
		seq->name = cloneString(abbrv);
		}
	    freez(&nameClone);
	    }
	}
    if (hashLookup(hash, seq->name) != NULL)
        errAbort("The sequence identifier '%s' is duplicated in the input. "
                "FASTA sequence identifiers should be unique and they cannot contain spaces. "
                "You can make them unique by adding a suffix such as _1, _2, ... to the duplicated names, e.g. '%s_1'.", 
                seq->name, seq->name);
    hashAdd(hash, seq->name, hash);
    }
freeHash(&hash);
}

int realSeqSize(bioSeq *seq, boolean isDna)
/* Return size of sequence without N's or (for proteins)
 * X's. */
{
char unknown = (isDna ? 'n' : 'X');
int i, size = seq->size, count = 0;
char *s = seq->dna;
for (i=0; i<size; ++i)
    if (s[i] != unknown) ++count;
return count;
}

void uToT(struct dnaSeq *seqList)
/* Convert any u's in sequence to t's. */
{
struct dnaSeq *seq;
for (seq = seqList; seq != NULL; seq = seq->next)
    subChar(seq->dna, 'u', 't');
}

static struct slName *namesInPsl(struct psl *psl)
/* Find all the unique names in a list of psls. */
{
struct hash *hash = newHash(3);
struct slName *nameList = NULL;
struct slName *name;
for(; psl; psl = psl->next)
    {
    if (hashLookup(hash, psl->qName) == NULL)
        {
        name = slNameNew(psl->qName);
        slAddHead(&nameList, name);
        hashStore(hash, psl->qName);
        }
    }
slReverse(&nameList);
return nameList;
}

static char *makeNameUnique(char *name, char *database, struct cart *cart)
/* Make sure track name will create a unique custom track. */
{
struct slName *browserLines = NULL;
struct customTrack *ctList = customTracksParseCart(database, cart, &browserLines, NULL);
struct customTrack *ct;
int count = 0;
char buffer[4096];
safef(buffer, sizeof buffer, "%s", name);

for(;;count++)
    {
    char *customName = customTrackTableFromLabel(buffer);
    for (ct=ctList;
         ct != NULL;
         ct=ct->next) 
        {
        if (startsWith(customName, ct->tdb->track))
            // Found a track with this name.
            break;
        }

    if (ct == NULL)
        break;

    safef(buffer, sizeof buffer, "%s (%d)", name, count + 1);
    }

return cloneString(buffer);
}

static char *blatDateStamp()
/* Return today's date as YYYY-MM-DD in a static buffer (same idiom as cart.c). */
{
static char buf[16];
time_t now = time(NULL);
struct tm *tm = localtime(&now);
strftime(buf, sizeof buf, "%Y-%m-%d", tm);
return buf;
}

static char *topHitLocusLabel(char *database, struct psl *psl)
/* Return a short, human-recognizable label for the top BLAT hit: a gene symbol from the
 * assembly's locusName table when the hit lands in a gene, otherwise a chrom:start position.
 * The locusName lookup mirrors the results page (see printBlatResultsApp).  Returns a cloneString'd
 * value the caller must free. */
{
struct subText *subList = NULL;
struct sqlConnection *locusConn = blatLocusConn(database, &subList);
char *label = NULL;
if (locusConn != NULL)
    {
    struct sqlResult *sr = hRangeQuery(locusConn, "locusName", psl->tName, psl->tStart, psl->tEnd,
        NULL, 0);
    // A hit usually overlaps several locusName rows, and they come back in bin order, which has
    // nothing to do with how much of the hit each one covers.  Pick the best row instead: an exon
    // row always beats an intron row, however little of the exon the hit touches, because touching
    // any coding sequence is the more informative thing to say about the query.  Within one kind,
    // the row the hit overlaps most wins.
    char **row;
    char *bestGenes = NULL;
    boolean bestIsExon = FALSE;
    int bestOverlap = 0;
    while ((row = sqlNextRow(sr)) != NULL)
        {
        char *raw = row[4];
        char *genes = NULL;
        boolean isExon = FALSE;
        // Only ex:/in: (exon/intron) hits name a gene; ig: (intergenic) just lists the neighbors,
        // so for those fall through to coordinates, which are more useful.
        if (startsWith("ex:", raw))
            {
            genes = raw + 3;
            isExon = TRUE;
            }
        else if (startsWith("in:", raw))
            genes = raw + 3;
        else
            continue;
        int overlap = positiveRangeIntersection(psl->tStart, psl->tEnd,
            sqlSigned(row[2]), sqlSigned(row[3]));
        if (bestGenes == NULL || (isExon && !bestIsExon) ||
            (isExon == bestIsExon && overlap > bestOverlap))
            {
            freeMem(bestGenes);
            bestGenes = cloneString(genes);
            bestIsExon = isExon;
            bestOverlap = overlap;
            }
        }
    sqlFreeResult(&sr);
    hFreeConn(&locusConn);
    if (bestGenes != NULL)
        {
        char *words[128];
        int n = chopByChar(bestGenes, '|', words, ArraySize(words));
        if (n > 0 && words[0][0] != '\0')
            label = cloneString(words[0]);
        freeMem(bestGenes);
        }
    }
if (label == NULL)
    {
    char buf[128];
    safef(buf, sizeof buf, "%s:%d", psl->tName, psl->tStart + 1);
    label = cloneString(buf);
    }
return label;
}

static void getCustomName(char *database, struct cart *cart, struct psl *psl, char *pslName,
                          char **pName, char **pDescription)
// Find a track name that isn't currently a custom track. Also fill in description.  If the cart
// already has the results track of the search whose .pslx is pslName (a reload, Back, a reopened
// link), return that track's name and description: hgc reuses that track, or rebuilds it under the
// same name when its bigBed is gone, so the next free name would not be the track's name.
{
if (pslName != NULL)
    {
    struct customTrack *ctList = customTracksParseCart(database, cart, NULL, NULL);
    struct customTrack *ct = blatFindSearchCt(ctList, pslName);
    if (ct != NULL)
        {
        *pName = cloneString(ct->tdb->shortLabel);
        *pDescription = cloneString(ct->tdb->longLabel);
        return;
        }
    }
struct slName *names = namesInPsl(psl);
char shortName[4096];
char description[4096];
unsigned count = slCount(names);

// The improved naming (query size + top-hit gene, date in the description) rides along with the
// BLAT Results track group, so it is behind the same hg.conf gate; off restores the original names.
if (!cfgOptionBooleanDefault("blatResultsGroup", FALSE))
    {
    if (count == 1)
        {
        safef(shortName, sizeof shortName, "blat %s", names->name);
        safef(description, sizeof description, "blat on %s", names->name);
        }
    else if (count == 2)
        {
        safef(shortName, sizeof shortName, "blat %s+%d", names->name, count - 1);
        safef(description, sizeof description, "blat on %d queries (%s, %s)", count, names->name, names->next->name);
        }
    else
        {
        safef(shortName, sizeof shortName, "blat %s+%d", names->name, count - 1);
        safef(description, sizeof description, "blat on %d queries (%s, %s, ...)", count, names->name, names->next->name);
        }
    }
else
    {
    // The short label (track name) drops the "BLAT" word - these tracks already live in the "BLAT
    // Results" group, so the prefix would just be noise.  The long label keeps "BLAT" for context
    // wherever it shows without the group heading (e.g. the custom-track manager, mouseovers).
    char *date = blatDateStamp();
    // A protein query is measured in amino acids, not bases, so do not call its length "bp".
    char *unit = pslIsProtein(psl) ? "aa" : "bp";
    if (count == 1)
        {
        if (differentString(names->name, "YourSeq"))
            {
            // Query carried a FASTA header, so name the track after the sequence.
            safef(shortName, sizeof shortName, "%s", names->name);
            safef(description, sizeof description, "BLAT %s, %d%s, %s", names->name, psl->qSize,
                unit, date);
            }
        else
            {
            // Headerless query: "YourSeq" tells the user nothing, so name it by query size and the
            // top hit's gene (or position), which is what they actually recognize later.
            char *locus = topHitLocusLabel(database, psl);
            safef(shortName, sizeof shortName, "%d%s %s", psl->qSize, unit, locus);
            safef(description, sizeof description, "BLAT %d%s %s, %s", psl->qSize, unit, locus,
                date);
            freeMem(locus);
            }
        }
    else if (count == 2)
        {
        safef(shortName, sizeof shortName, "%s+%d", names->name, count - 1);
        safef(description, sizeof description, "BLAT %d queries (%s, %s), %s", count, names->name, names->next->name, date);
        }
    else
        {
        safef(shortName, sizeof shortName, "%s+%d", names->name, count - 1);
        safef(description, sizeof description, "BLAT %d queries (%s, %s, ...), %s", count, names->name, names->next->name, date);
        }
    }

*pName = makeNameUnique(shortName, database, cart);
*pDescription = cloneString(description);
}

void queryServer(char *host, char *port, char *db, struct dnaSeq *seq, char *type, char *xType,
    boolean complex, boolean isProt, boolean queryRC, int seqNumber, char *genomeDataDir)
/* Send simple query to server and report results. (no, it doesn't do this)
 * queryRC is true when the query has been reverse-complemented */
{

struct genomeHits *gH;
AllocVar(gH);

gH->host=cloneString(host);
gH->port=cloneString(port);
gH->db = cloneString(db);
gH->genome = cloneString(hGenome(db));
gH->seqNumber = seqNumber;
gH->faName = cloneString(seq->name);
gH->dna = cloneString(seq->dna);
gH->dnaSize = seq->size;
gH->type = cloneString(type);
gH->xType = cloneString(xType);
gH->queryRC = queryRC;
gH->complex = complex;
gH->isProt = isProt;
gH->isDynamic = (genomeDataDir != NULL);
gH->genomeDataDir = genomeDataDir;
gH->dbg = dyStringNew(256);

/* SKIP DYNAMIC SERVERS
 * xinetd throttles by refusing more connections, which causes queries to fail
 * when the configured limit is reached.  Rather than trying to throttle in the
 * client, dynamic servers are excluded. See issue #26658.
 */
if (gH->isDynamic)
    {
    gH->error = TRUE;
    gH->networkErrMsg = cloneString("Skipped Dynamic Server");
    slAddHead(&pfdDone, gH);
    }
else
    {
    slAddHead(&pfdList, gH);
    }
}

void findBestGene(struct genomeHits *gH, int queryFrame)
/* Find best gene-like object with multiple linked-features.
 * Remember chrom start end of best gene found and total hits in the gene. 
 * Should sort the gfResults by tStrand, chrom, tStart.
 * Filters on queryFrame */
{
char *bestChrom = NULL;
int bestHits   = 0;
int bestTStart = 0;
int bestTEnd   = 0;
int bestExons  = 0;
char bestTStrand = ' ';
char bestQStrand = ' ';

char *thisChrom = NULL;
int thisHits   = 0;
int thisTStart = 0;
int thisTEnd   = 0;
int thisExons  = 0;
char thisTStrand = ' ';
char thisQStrand = ' ';

int geneGap = ffIntronMaxDefault;  // about a million bases is a cutoff for genes.

int qSlop = 5; // forgive 5 bases, about dna stepSize = 5.
if (gH->complex)
    qSlop = 4; // reduce for translated with stepSize = 4.

struct gfResult *gfR = NULL, *gfLast = NULL;
for(gfR=gH->gfList; gfR; gfR=gfR->next)
    {
    // filter on given queryFrame
    if (gfR->qFrame != queryFrame)
	continue;

    if (gfLast && (gfR->tStrand == gfLast->tStrand) && sameString(gfR->chrom,gfLast->chrom) && 

	(gfR->qStart >= (gfLast->qEnd - qSlop)) && (gfR->tStart >= gfLast->tEnd) && ((gfR->tStart - gfLast->tEnd) < geneGap))
	{	
	thisHits += gfR->numHits;
	thisTEnd  = gfR->tEnd;
	thisExons += 1;
	}
    else
	{
	thisHits   = gfR->numHits;
	thisChrom  = gfR->chrom;
	thisTStart = gfR->tStart;
	thisTEnd   = gfR->tEnd;
	thisExons  = 1;
	thisTStrand = gfR->tStrand;
	thisQStrand = gfR->qStrand;
	}
    if (thisHits > bestHits)
	{
	bestHits   = thisHits;
	bestExons  = thisExons;
	bestChrom  = thisChrom;
	bestTStart = thisTStart;
	bestTEnd   = thisTEnd;
	bestTStrand = thisTStrand;
	bestQStrand = thisQStrand;
	}
    gfLast = gfR;
    }

// save best gene with max hits
gH->maxGeneHits   = bestHits;
gH->maxGeneChrom  = cloneString(bestChrom);
gH->maxGeneTStart = bestTStart;
gH->maxGeneTEnd   = bestTEnd;
gH->maxGeneExons  = bestExons;
gH->maxGeneTStrand = bestTStrand;  // tells if we need to change to get pos strand coords.
if (gH->complex)
    {
    safef(gH->maxGeneStrand, sizeof gH->maxGeneStrand, "%c%c", bestQStrand, bestTStrand);
    }
else
    {
    safef(gH->maxGeneStrand, sizeof gH->maxGeneStrand, "%c", bestQStrand);
    }
}

void unTranslateCoordinates(struct genomeHits *gH)
/* convert translated coordinates back to dna for all but prot query */
{
if (!gH->complex)
    return;
int qFactor = 3;
int tFactor = 3;
if (gH->isProt)
    qFactor = 1;
struct gfResult *gfR = NULL;
for(gfR=gH->gfList; gfR; gfR=gfR->next)
    {
    gfR->qStart = gfR->qStart * qFactor + gfR->qFrame;
    gfR->qEnd   = gfR->qEnd   * qFactor + gfR->qFrame;
    gfR->tStart = gfR->tStart * tFactor + gfR->tFrame;
    gfR->tEnd   = gfR->tEnd   * tFactor + gfR->tFrame;
    }
}

void queryServerFinish(struct genomeHits *gH)
/* Report results from gfServer. */
{
char buf[256];
int matchCount = 0;

struct gfConnection *conn = gfMayConnect(gH->host, gH->port, trackHubDatabaseToGenome(gH->db), gH->genomeDataDir);
if (conn == NULL)
    {
    gH->error = TRUE;
    gH->networkErrMsg = "Connection to gfServer failed.";
    return;
    }

dyStringPrintf(gH->dbg,"query strand %s qsize %d<br>\n", gH->queryRC ? "-" : "+", gH->dnaSize);

/* Put together query command. */
if (gH->isDynamic)
    safef(buf, sizeof buf, "%s%s %s %s %d", gfSignature(), gH->type,
          conn->genome, conn->genomeDataDir, gH->dnaSize);
else
    safef(buf, sizeof buf, "%s%s %d", gfSignature(), gH->type, gH->dnaSize);
gfBeginRequest(conn);
mustWriteFd(conn->fd, buf, strlen(buf));

if (read(conn->fd, buf, 1) < 0)
    errAbort("queryServerFinish: read failed: %s", strerror(errno));
if (buf[0] != 'Y')
    errAbort("Expecting 'Y' from server, got %c", buf[0]);
mustWriteFd(conn->fd, gH->dna, gH->dnaSize);  // Cannot shifted earlier for speed. must wait for Y confirmation.

if (gH->complex)
    {
    char *s = netRecieveString(conn->fd, buf);
    if (!s)
	errAbort("expected response from gfServer with tileSize");
    dyStringPrintf(gH->dbg,"%s<br>\n", s);  // from server: tileSize 4
    }

for (;;)
    {
    if (netGetString(conn->fd, buf) == NULL)
        break;
    if (sameString(buf, "end"))
        {
        dyStringPrintf(gH->dbg,"%d matches<br>\n", matchCount);
        break;
        }
    else if (startsWith("Error:", buf))
       {
       errAbort("%s", buf);
       break;
       }
    else
        {
        dyStringPrintf(gH->dbg,"%s<br>\n", buf);
	// chop the line into words
	int numHits = 0;
	char *line = buf;
	struct gfResult *gfR = NULL;
	AllocVar(gfR);
	gfR->qStrand = (gH->queryRC ? '-' : '+');

	char *word[10];
	int fields = chopLine(line,word);
	int expectedFields = 6;
	if (gH->complex)
	    {
	    if (gH->isProt)
		expectedFields = 8;
	    else
		expectedFields = 9;
	    }
	if (fields != expectedFields)
	    errAbort("expected %d fields, got %d fields", expectedFields, fields);

	gfR->qStart = sqlUnsigned(word[0]); // e.g. 3139
	gfR->qEnd   = sqlUnsigned(word[1]); // e.g. 3220

	// e.g. hg38.2bit:chr1
	char *colon = strchr(word[2], ':');
	if (colon)
	    {
	    gfR->chrom = cloneString(colon+1);
	    }
	else
	    { // e.g. chr10.nib
	    char *dot = strchr(word[2], '.');
	    if (dot)
		{
		*dot = 0;
		gfR->chrom = cloneString(word[2]);
		}
	    else
		errAbort("Expecting colon or period in the 3rd field of gfServer response");
	    }

	gfR->tStart = sqlUnsigned(word[3]); // e.g. 173515
	gfR->tEnd   = sqlUnsigned(word[4]); // e.g. 173586

	numHits     = sqlUnsigned(word[5]); // e.g. 14

	// Frustrated with weird little results with vastly exaggerated hit-score,
	// I have flattened that out so it maxes out at #tiles that could fit 
	// It seems to still work just fine. I am going to leave it for now.
	// One minor note, by suppressing extra scores for short exons,
	// it will not prefer alignments with the same number of hits, but more exons.
	if (!gH->complex) // dna xType
	    {
	    // maximum tiles that could fit in qSpan
	    int limit = ((gfR->qEnd - gfR->qStart) - 6)/5;  // stepSize=5
	    ++limit;  // for a little extra.
	    if (numHits > limit)
		numHits = limit;
	    }

	gfR->numHits = numHits;

	if (gH->complex)
	    {
	    gfR->tStrand = word[6][0];          // e.g. + or -
	    gfR->tFrame = sqlUnsigned(word[7]); // e.g. 0,1,2
	    if (!gH->isProt)
		{
		gfR->qFrame = sqlUnsigned(word[8]); // e.g. 0,1,2
		}
	    }
	else
	    {
	    gfR->tStrand = '+';  // dna search only on + target strand
	    }
	
        if (gH->complex)
            {
            char *s = netGetLongString(conn->fd);
            if (s == NULL)
                break;
            dyStringPrintf(gH->dbg,"%s<br>\n", s); //dumps out qstart1 tstart1 qstart2 tstart2 ...  
            freeMem(s);
            }

	slAddHead(&gH->gfList, gfR);
        }
    ++matchCount;
    }
slReverse(&gH->gfList);

unTranslateCoordinates(gH);  // convert back to untranslated coordinates
slSort(&gH->gfList, gfResultsCmp);  // sort by tStrand, chrom, tStart



struct qFrameResults
/* Information about hits on a genome assembly */
    {
    int maxGeneHits;    /* Highest gene hit-count */
    char *maxGeneChrom; /* Target Chrom for gene with max gene hits */
    int maxGeneTStart;  /* Target Start Coordinate for gene with max hits */  
    int maxGeneTEnd;    /* Target End Coordinate for gene with max hits*/
    int maxGeneExons;   /* Number of Exons in gene with max hits */
    char maxGeneTStrand;/* + or - TStrand for gene with max hits */ 
    };

int qFrame = 0;
int qFrameStart = 0;
int qFrameEnd = 0;

if (gH->complex && !gH->isProt)  // rnax, dnax
    {
    qFrameEnd = 2;
    }

struct qFrameResults r[3]; 

for(qFrame = qFrameStart; qFrame <= qFrameEnd; ++qFrame)
    {	    
    findBestGene(gH, qFrame);  // find best gene-like thing with most hits
    
    r[qFrame].maxGeneHits = gH->maxGeneHits;
    r[qFrame].maxGeneChrom = cloneString(gH->maxGeneChrom);
    r[qFrame].maxGeneTStart = gH->maxGeneTStart;
    r[qFrame].maxGeneTEnd = gH->maxGeneTEnd;
    r[qFrame].maxGeneExons = gH->maxGeneExons;
    r[qFrame].maxGeneTStrand = gH->maxGeneTStrand;

    }

// combine the results from all 3 qFrames

if (gH->complex && !gH->isProt)  // rnax, dnax
    {
    int biggestHit = -1;
    int bigQFrame = -1;

    // find the qFrame with the biggest hits
    for(qFrame = qFrameStart; qFrame <= qFrameEnd; ++qFrame)
	{	    
	if (r[qFrame].maxGeneHits > biggestHit)
	    {
	    bigQFrame = qFrame;
            biggestHit = r[qFrame].maxGeneHits;
	    }
	}

    // save combined final answers back in gH
    gH->maxGeneHits = 0;
    gH->maxGeneTStrand = r[bigQFrame].maxGeneTStrand;
    gH->maxGeneChrom   = cloneString(r[bigQFrame].maxGeneChrom);
    gH->maxGeneExons   = r[bigQFrame].maxGeneExons;
    gH->maxGeneTStart  = r[bigQFrame].maxGeneTStart;
    gH->maxGeneTEnd    = r[bigQFrame].maxGeneTEnd;

    for(qFrame = qFrameStart; qFrame <= qFrameEnd; ++qFrame)
	{

	// ignore frames that do not have same tStrand, chrom, and overlap with the best
	if (!(
	    (r[qFrame].maxGeneTStrand == r[bigQFrame].maxGeneTStrand) && 
	    sameOk(r[qFrame].maxGeneChrom, r[bigQFrame].maxGeneChrom) && 
	    // overlap start,end between this and bigQFrame
	    (
	       (r[qFrame].maxGeneTEnd > r[bigQFrame].maxGeneTStart) &&
	    (r[bigQFrame].maxGeneTEnd >    r[qFrame].maxGeneTStart)
	    )
	    ))
	    {
	    continue;  // incompatible with best result, skip it
	    }

	// Add total hits
	gH->maxGeneHits += r[qFrame].maxGeneHits;  // should be pretty accurate
	// Find biggest exon count
	if (gH->maxGeneExons < r[qFrame].maxGeneExons)   // often underestimates actual exon count.
	    {
	    gH->maxGeneExons = r[qFrame].maxGeneExons; 
	    }
	// Adjust tStart
	if (gH->maxGeneTStart > r[qFrame].maxGeneTStart)
	    {
	    gH->maxGeneTStart = r[qFrame].maxGeneTStart; 
	    }
	// Adjust tEnd
	if (gH->maxGeneTEnd < r[qFrame].maxGeneTEnd)
	    {
	    gH->maxGeneTEnd = r[qFrame].maxGeneTEnd; 
	    }
		
	}

    gH->maxGeneHits /= 3;  // average over 3 frames.

    char qStrand = (gH->queryRC ? '-' : '+');
    safef(gH->maxGeneStrand, sizeof gH->maxGeneStrand, "%c%c", qStrand, gH->maxGeneTStrand);

    }

gfDisconnect(&conn);
}

int findMinMatch(long genomeSize, boolean isProt)
// Return default minMatch for genomeSize,
// the expected number of occurrences of string length k 
// in random genome of size N = N/(4^k)
{
int alphaBetSize;
if (isProt)
    {
    alphaBetSize = 20;
    genomeSize = genomeSize / 3;
    }
else
    {
    alphaBetSize = 4;
    }
int k = 1;
double expected = genomeSize;
for (k=1; k<36; k++)
    {
    expected /= alphaBetSize;
    // Set this to .19 to allow 18bp searches on hg18 (no effect on hg38?).
    if (expected < .004)
	break;
    }
return k;
}

long findGenomeSize(char *database)
// get genomeSize from database.
{
struct sqlConnection *conn = hAllocConn(database);
char query[256];
sqlSafef(query, sizeof query, "select sum(size) from chromInfo");
long genomeSize = sqlQuickLongLong(conn, query);
hFreeConn(&conn);
if (genomeSize == 0)
    {
    warn("Genome Size not found for %s", database);
    genomeSize = 3272116950;  // substitute human genome size
    }
return genomeSize;
}

long findGenomeSizeFromHub(char *database)
// fetch genome size by adding up chroms from hub 2bit.
{
struct trackHubGenome *genome = trackHubGetGenome(database);

genome->tbf = twoBitOpen(genome->twoBitPath);

long genomeSize = 0;
struct twoBitIndex *index;
for (index = genome->tbf->indexList; index != NULL; index = index->next)
    {
    genomeSize += twoBitSeqSize(genome->tbf, index->name);
    }

twoBitClose(&genome->tbf);

return genomeSize;
}


int findGenomeParams(struct gfConnection *conn, struct serverTable *serve)
/* Send status message to server arnd report result.
 * Get tileSize stepSize and minMatch.
 */
{
char buf[256];
int ret = 0;

/* Put together command. */
gfBeginRequest(conn);
if (serve->isDynamic)
    sprintf(buf, "%s%s %s %s", gfSignature(), (serve->isTrans ? "transInfo" : "untransInfo"),
            conn->genome, conn->genomeDataDir);
else
    sprintf(buf, "%sstatus", gfSignature());
mustWriteFd(conn->fd, buf, strlen(buf));

for (;;)
    {
    if (netGetString(conn->fd, buf) == NULL)
	{
	long et = clock1000() - enteredMainTime;
	if (serve->isDynamic)
	    {
	    if (et > NET_TIMEOUT_MS)
		warn("the dynamic blat service is taking too long to respond, probably overloaded at this time, try again later.  Error reading status information from %s:%s",
		serve->host, serve->port);
	    else if (et < NET_QUICKEXIT_MS)
		warn("the dynamic blat service is returning an error immediately. it is probably overloaded at this time, try again later.  Error reading status information from %s:%s",
		serve->host, serve->port);
	    else
		warn("the dynamic blat service is returning an error at this time, try again later.  Error reading status information from %s:%s",
		serve->host, serve->port);
	    }
	else
	    {
	    warn("Error reading status information from %s:%s; gfServer maybe down or misconfigured, see system logs for details)",
             serve->host, serve->port);
	    }
	ret = -1;
        break;
	}
    if (sameString(buf, "end"))
        break;
    else
        {
	if (startsWith("tileSize ", buf))
	    {
            serve->tileSize = atoi(buf+strlen("tileSize "));
	    }
	if (startsWith("stepSize ", buf))
	    {
            serve->stepSize = atoi(buf+strlen("stepSize "));
	    }
	if (startsWith("minMatch ", buf))
	    {
            serve->minMatch = atoi(buf+strlen("minMatch "));
	    }
        }
    }
gfEndRequest(conn);
return(ret); 
}

void blatSeq(char *userSeq, char *organism, char *database, int dbCount)
/* Blat sequence user pasted in. */
{
if (isNotEmpty(cartOptionalString(cart, "measureTiming")))
    hgBlatTiming = perfTimerNew();   /* times the request; emitted as hgBlatData.timing */
FILE *f;
struct dnaSeq *seqList = NULL, *seq;
struct tempName pslTn, faTn;
int maxSingleSize, maxTotalSize, maxSeqCount;
char *genome, *db;
char *type = cgiString("type");
char *seqLetters = cloneString(userSeq);
struct serverTable *serve;
struct gfConnection *conn = NULL;
int oneSize, totalSize = 0, seqCount = 0;
boolean isTx = FALSE;
boolean isTxTx = FALSE;
boolean txTxBoth = FALSE;
struct gfOutput *gvo;
boolean qIsProt = FALSE;
enum gfType qType, tType;
struct hash *tFileCache = gfFileCacheNew();
// allGenomes ignores I'm Feeling Lucky for simplicity
boolean feelingLucky = cgiBoolean("Lucky") && !allGenomes;

char *xType = NULL; 

if (allGenomes)
    {
    db = database;
    genome = organism;
    }
else
    getDbAndGenome(cart, &db, &genome, oldVars);

char *output = cgiOptionalString("output");
boolean isJson= sameWordOk(output, "json");
boolean isPslRaw= sameWordOk(output, "pslRaw");


if ((!feelingLucky && !allGenomes && !isJson && !isPslRaw) || (autoBigPsl && feelingLucky))
    cartWebStart(cart, db, "%s (%s) BLAT Results",  trackHubSkipHubName(organism), trackHubSkipHubName(db));

seqList = faSeqListFromMemTextRaw(seqLetters);

/* Load user sequence and figure out if it is DNA or protein. */
if (sameWord(type, "DNA"))
    {
    isTx = FALSE;
    xType = "dna"; 
    }
else if (sameWord(type, "translated RNA"))
    {
    isTx = TRUE;
    isTxTx = TRUE;
    xType = "rnax"; 
    }
else if (sameWord(type, "translated DNA"))
    {
    isTx = TRUE;
    isTxTx = TRUE;
    txTxBoth = TRUE;
    xType = "dnax"; 
    }
else if (sameWord(type, "protein"))
    {
    isTx = TRUE;
    qIsProt = TRUE;
    xType = "prot"; 
    }
else  // BLAT's Guess
    {
    if (seqList)
	{
	isTx = !seqIsDna(seqList); // only tests first element, assumes the rest are the same type.
	if (isTx)
	    {
	    qIsProt = TRUE;
	    xType = "prot"; 
	    }
	else
	    {
	    xType = "dna"; 
	    }
	}
    }
if (isTx && !isTxTx)
    {
    for (seq = seqList; seq != NULL; seq = seq->next)
	{
	seq->size = aaFilteredSize(seq->dna);
	aaFilter(seq->dna, seq->dna);
	toUpperN(seq->dna, seq->size);
	}
    }
else
    {
    for (seq = seqList; seq != NULL; seq = seq->next)
	{
	seq->size = dnaFilteredSize(seq->dna);
	dnaFilter(seq->dna, seq->dna);
	toLowerN(seq->dna, seq->size);
	subChar(seq->dna, 'u', 't');
	}
    }

if (seqList != NULL && seqList->name[0] == 0)
    {
    freeMem(seqList->name);
    seqList->name = cloneString("YourSeq");
    }
trimUniq(seqList);


/* If feeling lucky only do the first one. */
if(feelingLucky && seqList != NULL)
    {
    seqList->next = NULL;
    }

/* Figure out size allowed. */
maxSingleSize = (isTx ? maxSingleSizeTx : maxSingleSizeDna);
maxTotalSize = maxSingleSize * 2.5;
#ifdef LOWELAB
maxSeqCount = 200;
#else
maxSeqCount = 25;
#endif
char *optionMaxSeqCount = cfgOptionDefault("hgBlat.maxSequenceCount", NULL);

if (isNotEmpty(optionMaxSeqCount))
   maxSeqCount = sqlSigned(optionMaxSeqCount);

/* Create temporary file to store sequence. */
trashDirFile(&faTn, "hgSs", "hgSs", ".fa");
faWriteAll(faTn.forCgi, seqList);

/* Create a temporary .psl file with the alignments against genome. */
trashDirFile(&pslTn, "hgSs", "hgSs", ".pslx");
f = mustOpen(pslTn.forCgi, "w");
gvo = gfOutputPsl(0, qIsProt, FALSE, f, FALSE, TRUE);


/* Strategy for calculating minMatchShown.
 Calculate the minimum size for filtering based on genome size.
 The expected numberof occurrences of q = n/(4^k)
 = N * pow(4,-k);  where N is genome size, and k is minimum size required.
 For protein, use 22 instead of 4.
 For human, a cutoff of 20, expected number < .003 or 0.3% 
 so the probability of getting it just by chance is low.
*/

int xlat;

serve = findServer(db, isTx);
/* Write header for extended (possibly protein) psl file. */
if (isTx)
    {
    if (isTxTx)
        {
	qType = gftDnaX;
	tType = gftDnaX;
        xlat = 3;
	}
    else
        {
	qType = gftProt;
	tType = gftDnaX;
        xlat = 1;
	}
    serve->tileSize = 4;
    serve->stepSize = 4;
    serve->minMatch = 3;
    }
else
    {
    qType = gftDna;
    tType = gftDna;
    serve->tileSize = 11;
    serve->stepSize = 5;
    serve->minMatch = 2;
    xlat = 1;
    }
pslxWriteHead(f, qType, tType);


long genomeSize = 3272116950;  // substitute human genome size

// Use with message about recommended length when using short query
// This is the minimum that can find anything at all.
int minSuggested = 0;

if (allGenomes)
    {
    minMatchShown = 0;
    }
else
    {
    #ifdef LOWELAB
    minMatchShown = 14;
    #else
    // read genome size
    if (trackHubDatabase(database))
	{
	genomeSize = findGenomeSizeFromHub(database);
	}
    else
	{
	genomeSize = findGenomeSize(database);
	}
    minMatchShown = findMinMatch(genomeSize, qType == gftProt);
    #endif
    if (allResults)
	minMatchShown = 0;

    conn = gfConnect(serve->host, serve->port, trackHubDatabaseToGenome(serve->db), serve->genomeDataDir);

    // read tileSize stepSize minMatch from server status
    findGenomeParams(conn, serve);

    int minLucky = (serve->minMatch * serve->stepSize + (serve->tileSize - serve->stepSize)) * xlat;

    minSuggested = max(minMatchShown,minLucky);
    }

perfTimerStep(hgBlatTiming, "prepare query");

int seqNumber = 0;
/* Loop through each sequence. */
for (seq = seqList; seq != NULL; seq = seq->next)
    {
    printf(" "); fflush(stdout);  /* prevent apache cgi timeout by outputting something */
    oneSize = realSeqSize(seq, !isTx);
    // Impose half the usual bot delay per sequence
    
    if (dbCount == 0 && issueBotWarning)
        {
        char *ip = getenv("REMOTE_ADDR");
        botDelayMessage(ip, botDelayMillis);
        }

    if (++seqCount > maxSeqCount)
        {
	warn("More than %d input sequences, stopping at %s<br>(see also: cgi-bin/hg.conf hgBlat.maxSequenceCount setting).",
	    maxSeqCount, seq->name);
	break;
	}
    if (oneSize > maxSingleSize)
	{
	warn("Sequence %s is %d letters long (max is %d), skipping. "
	    "See the <a target='_blank' href='../goldenPath/help/hgTracksHelp.html#blatLimits'>"
	    "BLAT input limits</a> for all limits and how to run larger jobs from the command line.",
	    seq->name, oneSize, maxSingleSize);
	continue;
	}
    if (oneSize < minSuggested)
        {
	warn("Warning: Sequence %s is only %d letters long (%d is the recommended minimum).<br><br>"
                "To search for short sequences in the browser window, use the <a href='hgTrackUi?%s=%s&db=%s&g=oligoMatch&oligoMatch=pack'>Short Sequence Match</a> track. "
                "You can also use our commandline tool <tt>findMotifs</tt> "
                "(see the <a target=_blank href='https://hgdownload.soe.ucsc.edu/downloads.html#utilities_downloads'>utilities download page</a>) to "
                "search for sequences on the entire genome.<br><br>"
                "For primers, you can use the <a href='hgPcr?%s=%s'>In-silico PCR</a> tool. In-silico PCR can search the entire genome or a set of "
                "transcripts. In the latter case, it can find matches that straddle exon/intron boundaries.<br><br>"
                "<a href='../contacts.html'>Contact us</a> for additional help using BLAT or its related tools.",
		seq->name, oneSize, minSuggested, cartSessionVarName(), cartSessionId(cart), database, cartSessionVarName(), cartSessionId(cart));
	// we could use "continue;" here to actually enforce skipping, 
	// but let's give the short sequence a chance, it might work.
	// minimum possible length = tileSize+stepSize, so mpl=16 for dna stepSize=5, mpl=10 for protein.
	if (qIsProt && oneSize < 1) // protein does not tolerate oneSize==0
	    continue;
	}
    totalSize += oneSize;
    if (totalSize > maxTotalSize)
        {
	warn("Sequence %s would take us over the %d letter limit, stopping here. "
	    "See the <a target='_blank' href='../goldenPath/help/hgTracksHelp.html#blatLimits'>"
	    "BLAT input limits</a> for all limits and how to run larger jobs from the command line.",
	     seq->name, maxTotalSize);
	break;
	}

    if (isTx)
	{
	gvo->reportTargetStrand = TRUE;
	if (isTxTx)
	    {
	    if (allGenomes)
		queryServer(serve->host, serve->port, db, seq, "transQuery", xType, TRUE, FALSE, FALSE, seqNumber,
                            serve->genomeDataDir);
	    else
		{
		gfAlignTransTrans(conn, serve->nibDir, seq, FALSE, 5, tFileCache, gvo, !txTxBoth);
		}
	    if (txTxBoth)
		{
		reverseComplement(seq->dna, seq->size);
		if (allGenomes)
		    queryServer(serve->host, serve->port, db, seq, "transQuery", xType, TRUE, FALSE, TRUE, seqNumber,
                                serve->genomeDataDir);
		else
		    {
		    gfAlignTransTrans(conn, serve->nibDir, seq, TRUE, 5, tFileCache, gvo, FALSE);
		    }
		}
	    }
	else
	    {
	    if (allGenomes)
		queryServer(serve->host, serve->port, db, seq, "protQuery", xType, TRUE, TRUE, FALSE, seqNumber,
                            serve->genomeDataDir);
	    else
		{
		gfAlignTrans(conn, serve->nibDir, seq, 5, tFileCache, gvo);
		}
	    }
	}
    else
	{
	if (allGenomes)
	    queryServer(serve->host, serve->port, db, seq, "query", xType, FALSE, FALSE, FALSE, seqNumber,
                        serve->genomeDataDir);
	else
	    {
	    gfAlignStrand(conn, serve->nibDir, seq, FALSE, minMatchShown, tFileCache, gvo);
	    }
	reverseComplement(seq->dna, seq->size);
	if (allGenomes)
	    queryServer(serve->host, serve->port, db, seq, "query", xType, FALSE, FALSE, TRUE, seqNumber,
                        serve->genomeDataDir);
	else
	    {
	    gfAlignStrand(conn, serve->nibDir, seq, TRUE, minMatchShown, tFileCache, gvo);
	    }
	}
    gfOutputQuery(gvo, f);
    ++seqNumber;
    }
carefulClose(&f);
perfTimerStep(hgBlatTiming, "run BLAT");

if (!allGenomes)
    {
    /* Remember the trash result files so the Table view's "Old BLAT result page" link can
     * re-render the classic hyperlink view from them within this session without re-running BLAT
     * (see doOldPageReopen).  These are just short paths; the query sequence is not stored. */
    cartSetString(cart, "blatPslFile", pslTn.forCgi);
    cartSetString(cart, "blatFaFile", faTn.forCgi);
    /* Remember the db/organism the search actually ran against, so a later blatReopen renders with
     * the right assembly even if the cart's current db has since drifted (e.g. the user searched a
     * different assembly in between).  The trash PSLs carry this assembly's chrom names. */
    cartSetString(cart, "blatDb", serve->db);
    cartSetString(cart, "blatOrganism", organism);
    cartSetInt(cart, "blatMinMatch", minMatchShown);
    showAliPlaces(pslTn.forCgi, faTn.forCgi, NULL, serve->db, qType, tType,
              organism, feelingLucky);
    }

if ((!feelingLucky && !allGenomes) || (autoBigPsl && feelingLucky))
    cartWebEnd();

gfFileCacheFree(&tFileCache);
}

void askForSeq(char *organism, char *db)
/* Put up a little form that asks for sequence.
 * Call self.... */
{
/* ignore struct serverTable* return, but can error out if not found */
findServer(db, FALSE);

char *userSeq = NULL;
char *type = NULL;

printNewFormBanner();

printf(
"<FORM ACTION=\"../cgi-bin/hgBlat\" METHOD=\"POST\" ENCTYPE=\"multipart/form-data\" NAME=\"mainForm\">\n"
"<H2>BLAT Search Genome</H2>\n");
cartSaveSession(cart);
puts("\n");
puts("<INPUT TYPE=HIDDEN NAME=changeInfo VALUE=\"\">\n");
puts("<TABLE class='hgBlatTable' BORDER=0 WIDTH=80>\n");
printf("<TR>\n");
printf("<TD ALIGN=CENTER style='overflow:hidden;white-space:nowrap;'><label for='genomeSearch'>Genome:</label>");
printf(" <INPUT TYPE=CHECKBOX id=allGenomes NAME=allGenomes VALUE=\"\">");
printf(" <label for='allGenomes'> Search all genomes</label>");
printf("</TD>");

printf("<TD ALIGN=CENTER>Assembly:</TD>");
printf("<TD ALIGN=CENTER><label for='type'>Query type:</label></TD>");
printf("<TD ALIGN=CENTER><label for='sort'>Sort output:</label></TD>");
printf("<TD ALIGN=CENTER><label for='output'>Output type:</label></TD>");
printf("<TD ALIGN=CENTER>&nbsp;</TD>");
printf("</TR>\n");

printf("<TR>\n");
printf("<TD class='searchCell' ALIGN=CENTER>\n");
// hgBlat requires this <input> be created to go along with form submission, we
// will change it when a genome is selected in the search bar
printf("<input name='db' value='%s' type='hidden'></input>\n", db);
jsIncludeAutoCompleteLibs();
char *searchBarId = "genomeSearch";
printGenomeSearchBar(searchBarId, "Search any species, genome or assembly name", NULL, TRUE, NULL, NULL);
jsInlineF(
    "setupGenomeSearchBar({\n"
    "    inputId: '%s',\n"
    "    onSelect: function(item) {\n"
    "        let db = dbFromRecentItem(item);\n"
    "        document.mainForm.db.value = db;\n"
    "        document.mainForm.submit();\n"
    "    }\n"
    "});\n"
    , searchBarId
);
printf("</TD>\n");
printf("<TD id='genomeLabel' class='searchCell' ALIGN=CENTER>\n");
char *dbLabel = getCurrentGenomeLabel(db);
printf("%s\n", dbLabel);
printf("</TD>\n");
printf("<TD ALIGN=CENTER>\n");
if (orgChange)
    type = cartOptionalString(cart, "type");
cgiMakeDropListClassWithIdStyleAndJavascript("type", "type", typeList, ArraySize(typeList), type, "normalText", NULL, NULL);
printf("</TD>\n");
printf("<TD ALIGN=CENTER>\n");
cgiMakeDropListClassWithIdStyleAndJavascript("sort", "sort", pslSortList, ArraySize(pslSortList), cartOptionalString(cart, "sort"), "normalText", NULL, NULL);
printf("</TD>\n");
printf("<TD ALIGN=CENTER>\n");
cgiMakeDropListClassWithIdStyleAndJavascript("output", "output", outputList, ArraySize(outputList), cartOptionalString(cart, "output"), "normalText", NULL, NULL);
printf("</TD>\n");
printf("</TR>\n<TR>\n");
userSeq = cartUsualString(cart, "userSeq", "");
printf("<TD COLSPAN=5 ALIGN=CENTER>\n");
htmlPrintf("<TEXTAREA NAME=userSeq id=userSeq aria-label='Paste in a query sequence' ROWS=14 COLS=140>%s</TEXTAREA>\n", userSeq);
printf("</TD>\n");
printf("</TR>\n");

printf("<TR>\n");
printf("<TD COLSPAN=1 ALIGN=CENTER style='overflow:hidden;white-space:nowrap;font-size:0.9em'>\n");
cgiMakeCheckBoxWithId("allResults", allResults, "allResults");
printf("<label for='allResults'>All Results (no minimum matches)</label>");
printf("</TD>\n");

printf("<TD COLSPAN=1 ALIGN=CENTER style='overflow:hidden;white-space:nowrap;font-size:0.9em'>\n");
printf("<label for='autoRearr'>");
cgiMakeCheckBoxWithId("autoRearr", autoRearr, "autoRearr");
printf("<span> Optimize Display for Rearrangements </span>");
printf("</label>");
printInfoIcon("<b>Rearrangement display</b> (aka 'snakes' tracks) can show "
"duplications of the query sequence using multiple lines, "
"with connecting lines between fragments. It can also "
"better display inversions. See the "
"<a href='/goldenPath/help/chain.html#rearrangement'>"
"snakes documentation"
"</a> for more "
"details. You can switch this on or off from the BLAT track configuration "
"page by checking the <b>Rearrangement display</b> box.");
printf("</TD>\n");

printf("<TD COLSPAN=4 style='text-align:right'>\n");
printf("<INPUT style=' font-size:1.0em; width:100px' TYPE=SUBMIT NAME=Submit VALUE=Submit>\n");
printf("<INPUT style='font-size:1.0em' TYPE=SUBMIT NAME=Lucky VALUE=\"I'm feeling lucky\">\n");
printf("<INPUT style='font-size:1.0em' TYPE=SUBMIT NAME=Clear VALUE=Clear>\n");
printf("</TD>\n");
printf("</TR>\n");

printf("<TR>\n"); 
puts("<TD COLSPAN=5 WIDTH=\"100%\">\n" 
    "Paste in a query sequence to find its location in the\n"
    "genome. Multiple sequences may be searched \n"
    "if separated by lines starting with '>' followed by the sequence name.\n"
    "</TD>\n"
    "</TR>\n"
);

puts("<TR><TD COLSPAN=5 WIDTH=\"100%\">\n"); 
puts("<BR><B>File Upload:</B> ");
puts("Rather than pasting a sequence, you can choose to upload a text file containing "
	 "the sequence.<BR>");
puts("<label>Upload sequence: <INPUT TYPE=FILE NAME=\"seqFile\"></label>");
puts(" <INPUT TYPE=SUBMIT Name=Submit VALUE=\"Submit file\"><P>\n");
printf("%s", 
"<P>Only DNA sequences of 75,000 or fewer bases and protein or translated \n"
"sequence of 10,000 or fewer letters will be processed.  Up to 25 sequences\n"
"can be submitted at the same time. The total limit for multiple sequence\n"
"submissions is 187,500 bases or 25,000 letters.<br> A valid example "
"is <tt>GTCCTCGGAACCAGGACCTCGGCGTGGCCTAGCG</tt> (human SOD1).\n</P>\n");

printf("%s", 
"<P>The <b>Search all</b> checkbox allows you to search all genomes at the same time. "
"Search all is only available for default assemblies and attached hubs with dedicated BLAT servers. "
"The new dynamic BLAT servers are not supported, and they are noted as skipped in the output. "
"<b>See our <a href='/FAQ/FAQblat.html#blat9'>BLAT All FAQ</a> for more information.</b>\n"
);

printf("<P>The <b>All Results</b> checkbox disables minimum matches filtering so all results are seen." 
" For example, with a human dna search, 20 is minimum matches required, based on the genome size, to filter out lower-quality results.\n"
"This checkbox can be useful with short queries and with the tiny genomes of microorganisms. \n"
);

printf("<P>If you are interested in programmatic BLAT use,"
" see our <a href=\"/FAQ/FAQblat.html#blat14\">BLAT FAQ</a>.</P>\n"
);

if (hgPcrOk(db))
    printf("<P>For locating PCR primers, use <A HREF=\"../cgi-bin/hgPcr?db=%s\">In-Silico PCR</A>"
           " for best results instead of BLAT. " 
           "To search for short sequences &lt; 20bp only in the sequence shown on the Genome Browser, "
           "use our <a href='hgTrackUi?%s=%s&db=%s&g=oligoMatch&oligoMatch=pack'>Short Sequence Match</a> track. "
           "If you are using the command line and want to search the entire genome, try our command line tool <tt>findMotifs</tt>, from the "
           "<a target=_blank href='https://hgdownload.soe.ucsc.edu/downloads.html#utilities_downloads'>utilities download page</a>.</p>",
           db, cartSessionVarName(), cartSessionId(cart), db);
puts("</TD></TR></TABLE>\n");



printf("</FORM>\n");

webNewSection("About BLAT");
printf( 
"<P>BLAT on DNA is designed to\n"
"quickly find sequences of 95%% and greater similarity of length 25 bases or\n"
"more.  It may miss more divergent or shorter sequence alignments.  It will find\n"
"perfect sequence matches of 20 bases.\n"
"BLAT on proteins finds sequences of 80%% and greater similarity of length 20 amino\n"
"acids or more.  In practice DNA BLAT works well on primates, and protein\n"
"BLAT on land vertebrates."
);


printf("%s",
"\n</P><P>BLAT is not BLAST.  DNA BLAT works by keeping an index of the entire genome\n"
"in memory.  The index consists of all overlapping 11-mers stepping by 5 except for\n"
"those heavily involved in repeats.  The index takes up about\n"
"2 gigabytes of RAM.  RAM can be further reduced to less than 1 GB by increasing step size to 11.\n"
"The genome itself is not kept in memory, allowing\n"
"BLAT to deliver high performance on a reasonably priced Linux box.\n"
"The index is used to find areas of probable homology, which are then\n"
"loaded into memory for a detailed alignment. Protein BLAT works in a similar\n"
"manner, except with 4-mers rather than 11-mers.  The protein index takes a little\n"
"more than 2 gigabytes.</P>\n"
"<P>BLAT was written by <A HREF=\"mailto:kent@soe.ucsc.edu\">Jim Kent</A>.\n"
"Like most of Jim's software, interactive use on this web server is free to all.\n"
"Sources and executables to run batch jobs on your own server are available free\n"
"for academic, personal, and non-profit purposes.  Non-exclusive commercial\n"
"licenses are also available. See the \n"
"<A HREF=\"http://www.kentinformatics.com\" TARGET=_blank>Kent Informatics</A>\n"
"website for details.</P>\n"
"\n"
"<P>For more information on the graphical version of BLAT, click the Help \n"
"button on the top menu bar");
printf(" or see the Genome Browser <A HREF=\"../FAQ/FAQblat.html\">FAQ</A>. </P> \n"
"<P>Kent WJ. <a href=\"https://genome.cshlp.org/content/12/4/656.abstract\" \n"
"target=_blank>BLAT - the BLAST-like alignment tool</a>. \n" 
"Genome Res. 2002 Apr;12(4):656-64. PMID: 11932250</p>");

}

void fakeAskForSeqForm(char *organism, char *db)
/* Put up a hidden form that asks for sequence.
 * Call self.... */
{
char *userSeq = NULL;
char *type = NULL;
char *sort = NULL;
char *output = NULL;

printf("<FORM ACTION=\"../cgi-bin/hgBlat\" METHOD=\"POST\" ENCTYPE=\"multipart/form-data\" NAME=\"mainForm\">\n");
cartSaveSession(cart);
htmlPrintf("<INPUT TYPE=HIDDEN NAME=org VALUE=\"%s|attr|\">\n", organism);
printf("<INPUT TYPE=HIDDEN NAME=db VALUE=\"%s\">\n", db);
// all four come from the cart (user input) and go into value="" attributes; escape (XSS)
type = cartUsualString(cart, "type", "");
printf("<INPUT TYPE=HIDDEN NAME=type VALUE=\"%s\">\n", htmlEncode(type));
sort = cartUsualString(cart, "sort", "");
printf("<INPUT TYPE=HIDDEN NAME=sort VALUE=\"%s\">\n", htmlEncode(sort));
output = cartUsualString(cart, "output", "");
printf("<INPUT TYPE=HIDDEN NAME=output VALUE=\"%s\">\n", htmlEncode(output));
userSeq = cartUsualString(cart, "userSeq", "");
printf("<INPUT TYPE=HIDDEN NAME=userSeq VALUE=\"%s\">\n", htmlEncode(userSeq));
printf("<INPUT TYPE=HIDDEN NAME=Submit VALUE=submit>\n"); 
printf("</FORM>\n");
}

static void blatFormJsonList(struct jsonWrite *jw, char *name, char *list[], int count)
/* Write a JSON array of the strings in list, for a dropdown in the JS-built form. */
{
jsonWriteListStart(jw, name);
int i;
for (i = 0;  i < count;  ++i)
    jsonWriteString(jw, NULL, list[i]);
jsonWriteListEnd(jw);
}

void askForSeqJs(char *organism, char *db)
/* "New form" mode: emit the real <form> plus an inline hgBlatFormData object and an empty
 * container, and let hgBlat.js build the controls inside that form.  Mirrors how showAliPlacesTable
 * feeds the results page, and reuses hgBlat.js's stylesheet so both pages look alike - including
 * the gold page-title bar, which is the framework's own #sectTtl styled by .subheadingBar.
 *
 * The controls hgBlat.js builds are ordinary named form fields, so the browser serializes them
 * itself (the file input included) and Submit / Lucky / Clear stay plain submit buttons handled by
 * the same C code as the classic form.  Nothing is mirrored into a shadow form on submit. */
{
/* ignore struct serverTable* return, but can error out if not found */
findServer(db, FALSE);

printf("<form action=\"../cgi-bin/hgBlat\" method=\"POST\" enctype=\"multipart/form-data\" "
       "name=\"mainForm\">\n");
cartSaveSession(cart);
printf("<input type='hidden' name='changeInfo' value=''>\n");
/* Set by the genome search bar's onSelect below, which then submits to reload in the new db. */
printf("<input type='hidden' name='db' value='%s'>\n", db);

/* The genome/assembly picker is the shared search bar from web.c, with its real autocomplete over
 * every species and assembly.  It is emitted here and relocated into the layout by hgBlat.js, so
 * the picker and its wiring stay in one place instead of being reimplemented in the new form. */
printf("<div id='blatGenomeHolder'>\n");
jsIncludeAutoCompleteLibs();
char *searchBarId = "genomeSearch";
printGenomeSearchBar(searchBarId, "Search any species, genome or assembly name", NULL, TRUE, NULL, NULL);
printf("</div>\n");
/* Unlike the classic form (and hgPcr/hgTables/hgVai/hgLiftOver/hgCustom, which must reload to
 * rebuild db-dependent menus), nothing here needs a round trip on genome change: the label is
 * updated by setupGenomeSearchBar itself, and blatFormSetDb() updates the hidden db field and the
 * db-bearing sidebar links in place.  So no submit() - picking a genome no longer reloads. */
/* setupGenomeSelector is the combobox version of setupGenomeSearchBar - same config, caret inside
 * the field, common assemblies as pills underneath.  Swapping the two function names is the whole
 * change, so the other CGIs on the old widget can move over one at a time. */
jsInlineF(
    "setupGenomeSelector({\n"
    "    inputId: '%s',\n"
    "    onSelect: function(item) {\n"
    "        blatFormSetDb(dbFromRecentItem(item));\n"
    "    }\n"
    "});\n"
    , searchBarId
);

printf("<div id='blatFormBox' class='gbApp'></div>\n");
printf("</form>\n");

webIncludeResourceFile("gbModern.css");   // shared house-style components (.gbPill, .gbCard, ...)
webIncludeResourceFile("hgBlat.css");
jsIncludeFile("hgBlat.js", NULL);

struct jsonWrite *jw = jsonWriteNew();
jsonWriteObjectStart(jw, NULL);
jsonWriteString(jw, "db", trackHubSkipHubName(db));
jsonWriteString(jw, "organism", trackHubSkipHubName(organism));
/* Shown as the search bar's own contents rather than in a separate "Current genome:" line: the bar
 * is wide enough for the full assembly description, and setupGenomeSearchBar keeps it up to date as
 * the user picks a different one. */
jsonWriteString(jw, "dbLabel", getCurrentGenomeLabel(db));
jsonWriteString(jw, "userSeq", cartUsualString(cart, "userSeq", ""));
blatFormJsonList(jw, "types", typeList, ArraySize(typeList));
jsonWriteString(jw, "type", cartUsualString(cart, "type", typeList[0]));
/* Sort and output have no dropdown on this page - hgBlat.js submits them as hidden fields, so the
 * request is unchanged.  They are pinned to the defaults rather than read from the cart: with no
 * control to change them, a stale cart value (say output=psl left over from the classic form) would
 * otherwise be stuck for the rest of the session with no way for the user to get back. */
jsonWriteString(jw, "sort", pslSortList[0]);      /* "query,score" */
jsonWriteString(jw, "output", outputList[0]);     /* "hyperlink" */
jsonWriteBoolean(jw, "allResults", allResults);
jsonWriteBoolean(jw, "autoRearr", autoRearr);
jsonWriteBoolean(jw, "allGenomes", allGenomes);
/* "Keep results" only means something on a machine configured to clear earlier BLAT result tracks.
 * With blatOldTracks at its "keep" default, or at "hide", there is nothing to opt out of, so the
 * checkbox is not shown at all.  hgc.c (buildBigPsl) is what acts on blatKeepResults. */
jsonWriteBoolean(jw, "showKeepResults",
                 sameString(cfgOptionDefault("blatOldTracks", "keep"), "delete"));
jsonWriteBoolean(jw, "keepResults", cartUsualBoolean(cart, "blatKeepResults", FALSE));
/* "Keep only last search" checkbox (RM #38086): the inverse framing - results accumulate by
 * default (the current public behavior) and checking the box opts into removing earlier BLAT
 * result tracks on each new search.  Gated by its own hg.conf setting, independent of
 * blatOldTracks above; hgc.c (buildBigPsl) is what acts on blatOnlyLatest. */
jsonWriteBoolean(jw, "showOnlyLatest",
    sameString(cfgOptionDefault("blatOnlyLatestCheckbox", "off"), "on"));
jsonWriteBoolean(jw, "onlyLatest", cartUsualBoolean(cart, "blatOnlyLatest", FALSE));
/* The enforced per-sequence limits, so the character counter shows the right cap per query type. */
jsonWriteNumber(jw, "maxSingleDna", maxSingleSizeDna);
jsonWriteNumber(jw, "maxSingleTx", maxSingleSizeTx);
/* The example is fetched on demand rather than inlined: it is a real 2.5 kb sequence, which would
 * otherwise be embedded in every page load of the form just to serve the few users who click
 * "Load example".  The sequence is a window over two PTP4A3 exons that is also carried by an alt
 * haplotype and a fix patch of chr8, so the results table shows the alt/fix rows and their
 * explanatory icons rather than a single boring hit. */
jsonWriteString(jw, "exampleUrl", "../goldenPath/help/blatExample.fa");
jsonWriteString(jw, "exampleLabel", "Load example");
jsonWriteString(jw, "exampleTitle", "Fill the box with an example query: "
    "2.5 kb of the human PTP4A3 gene.");
/* Same "similar tools" links the classic page offered, so the sidebar isn't a set of dead links.
 * These carry $DB$ rather than a baked-in db: picking a genome no longer reloads the page, so
 * blatFormSetDb() re-expands them against the newly chosen assembly.
 *
 * Deliberately NOT gated on hgPcrOk() the way the classic form was.  That test can only be made for
 * the assembly the page happened to load with, so on a page where the genome can be changed without
 * a round trip it goes stale immediately: loading on an assembly without a PCR server would hide
 * these links for the rest of the session, even after switching to hg38.  hgPcr reports an
 * unsupported assembly perfectly well itself, so an occasionally-unsupported link beats a link that
 * silently disappears. */
jsonWriteString(jw, "pcrUrlTpl", "../cgi-bin/hgPcr?db=$DB$");
jsonWriteStringf(jw, "oligoMatchUrlTpl", "hgTrackUi?%s=%s&db=$DB$&g=oligoMatch&oligoMatch=pack",
                 cartSessionVarName(), cartSessionId(cart));
/* Link back to the classic form.  blatNewForm is a cart variable (defaulting to the hg.conf
 * setting), so this is a per-user opt-out rather than a machine-wide switch. */
jsonWriteStringf(jw, "classicUrl", "hgBlat?blatNewForm=0&%s=%s&db=%s",
                 cartSessionVarName(), cartSessionId(cart), db);
jsonWriteObjectEnd(jw);
jsInlineF("var hgBlatFormData = %s;\n", jw->dy->string);
jsonWriteFree(&jw);
}

void hideWeakerOfQueryRcPairs(struct genomeHits* gH1)
/* hide the weaker of the pair of rc'd query results
 * so users sees only one strand with the best gene hit.
 * Input must be sorted already into the pairs. */
{
struct genomeHits* gH2 = NULL;
for (;gH1; gH1 = gH2->next)
    {
    gH2 = gH1->next;
    if (!gH2)
	errAbort("Hiding weaker of pairs found one without sibling.");
    if (!((gH1->seqNumber == gH2->seqNumber) && sameString(gH1->db, gH2->db) && (gH1->queryRC != gH2->queryRC)))
	errAbort("Error matching pairs, sibling does not match seqNumber and db.");
    // check if one or the other had an error
    if (gH1->error && gH2->error)
	gH2->hide = TRUE;  // arbitrarily
    else if (gH1->error && !gH2->error)
	gH1->hide = TRUE;
    else if (!gH1->error && gH2->error)
	gH2->hide = TRUE;
    else  // keep the best scoring of the pair, hide the other
	{
	if (gH2->maxGeneHits > gH1->maxGeneHits)
	    gH1->hide = TRUE;
	else
	    gH2->hide = TRUE;
	}
    }
}

void changeMaxGenePositionToPositiveStrandCoords(struct genomeHits *gH)
/* convert negative strand coordinates to positive strand coordinates if TStrand=='-' */
{
for (;gH; gH = gH->next)
    {
    if (gH->hide)
	continue;
    if (gH->error)
	continue;
    if (gH->maxGeneTStrand == '-')  // convert to pos strand coordinates
	{
	int chromSize = 0;
	char temp[1024];
	safef(temp, sizeof temp, "%s", "");
	if (trackHubDatabase(gH->db))  // if not hub db, make sure it is the default assembly.
	    {

	    struct chromInfo *ci = trackHubMaybeChromInfo(gH->db, gH->maxGeneChrom);
	    if (ci)
		chromSize = ci->size;
	    else
		{
		warn("chromosome %s missing from %s .2bit (%s).", gH->maxGeneChrom, gH->db, gH->genome);
		safef(temp, sizeof temp, "chromosome %s missing from %s .2bit.", gH->maxGeneChrom, gH->db);
		}
	    }
	else
	    {
	    struct sqlConnection *conn = hAllocConn(gH->db);
	    char query[256];
	    sqlSafef(query, sizeof query, "select size from chromInfo where chrom='%s'", gH->maxGeneChrom);
	    chromSize = sqlQuickNum(conn, query);
	    hFreeConn(&conn);
	    if (chromSize == 0)
		{
		warn("chromosome %s missing from %s.chromInfo (%s)", gH->maxGeneChrom, gH->db, gH->genome);
		safef(temp, sizeof temp, "chromosome %s missing from %s.chromInfo", gH->maxGeneChrom, gH->db);
		}
	    }
	if (chromSize == 0)
	    {
	    gH->error = TRUE;
	    gH->networkErrMsg = cloneString(temp);
	    }
	else
	    {
	    gH->maxGeneChromSize = chromSize;
	    int tempTStart = gH->maxGeneTStart;
	    gH->maxGeneTStart = chromSize - gH->maxGeneTEnd;
	    gH->maxGeneTEnd   = chromSize - tempTStart;
	    }
	}
    }
}

void printDebugging()
/* print detailed gfServer response info  */
{
struct genomeHits *gH;
printf("<PRE>\n");
for (gH = pfdDone; gH; gH = gH->next)
    {
    if (gH->hide) // hide weaker of pairs for dna and dnax with reverse-complimented queries.
	    continue;
    if (gH->error)
	printf("%s %s %s %s %d %s %s\n", 
	    gH->faName, gH->genome, gH->db, gH->networkErrMsg, gH->queryRC, gH->type, gH->xType);
    else
	{
	int tStart = gH->maxGeneTStart;
	int tEnd = gH->maxGeneTEnd;
	// convert back to neg strand coordinates for debug display
	if (gH->complex && (gH->maxGeneTStrand == '-'))
	    {
	    int tempTStart = tStart;
	    tStart = gH->maxGeneChromSize - tEnd;
	    tEnd   = gH->maxGeneChromSize - tempTStart;
	    }
	printf("%s %s %s %s %d %d %s %s %d %d\n", 
	    gH->faName, gH->genome, 
	    gH->db, 
	    gH->maxGeneChrom, gH->maxGeneHits, gH->queryRC, gH->type, gH->xType, tStart, tEnd);
	printf("%s", gH->dbg->string);

	struct gfResult *gfR = NULL;
	for(gfR=gH->gfList; gfR; gfR=gfR->next)
	    {
	    printf("(%3d)\t%4d\t%4d\t%s\t(%3d)\t%9d\t%9d\t%3d\t",
		(gfR->qEnd-gfR->qStart), 
	    gfR->qStart, gfR->qEnd, gfR->chrom, 
		(gfR->tEnd-gfR->tStart), 
	    gfR->tStart, gfR->tEnd, gfR->numHits);

	    if (gH->complex)
		{
		printf("%c\t%d\t", gfR->tStrand, gfR->tFrame);
		if (!gH->isProt)
		    {
		    printf("%d\t", gfR->qFrame);
		    }
		}
	    printf("\n");
	    }
	}
    printf("\n");

    }
printf("</PRE>\n");
}


/* LEGACY (see /hive/groups/browser/redmineNotes/37893/): new "Share a link" links no longer save a
 * session - they carry the trash .pslx/.fa basenames and reopen via doTrashShareReopen (no session,
 * no sessionData; they expire when trash is cleaned).  This ?u=&s= session path is kept only so any
 * old session-based links still open.  A separate longer-lived (~6-12 month) auto-expiring anonymous
 * trash tier, for links that should outlive normal trash, is still wanted later (see the
 * edit-kent-code skill note "Trash lifetime & durable anonymous storage"). */
static void orderQuerySeqs(struct dnaSeq **pSeqList, char *order)
/* Put the query sequences in the order of the uploaded FASTA, as hgc's buildBigPsl stored it on the
 * results track's line (blatQueryOrder: space-separated, cgiEncoded names).  Sequences not named
 * there keep their order, after the others.  A track made before that setting has none (NULL). */
{
if (isEmpty(order))
    return;
struct dnaSeq *ordered = NULL;
char *dupe = cloneString(order), *word, *s = dupe;
while ((word = nextWord(&s)) != NULL)
    {
    cgiDecode(word, word, strlen(word));
    struct dnaSeq *seq;
    for (seq = *pSeqList; seq != NULL; seq = seq->next)
        if (sameString(seq->name, word))
            break;
    if (seq != NULL)
        {
        slRemoveEl(pSeqList, seq);
        slAddHead(&ordered, seq);
        }
    }
freeMem(dupe);
slReverse(&ordered);
*pSeqList = slCat(ordered, *pSeqList);
}

static void showBigPslResults(char *database, char *organism, char *bbFile, struct trackDb *ctTdb)
/* Rebuild the Table view from the bigPsl file of a BLAT results custom track, without re-running
 * BLAT.  The query sequences come from the bigPsl file too.  bbFile must already be checked to be
 * a server file (trash or session data); NULL or a missing file says the results are gone.  ctTdb
 * is the custom track if known, for the "Rename" and "Delete track" buttons. */
{
cartWebStart(cart, database, "%s (%s) BLAT Results",
    trackHubSkipHubName(organism), trackHubSkipHubName(database));
if (bbFile == NULL || !fileExists(bbFile))
    {
    printf("<p>These BLAT results are no longer available. The custom track that "
           "stored them has expired or been removed. Please run a new "
           "<a href=\"hgBlat\">BLAT search</a>.</p>\n");
    cartWebEnd();
    return;
    }
struct dnaSeq *querySeqs = NULL;
struct psl *pslList = pslListFromBigPslFile(bbFile, &querySeqs);
if (ctTdb != NULL)
    orderQuerySeqs(&querySeqs, trackDbSetting(ctTdb, "blatQueryOrder"));
if (pslList == NULL)
    {
    printf("<p>These BLAT results contained no alignments.</p>\n");
    cartWebEnd();
    return;
    }
/* The track holds every hit, and carries the search's minimum score as its filter. */
struct psl *keptList = NULL, *hit, *nextHit;
for (hit = pslList; hit != NULL; hit = nextHit)
    {
    nextHit = hit->next;
    if (hit->match >= blatBigPslMin)
        slAddHead(&keptList, hit);
    else
        pslFree(&hit);
    }
slReverse(&keptList);
pslList = keptList;
if (pslList == NULL)
    {
    printf("<p>Sorry, no matches found (with a score of at least %d).</p>\n", blatBigPslMin);
    cartWebEnd();
    return;
    }
pslSortListByVar(&pslList, cartUsualString(cart, "sort", pslSortList[0]));

struct subText *subList = NULL;
struct sqlConnection *locusConn = blatLocusConn(database, &subList);

char uiState[64];
safef(uiState, sizeof uiState, "%s=%s", cartSessionVarName(), cartSessionId(cart));
printBlatResultsApp(pslList, database, organism, hgTracksName(), hgcName(),
    NULL, NULL, NULL, uiState, "", locusConn, subList, ctTdb, querySeqs);
dnaSeqFreeList(&querySeqs);
cartWebEnd();
}

static void doShareReopen(char *database, char *organism)
/* Rebuild the Table view for an OLD shared link (?u=&s=) from the durable bigPsl custom track that
 * was saved with the session.  The custom track (and its bigBed file) is kept alive by
 * refreshNamedSessionCustomTracks for as long as the shared session exists, so this is durable. */
{
char *bbFile = blatFindPinnedBigPsl(cart);
/* The BLAT results track of the session that holds this file, for Rename and Delete. */
struct trackDb *ctTdb = NULL;
if (bbFile != NULL)
    {
    struct customTrack *ct, *ctList = customTracksParseCart(database, cart, NULL, NULL);
    for (ct = ctList; ct != NULL; ct = ct->next)
        if (ct->tdb != NULL && blatIsResultTrack(ct->tdb)
        &&  sameOk(trackDbSetting(ct->tdb, "bigDataUrl"), bbFile))
            {
            ctTdb = ct->tdb;
            break;
            }
    }
showBigPslResults(database, organism, bbFile, ctTdb);
}

/* Track line setting of a BLAT results custom track: the ids it had before it was renamed with
 * "Rename BLAT Track", comma-separated, oldest first.  A custom track's id is made from its name, so
 * a "Back to BLAT results" link or a bookmark made before a rename names an id that no track has
 * any more; doCtReopen finds the track by this list. */
#define BLAT_FORMER_IDS "blatFormerIds"
/* At most this many former ids are kept, the newest. */
#define BLAT_FORMER_IDS_MAX 20

static boolean blatHasFormerId(struct trackDb *tdb, char *ctName)
/* Return TRUE if ctName is one of the ids tdb had before a rename. */
{
struct slName *ids = slNameListFromComma(trackDbSetting(tdb, BLAT_FORMER_IDS));
boolean found = slNameInList(ids, ctName);
slFreeList(&ids);
return found;
}

static void blatSetFormerIds(struct trackDb *tdb, char *drop, char *add)
/* Change the former ids of tdb: remove drop, and if add is non-NULL, append it as the newest.  The
 * caller saves the track list (customTracksSaveCart). */
{
struct slName *id, *ids = slNameListFromComma(trackDbSetting(tdb, BLAT_FORMER_IDS));
struct slName *keep = NULL;
for (id = ids; id != NULL; id = id->next)
    if (differentString(id->name, drop) && (add == NULL || differentString(id->name, add)))
        slNameAddHead(&keep, id->name);
if (add != NULL)
    slNameAddHead(&keep, add);
slReverse(&keep);
int skip = slCount(keep) - BLAT_FORMER_IDS_MAX;
struct dyString *dy = dyStringNew(0);
for (id = keep; id != NULL; id = id->next, skip--)
    if (skip <= 0)
        {
        if (dy->stringSize > 0)
            dyStringAppendC(dy, ',');
        dyStringAppend(dy, id->name);
        }
/* trackDbSetting above has made the settings hash, which saveTdbLine writes. */
if (dy->stringSize > 0)
    hashReplace(tdb->settingsHash, BLAT_FORMER_IDS, dyStringCannibalize(&dy));
else
    {
    hashMayRemove(tdb->settingsHash, BLAT_FORMER_IDS);
    dyStringFree(&dy);
    }
slFreeList(&ids);
slFreeList(&keep);
}

static void doCtReopen(char *database, char *organism, char *ctName)
/* Rebuild the Table view from one BLAT results custom track of this cart, named by blatCt=:
 * the "Back to BLAT results" link on that track's hgc item page.  If no track has that id, the
 * track that had it before a rename is used.  Only a custom track tagged blatResult=on whose
 * bigDataUrl is a server file (trash or session data) is used, since the name comes from the
 * URL. */
{
char *bbFile = NULL;
struct trackDb *ctTdb = NULL;
struct customTrack *ct, *ctList = customTracksParseCart(database, cart, NULL, NULL);
for (ct = ctList; ct != NULL; ct = ct->next)
    if (ct->tdb != NULL && sameString(ct->tdb->track, ctName))
        break;
if (ct == NULL)
    for (ct = ctList; ct != NULL; ct = ct->next)
        if (blatIsResultTrack(ct->tdb) && blatHasFormerId(ct->tdb, ctName))
            break;
if (ct != NULL)
    {
    char *bigDataUrl = trackDbSetting(ct->tdb, "bigDataUrl");
    if (blatIsResultTrack(ct->tdb) && bigDataUrl != NULL
    &&  isTrashOrSessionDataPath(bigDataUrl))
        {
        bbFile = bigDataUrl;
        ctTdb = ct->tdb;
        /* cartOrTdbString: a filter.match the user set in the track's settings wins over the one
         * the search put in the track line. */
        blatBigPslMin = atoi(cartOrTdbString(cart, ct->tdb, "filter.match", "0"));
        }
    }
/* The page's "Share a link" saves blatLastBigBed, so it must name the results shown here, not
 * those of the newest search. */
if (bbFile != NULL)
    cartSetString(cart, "blatLastBigBed", bbFile);
showBigPslResults(database, organism, bbFile, ctTdb);
}

static char *cleanCtLabel(char *s, int maxLen)
/* Return a clone of a track name or description from the request, cut to maxLen characters, with
 * tabs and line breaks turned into spaces so it cannot break the custom track file's track line.
 * Quotes are dropped here, as saveTdbLine() would drop them when it writes the file, so the track
 * id made from the name now is the one the track gets when the file is read back.  Backslashes are
 * dropped too: the track line reader takes one as an escape, so a name ending in one would run into
 * the next setting. */
{
char *label = cloneString(s);
subChar(label, '\t', ' ');
subChar(label, '\n', ' ');
subChar(label, '\r', ' ');
stripChar(label, '"');
stripChar(label, '\'');
stripChar(label, '\\');
char *trimmed = cloneString(trimSpaces(label));
freeMem(label);
if (strlen(trimmed) > maxLen)
    trimmed[maxLen] = '\0';
return trimmed;
}

static void doEditCt(char *database, char *ctName, char *newName, char *newDescription)
/* hgBlat.js's "Delete track" and "Rename BLAT Track" buttons on a page reopened from the track:
 * remove one BLAT results custom track of this cart, or, if newName is non-NULL, give it a new
 * name and description in place, and answer with JSON, {"deleted":true}, {"renamed":true,
 * "ctName":"<new track id>"} or {"error":"..."}.  A custom track's id is made from its name
 * (customTrackTableFromLabel), so a rename changes it, and the cart settings of the old id move to
 * the new one.  The assembly comes with the request and the cart's db is not changed, since the
 * user may have switched assemblies in another tab.  Only a custom track tagged blatResult=on is
 * changed, since the name comes from the request. */
{
boolean rename = (newName != NULL);
char *err = NULL, *newCtName = NULL;
if (rename)
    {
    newName = cleanCtLabel(newName, 80);
    newDescription = cleanCtLabel(newDescription, 120);
    if (isEmpty(newName))
        err = "the track name is empty.";
    }
/* Parts of the custom track code read the cart's db rather than the database passed to them
 * (customTracksSaveCart, for one), so the cart has the results' db while they run. */
char *cartDb = cloneString(cartOptionalString(cart, "db"));
struct errCatch *errCatch = errCatchNew();
if (err == NULL)
    {
    if (errCatchStart(errCatch))
        {
        if (!hDbIsActive(database) && !trackHubDatabase(database))
            err = "The assembly of these BLAT results is not available.";
        else
            {
            cartSetString(cart, "db", database);
            struct customTrack *ct, *ctList = customTracksParseCart(database, cart, NULL, NULL);
            for (ct = ctList; ct != NULL; ct = ct->next)
                if (ct->tdb != NULL && sameString(ct->tdb->track, ctName)
                &&  blatIsResultTrack(ct->tdb))
                    break;
            if (ct == NULL)
                err = "The custom track with these BLAT results was not found. It may have been "
                      "deleted already.";
            else if (rename)
                {
                newCtName = customTrackTableFromLabel(newName);
                struct customTrack *other;
                for (other = ctList; other != NULL; other = other->next)
                    if (other != ct && other->tdb != NULL
                    &&  sameString(other->tdb->track, newCtName))
                        err = "another custom track already has this name.";
                if (err == NULL)
                    {
                    /* saveTdbLine() writes the track line's name and description from these. */
                    ct->tdb->shortLabel = newName;
                    ct->tdb->longLabel = newDescription;
                    if (differentString(newCtName, ctName))
                        {
                        /* Links made before this rename name the old id (doCtReopen).  Another
                         * track that had the old id before goes out of the lookup: this one had it
                         * last. */
                        for (other = ctList; other != NULL; other = other->next)
                            if (other != ct && blatIsResultTrack(other->tdb)
                            &&  blatHasFormerId(other->tdb, ctName))
                                blatSetFormerIds(other->tdb, ctName, NULL);
                        blatSetFormerIds(ct->tdb, newCtName, ctName);
                        }
                    customTracksSaveCart(database, cart, ctList);
                    if (differentString(newCtName, ctName))
                        {
                        /* the track's visibility (ct_x) and its settings (ct_x.*).  Values left
                         * in the cart under the new id by an older track of that name go first. */
                        char newPrefix[256];
                        safef(newPrefix, sizeof newPrefix, "%s.", newCtName);
                        cartRemove(cart, newCtName);
                        cartRemovePrefix(cart, newPrefix);
                        char *vis = cartOptionalString(cart, ctName);
                        if (vis != NULL)
                            cartSetString(cart, newCtName, vis);
                        char prefix[256];
                        safef(prefix, sizeof prefix, "%s.", ctName);
                        struct slPair *var, *varList = cartVarsWithPrefix(cart, prefix);
                        for (var = varList; var != NULL; var = var->next)
                            {
                            char newVar[512];
                            safef(newVar, sizeof newVar, "%s%s", newCtName,
                                  var->name + strlen(ctName));
                            cartSetString(cart, newVar, (char *)var->val);
                            }
                        cartRemove(cart, ctName);
                        cartRemovePrefix(cart, prefix);
                        }
                    }
                }
            else
                {
                slRemoveEl(&ctList, ct);
                customTracksSaveCart(database, cart, ctList);
                cartRemove(cart, ctName);
                char prefix[256];
                safef(prefix, sizeof prefix, "%s.", ctName);
                cartRemovePrefix(cart, prefix);
                }
            }
        }
    errCatchEnd(errCatch);
    }
if (cartDb != NULL)
    cartSetString(cart, "db", cartDb);
else
    cartRemove(cart, "db");
freeMem(cartDb);
if (errCatch->gotError)
    err = errCatch->message->string;
struct jsonWrite *jw = jsonWriteNew();
jsonWriteObjectStart(jw, NULL);
if (err == NULL)
    {
    jsonWriteBoolean(jw, rename ? "renamed" : "deleted", TRUE);
    if (rename)
        jsonWriteString(jw, "ctName", newCtName);
    }
else
    jsonWriteStringf(jw, "error", "The track could not be %s: %s",
                     rename ? "renamed" : "deleted", err);
jsonWriteObjectEnd(jw);
cgiPrintContentType("application/json");
puts(jw->dy->string);
jsonWriteFree(&jw);
errCatchFree(&errCatch);
}

static void doReopenResults(char *database, char *organism)
/* Re-render the last search's results for the current session from the trash result files saved
 * with it (see blatPslFile/blatFaFile), without re-running BLAT.  showAliPlaces picks the classic
 * or new-table format from the blatNewPage cart variable, so this backs both the classic page's
 * "Try the new display" banner and the table's "Old BLAT result page" link.  Those trash files are
 * only guaranteed for the current session, so if they have been cleaned up, say so rather than
 * showing a broken page. */
{
char *pslFile = cartOptionalString(cart, "blatPslFile");
char *faFile = cartOptionalString(cart, "blatFaFile");
/* Use the db/organism the saved search ran against, not the cart's current db (which may have
 * drifted): the trash PSLs carry that assembly's chrom names, so rendering under any other db
 * gives broken position and "View alignment" links (hgc "bad input variables"). */
char *savedDb = cartOptionalString(cart, "blatDb");
if (isNotEmpty(savedDb))
    {
    database = savedDb;
    char *savedOrg = cartOptionalString(cart, "blatOrganism");
    if (isNotEmpty(savedOrg))
        organism = savedOrg;
    }
/* The reopen does not run the search, so the minimum it used comes from the cart. */
minMatchShown = cartUsualInt(cart, "blatMinMatch", 0);
cartWebStart(cart, database, "%s (%s) BLAT Results",
    trackHubSkipHubName(organism), trackHubSkipHubName(database));
if (pslFile == NULL || faFile == NULL ||
    !isServerUserFilePath(pslFile) || !isServerUserFilePath(faFile) ||
    !fileExists(pslFile))
    printf("<p>These BLAT results are no longer available. Please run a new "
           "<a href=\"hgBlat\">BLAT search</a>.</p>\n");
else
    showAliPlaces(pslFile, faFile, NULL, database, gftDna, gftDna, organism, FALSE);
cartWebEnd();
}

static boolean blatSafeTrashId(char *s)
/* TRUE only if s is a bare trash-file basename token (letters, digits, underscore).  Because it can
 * contain no '/', '.' or '..', a path built from it cannot escape the trash directory. */
{
if (isEmpty(s))
    return FALSE;
char *p;
for (p = s; *p != '\0'; ++p)
    if (!isalnum((unsigned char)*p) && *p != '_')
        return FALSE;
return TRUE;
}

static void doTrashShareReopen(char *database, char *organism, char *pslId, char *faId)
/* Reopen a shared BLAT results link that carries the trash .pslx/.fa basenames (blatPslId/blatFaId in
 * the URL) - no saved session, no sessionData; the link works until trash is cleaned.  Reconstruct
 * the trash paths from the validated tokens, point the cart's blatPslFile/blatFaFile at them, and
 * hand off to doReopenResults (which rebuilds the Table view and handles cleaned-up trash gracefully).
 * The recipient uses their own cart, so pin the shared results' db here (their cart may carry a stale
 * blatDb from an earlier search of their own). */
{
cartSetString(cart, "blatNewPage", "1");   /* a shared table link always shows the table */
if (!blatSafeTrashId(pslId) || !blatSafeTrashId(faId))
    {
    cartWebStart(cart, database, "BLAT Results");
    printf("<p>This shared BLAT link is not valid.</p>\n");
    cartWebEnd();
    return;
    }
char pslPath[1024], faPath[1024];
safef(pslPath, sizeof pslPath, "%s/hgSs/%s.pslx", trashDir(), pslId);
safef(faPath,  sizeof faPath,  "%s/hgSs/%s.fa",   trashDir(), faId);
cartSetString(cart, "blatPslFile", pslPath);
cartSetString(cart, "blatFaFile",  faPath);
cartSetString(cart, "blatDb", database);
cartSetString(cart, "blatOrganism", organism);
/* the search's minimum score travels in the link (blatMin), since the recipient's cart has none */
cartSetInt(cart, "blatMinMatch", max(0, cgiOptionalInt("blatMin", 0)));
doReopenResults(database, organism);
}

void doMiddle(struct cart *theCart)
/* Write header and body of html page. */
{
char *userSeq;
char *db, *organism;

boolean clearUserSeq = cgiBoolean("Clear");
allGenomes = cgiVarExists("allGenomes");

cart = theCart;
dnaUtilOpen();

/* The former "table" value of the output dropdown is now the blatNewPage toggle; migrate any stale
 * cart value so the dropdown always shows a valid option. */
if (sameOk(cartOptionalString(cart, "output"), "table"))
    cartSetString(cart, "output", "hyperlink");

/* Short "Share a link" params: u=<user> s=<session> load an anonymous saved session (see the
 * Table-mode share button), restoring its cart (db, custom tracks, blatLastBigBed) into this one;
 * doShareReopen below rebuilds the Table view from the durable bigPsl custom track. */
if (cgiOptionalString("s") != NULL)
    {
    /* Viewing a shared results link shouldn't silently flip the viewer's own new-vs-classic page
     * preference, so preserve blatNewPage across the (whole-cart) session load.  clone first: the
     * load frees the cart's current storage. */
    char *myNewPage = cloneString(cartOptionalString(cart, "blatNewPage"));
    struct sqlConnection *sConn = hConnectCentral();
    cartLoadUserSession(sConn, cgiUsualString("u", "l"), cgiString("s"), cart, oldVars, NULL);
    hDisconnectCentral(&sConn);
    if (myNewPage != NULL)
        cartSetString(cart, "blatNewPage", myNewPage);
    else
        cartRemove(cart, "blatNewPage");
    freeMem(myNewPage);
    }

/* hgBlat.js's "Delete track" and, on a page reopened from the track, "Rename BLAT Track" buttons.
 * Before getDbAndGenome, which would store the request's db in the cart. */
if (cgiOptionalString("blatDeleteCt") != NULL && cgiOptionalString("blatCtDb") != NULL)
    {
    doEditCt(cgiString("blatCtDb"), cgiString("blatDeleteCt"), NULL, NULL);
    return;
    }
if (cgiOptionalString("blatRenameCt") != NULL && cgiOptionalString("blatCtDb") != NULL)
    {
    doEditCt(cgiString("blatCtDb"), cgiString("blatRenameCt"),
             cgiUsualString("blatCtLabel", ""), cgiUsualString("blatCtDescription", ""));
    return;
    }

orgChange = sameOk(cgiOptionalString("changeInfo"),"orgChange");
if (orgChange)
    cgiVarSet("db", hDefaultDbForGenome(cgiOptionalString("org"))); 
getDbAndGenome(cart, &db, &organism, oldVars);
chromAliasSetup(db);

/* A shared "?u=&s=" link rebuilds the Table view from the session's durable custom track; it never
 * re-runs BLAT, so short-circuit the normal query-driven flow here (before findClosestServer, which
 * is only needed for an actual search). */
if (cgiVarExists("s"))
    {
    doShareReopen(db, organism);
    return;
    }
/* "Back to BLAT results" from the item page of a BLAT results custom track. */
if (cgiOptionalString("blatCt") != NULL)
    {
    doCtReopen(db, organism, cgiString("blatCt"));
    return;
    }
/* Stable shareable-link reopen (blatPslId/blatFaId): rebuild the Table straight from the trash
 * .pslx/.fa named in the URL - no session, no sessionData.  See doTrashShareReopen. */
if (cgiOptionalString("blatPslId") != NULL && cgiOptionalString("blatFaId") != NULL)
    {
    doTrashShareReopen(db, organism, cgiString("blatPslId"), cgiString("blatFaId"));
    return;
    }
/* The classic page's "Try the new display" banner and the Table view's "Old BLAT result page" link
 * both flip the blatNewPage preference and re-render this session's saved results in the other
 * format, without re-running BLAT. */
if (cgiVarExists("blatReopen"))
    {
    doReopenResults(db, organism);
    return;
    }

char *oldDb = cloneString(db);

// n.b. this changes to default db if db doesn't have BLAT
findClosestServer(&db, &organism);

allResults = cartUsualBoolean(cart, "allResults", allResults);
autoRearr  = cartUsualBoolean(cart, "autoRearr", autoRearr);

/* Get sequence - from userSeq variable, or if 
 * that is empty from a file. */
if (clearUserSeq)
    {
    cartSetString(cart, "userSeq", "");
    cartSetString(cart, "seqFile", "");
    }
userSeq = cartUsualString(cart, "userSeq", "");
if (isEmpty(userSeq))
    {
    userSeq = cartOptionalString(cart, "seqFile");
    }
if (isEmpty(userSeq) || orgChange)
    {
    /* The JS-built search form is an opt-in replacement for the classic one, controlled by the
     * blatNewForm cart variable, which defaults to the hg.conf setting of the same name.  Making it
     * a cart variable (like blatNewPage for the results page) is what lets the new form's banner
     * offer a working "go back to the original page" link. */
    boolean newForm = cartUsualBoolean(cart, "blatNewForm",
				       cfgOptionBooleanDefault("blatNewForm", FALSE));
    /* The search form and the results table are one experience: the results page defaults to match
     * the form the search came from.  A submission from the new form lands on the new results
     * table; one from the classic form lands on the classic results table (which still advertises
     * the new one through its banner).  Setting it in the cart now, while the form is shown, carries
     * the choice into the next request - the actual search.  The results page still has its own
     * toggle to switch for a given session. */
    cartSetBoolean(cart, "blatNewPage", newForm);
    /* Title from the page design.  The new form names the current assembly in its own genome
     * picker, so prefixing the title with it as well just repeats it - and for a hub assembly that
     * prefix is very long ("HG02257.alt.pat.f1_v2 May 2021 BLAT Search").  cartWebStart HTML-escapes
     * its title, so this has to be a literal em dash, not &mdash;; the page is served as UTF-8 (the
     * Content-Type header wins over the stale iso-8859-1 <meta>), so the character survives. */
    if (newForm)
	cartWebStart(theCart, db, "BLAT — Search the genome for DNA and protein sequence matches");
    else
	cartWebStart(theCart, db, "%s BLAT Search", trackHubSkipHubName(organism));
    if (differentString(oldDb, db))
	htmlPrintf("<HR><P><EM><B>Note:</B> BLAT search is not available for %s %s; "
	       "defaulting to %s %s</EM></P><HR>\n",
	       hGenome(oldDb), hFreezeDate(oldDb), organism, hFreezeDate(db));
    if (newForm)
	askForSeqJs(organism, db);
    else
	askForSeq(organism, db);
    cartWebEnd();
    }
else
    {
    if (allGenomes)
	{
	cartWebStart(cart, db, "All Genomes BLAT Results");

	struct dbDb *dbList = hGetBlatIndexedDatabases();

	struct dbDb *this = NULL;
	char *saveDb = db;
	char *saveOrg = organism;
	struct sqlConnection *conn = hConnectCentral();
	int dbCount = 0;
	nonHubDynamicBlatServerCount = 0;
	hubDynamicBlatServerCount   = 0;

	for(this = dbList; this; this = this->next)
	    {
	    db = this->name;
	    organism = hGenome(db);

	    if (!trackHubDatabase(db))  // if not hub db, make sure it is the default assembly.
		{	    
		char query[256];
		sqlSafef(query, sizeof query, "select name from defaultDb where genome='%s'", organism);
		char *defaultDb = sqlQuickString(conn, query);
		if (!sameOk(defaultDb, db))
		    continue;  // skip non-default dbs
		}

	    blatSeq(skipLeadingSpaces(userSeq), organism, db, dbCount);

	    ++dbCount;
	    }
	dbDbFreeList(&dbList);
	db = saveDb;
	organism = saveOrg;
	hDisconnectCentral(&conn);

	// Loop over each org's default assembly

	/* pre-load remote tracks in parallel */
	int ptMax = atoi(cfgOptionDefault("parallelFetch.threads", "20"));  // default number of threads for parallel fetch.
	int pfdListCount = 0;
	pthread_t *threads = NULL;

	pfdListCount = slCount(pfdList);
        if (pfdListCount > 0)
	    {

	    /* launch parallel threads */
	    ptMax = min(ptMax, pfdListCount);
	    if (ptMax > 0)
		{
		AllocArray(threads, ptMax);
		/* Create threads */
		int pt;
		for (pt = 0; pt < ptMax; ++pt)
		    {
		    int rc = pthread_create(&threads[pt], NULL, remoteParallelLoad, NULL);
		    if (rc)
			{
			errAbort("Unexpected error %d from pthread_create(): %s",rc,strerror(rc));
			}
		    pthread_detach(threads[pt]);  // this thread will never join back with it's progenitor
			// Canceled threads that might leave locks behind,
			// so the threads are detached and will be neither joined nor canceled.
		    }
		}

	    if (ptMax > 0)
		{
		/* wait for remote parallel load to finish */
		remoteParallelLoadWait(atoi(cfgOptionDefault("parallelFetch.timeout", "90")));  // wait up to default 90 seconds.
		}

	    // Should continue with pfdDone since threads could still be running that might access pdfList ?

	    // Hide weaker of RC'd query pairs, if not debugging.
	    // Combine pairs with a query and its RC.
	    if (!(debuggingGfResults) &&
	       (sameString(pfdDone->xType,"dna") || sameString(pfdDone->xType,"dnax")))
		{
		slSort(&pfdDone, rcPairsCmp);  
		hideWeakerOfQueryRcPairs(pfdDone);
		}

	    // requires db for chromSize, do database after multi-threading done.
	    changeMaxGenePositionToPositiveStrandCoords(pfdDone);

	    // sort by maximum hits
	    slSort(&pfdDone, genomeHitsCmp);

	    // Print instructions
	    printf("The single best alignment found for each assembly is shown below.\n"
		    "The approximate results below are sorted by number of matching 'tiles', "
		    "perfectly matching sub-sequences of length 11 (DNA) "
		    "or 4 (protein). Using only tile hits, this speedy method can not see mismatches.");
	    printf("Click the 'assembly' link to trigger a full BLAT alignment for that genome. \n");
	    printf("The entire alignment, including mismatches and gaps, must score 20 or higher in order to appear in the Blat output.\n");
	    printf("For more details see the <a href='/FAQ/FAQblat.html#blat9'>BLAT FAQ</a>.<br>\n");

	    // Print report  // move to final report at the end of ALL Assemblies
	    int lastSeqNumber = -1;
	    int idCount = 0;
	    char id[256];
	    struct genomeHits *gH = NULL;
	    for (gH = pfdDone; gH; gH = gH->next)
		{
		if (lastSeqNumber != gH->seqNumber)
		    {
		    if (lastSeqNumber != -1) // end previous table
			{
			printf("</TABLE><br><br>\n");
			}
		    lastSeqNumber = gH->seqNumber;
		    // print next sequence table header
		    printf("<TABLE cellspacing='5'>\n");
		    printf("<TR>\n");
		    printf(
			"<th style='text-align:left'>Name</th>"
			"<th style='text-align:left'>Genome</th>"
			"<th style='text-align:left'>Assembly</th>"
			);
		    
		    printf(
			"<th style='text-align:right'>Tiles</th>"
			"<th style='text-align:left'>Chrom</th>"
			    );
		    if (debuggingGfResults)
			{
			printf(
			"<th style='text-align:left'>Pos</th>"
			"<th style='text-align:left'>Strand</th>"
			"<th style='text-align:left'>Exons</th>"
			"<th style='text-align:left'>Query RC'd</th>"
			"<th style='text-align:left'>Type</th>"
			    );
			}
		    printf("\n");
		    printf("</TR>\n");
		    }

		if (gH->hide) // hide weaker of pairs for dna and dnax with reverse-complimented queries.
			continue;
		printf("<TR>\n");
		if (gH->error)
		    {
		    printf("<td>%s</td><td>%s</td><td>%s</td><td></td><td>%s</td><td></td>",
			gH->faName, trackHubSkipHubName(gH->genome), trackHubSkipHubName(gH->db), gH->networkErrMsg); 
		    if (debuggingGfResults)
			printf("<td>%d</td><td>%s</td><td></td>", 
			gH->queryRC, gH->type);
		    printf("\n");
		    }
		else
		    {
		    char pos[256];
		    safef(pos, sizeof pos, "%s:%d-%d", gH->maxGeneChrom, gH->maxGeneTStart+1, gH->maxGeneTEnd); // 1-based closed coord
		    if (!gH->maxGeneChrom) // null
			pos[0] = 0;  // empty string
		    safef(id, sizeof id, "res%d", idCount);
		    printf("<td>%s</td><td>%s</td>"
			"<td><a id=%s href=''>%s</a></td>"
			, gH->faName, trackHubSkipHubName(gH->genome), id, trackHubSkipHubName(gH->db));

		    printf("<td style='text-align:right'>%d</td><td>%s</td>", gH->maxGeneHits, 
			gH->maxGeneChrom ? gH->maxGeneChrom : "");

		    if (debuggingGfResults)
			{
			printf("<td>%s</td><td>%s</td>", pos, gH->maxGeneStrand);
			printf( "<td>%d</td><td>%d</td><td>%s</td>", gH->maxGeneExons, gH->queryRC, gH->xType);
			}

		    printf("\n");
		    jsOnEventByIdF("click", id, 
			"document.mainForm.org.value=\"%s\";"  // some have single-quotes in their value.
			"document.mainForm.db.value='%s';"
			"document.mainForm.submit();"
			"return false;"   // cancel the default link url
			, gH->genome, gH->db
			);
		    idCount++;
		    }
	    
		printf("</TR>\n");
		}
	    printf("</TABLE><br>\n");

	    if (debuggingGfResults)
		printDebugging();

	    if (hubDynamicBlatServerCount > 0 || nonHubDynamicBlatServerCount > 0) 
		{
		printf("The BLAT All Genomes feature does not currently support dynamic BLAT servers. "
		"<b>See our <a href='/FAQ/FAQblat.html#blat9'>BLAT All FAQ</a> for more information.</b><br>\n");
		}
	    printf( "<br>\n");

	    fakeAskForSeqForm(organism, db);
	    }
	else
	    {
	    printf("No input sequences provided.<br><br>\n");
	    }

	cartWebEnd();
	}
    else
	blatSeq(skipLeadingSpaces(userSeq), organism, db, 0);
    }
}

/* Null terminated list of CGI Variables we don't want to save
 * permanently. */
char *excludeVars[] = {"Submit", "submit", "Clear", "Lucky", "type", "userSeq", "seqFile", "showPage", "changeInfo", "blatReopen", "blatCt", "blatDeleteCt", "blatRenameCt", "blatCtLabel", "blatCtDescription", "blatCtDb", "blatMin", "u", "s", NULL};

int main(int argc, char *argv[])
/* Process command line. */
{
cfgInitCgi();

enteredMainTime = clock1000();
/* 0, 0, == use default 10 second for warning, 20 second for immediate exit */
issueBotWarning = earlyBotCheck(enteredMainTime, "hgBlat", delayFraction, 0, 0, "html");
oldVars = hashNew(10);
cgiSpoof(&argc, argv);

autoBigPsl = cfgOptionBooleanDefault("autoBlatBigPsl", autoBigPsl);

/* org has precedence over db when changeInfo='orgChange' */

char *cookieName = hUserCookie();
cartEmptyShell(doMiddle, cookieName, excludeVars, oldVars);
cgiExitTime("hgBlat", enteredMainTime);
return 0;
}

