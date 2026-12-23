/* hubAnyLocalFileTester - print which local files a hub may use in a CGI on a server that has
 * hubAnyLocalFile=on, as development servers do.
 *
 * Usage: hubAnyLocalFileTester rootDir
 * Run it in rootDir/cgi-bin, so that ../trash is rootDir/trash.  The makefile makes the
 * directories and sets HGDB_CONF.  Paths are printed relative to rootDir.  It writes hubStatus
 * rows to hgcentralregress and takes them out again.
 *
 * refs #39024 */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "errCatch.h"
#include "jksql.h"
#include "hdb.h"
#include "hgConfig.h"
#include "hubConnect.h"
#include "trackHub.h"
#include "udc.h"

static char *gRoot;	/* rootDir with a trailing slash */

static char *full(char *path)
/* Return path with ROOT/ replaced by the root directory. */
{
return replaceChars(path, "ROOT/", gRoot);
}

static void tryHub(char *hubUrl)
/* Print whether a hub may be loaded from hubUrl. */
{
printf("hub %s: %s\n", hubUrl, trackHubUrlAllowed(full(hubUrl)) ? "allowed" : "refused");
}

static void tryFile(char *hubUrl, char *path)
/* Print whether the hub at hubUrl may name the file path. */
{
struct errCatch *errCatch = errCatchNew();
if (errCatchStart(errCatch))
    trackHubRelativeUrl(full(hubUrl), full(path));
errCatchEnd(errCatch);
printf("file %s in hub %s: %s\n", path, hubUrl, errCatch->gotError ? "refused" : "allowed");
errCatchFree(&errCatch);
}

static void removeHubs()
/* Take this test's rows out of hubStatus, at both ends of the run. */
{
struct sqlConnection *conn = hConnectCentral();
char query[1024];
sqlSafef(query, sizeof query, "delete from hubStatus where shortLabel = 'hubAnyLocalFileTester'");
sqlUpdate(conn, query);
hDisconnectCentral(&conn);
}

static unsigned addHub(char *hubUrl)
/* Add a hubStatus row for hubUrl and return its id. */
{
struct sqlConnection *conn = hConnectCentral();
char query[2048];
sqlSafef(query, sizeof query, "insert into hubStatus (hubUrl, shortLabel, longLabel, dbCount, "
         "status, lastOkTime, lastNotOkTime, errorMessage) "
         "values ('%s', 'hubAnyLocalFileTester', '', 1, 0, '', '', '')", full(hubUrl));
sqlUpdate(conn, query);
unsigned id = sqlLastAutoId(conn);
hDisconnectCentral(&conn);
return id;
}

static void tryTrack(char *format, char *hubUrl)
/* Print what a track may use.  format is its name, with a %u for the id of the hub hubUrl. */
{
char track[256];
safecpy(track, sizeof track, format);
if (hubUrl != NULL)
    {
    char id[16];
    safef(id, sizeof id, "%u", addHub(hubUrl));
    safecpy(track, sizeof track, replaceChars(format, "%u", id));
    }
struct trackDb *tdb;
AllocVar(tdb);
tdb->track = track;
char *file = full("ROOT/other/x.bb");
printf("track %s%s%s: read %s, copy bigDataUrl %s, copy html %s, copy a /gbdb file %s, "
       "copy a label %s\n", format, hubUrl ? " of hub " : "", hubUrl ? hubUrl : "",
       hubConnectTrackFileAllowed(track, file) ? "allowed" : "refused",
       hubConnectMayCopySetting(tdb, "bigDataUrl", file) ? "allowed" : "refused",
       hubConnectMayCopySetting(tdb, "html", file) ? "allowed" : "refused",
       hubConnectMayCopySetting(tdb, "bigDataUrl", "/gbdb/x.bb") ? "allowed" : "refused",
       hubConnectMayCopySetting(tdb, "shortLabel", file) ? "allowed" : "refused");
}

static void tryCopy(char *track, char *name, char *value)
/* Print whether a CGI-made hub may get this setting of track. */
{
struct trackDb *tdb;
AllocVar(tdb);
tdb->track = track;
printf("copy '%s %s' of %s: %s\n", name, value, track,
       hubConnectMayCopySetting(tdb, name, full(value)) ? "allowed" : "refused");
}

int main(int argc, char *argv[])
{
if (argc != 2)
    errAbort("usage: hubAnyLocalFileTester rootDir");
char root[PATH_LEN];
safef(root, sizeof root, "%s/", argv[1]);
gRoot = root;
if (!sameString(cfgOption("central.db"), "hgcentralregress"))
    errAbort("this test writes rows, so it must be pointed at hgcentralregress, not %s",
             cfgOption("central.db"));
udcSetDefaultDir("../trash/udcCache");
setenv("REQUEST_METHOD", "GET", 1);	/* run the rules a CGI runs */
setenv("SERVER_SOFTWARE", "Apache", 1);	/* so that trashDir() is ../trash, as in a CGI */

tryHub("https://example.com/hub.txt");
tryHub("/gbdb/hub.txt");
tryHub("ROOT/dev/hub.txt");
tryHub("../trash/ct/hub.txt");
tryHub("../trash/udcCache/hub.txt");
tryHub("ROOT/trash/udcCache/hub.txt");
tryHub("ROOT/trashLink/udcCache/hub.txt");
tryHub("ROOT/trash/ct/hub.txt");
tryHub("ROOT/tusd/hub.txt");
tryHub("ROOT/sessions/hub.txt");

tryFile("ROOT/dev/hub.txt", "x.bb");
tryFile("ROOT/dev/hub.txt", "ROOT/other/x.bb");
tryFile("ROOT/dev/hub.txt", "ROOT/tusd/hub.txt");
tryFile("../trash/ct/hub.txt", "x.bb");
tryFile("../trash/ct/hub.txt", "/gbdb/x.bb");
tryFile("../trash/ct/hub.txt", "ROOT/other/x.bb");
tryFile("ROOT/sessions/hub.txt", "ROOT/other/x.bb");
tryFile("../trash/hgComposite/a/hub_1.txt", "ROOT/other/x.bb");
tryFile("ROOT/sessions/ab/quickLift/a/hub_1.txt", "ROOT/other/x.bb");
tryFile("../trash/hgComposite/a/notes.txt", "ROOT/other/x.bb");
tryFile("https://example.com/hub.txt", "/gbdb/x.bb");

removeHubs();
tryTrack("knownGene", NULL);
tryTrack("dup_0_knownGene", NULL);
tryTrack("ct_x_1", NULL);
tryTrack("dup_0_ct_x_1", NULL);
char *hubs[] = {"ROOT/dev/hub.txt", "https://example.com/hub.txt",
                "../trash/hgComposite/a/hub_1.txt", "../trash/ct/hub.txt"};
int i;
for (i = 0;  i < ArraySize(hubs);  i++)
    {
    tryTrack("hub_%u_x", hubs[i]);
    tryTrack("hub_%u_dup_0_x", hubs[i]);
    tryTrack("dup_0_hub_%u_x", hubs[i]);
    }
tryTrack("hub_999999999_x", NULL);
tryCopy("ct_x_1", "html", "ct_x_1");
tryCopy("ct_x_1", "html", " ROOT/other/x");
tryCopy("ct_x_1", "html", "hub_1_ROOT/other/x");
tryCopy("ct_x_1", "html", "hub_1_hub_2_ROOT/other/x");
tryCopy("ct_x_1", "html", "../other/x");
tryCopy("ct_x_1", "fooUrl", " ROOT/other/x");
tryCopy("ct_x_1", "fooUrl", "a/../../x");
tryCopy("ct_x_1", "fooUrl", "a..b/x");
tryCopy("ct_x_1", "fooUrl", "https://example.com/a/../x");
tryCopy("ct_x_1", "detailsUrls", "a=https://example.com/x,b=/gbdb/x");
tryCopy("knownGene", "detailsUrls", "a=https://example.com/x,b=ROOT/other/x");
tryCopy("knownGene", "extraDetailsTable", "Title|ROOT/other/x");
tryCopy("knownGene", "extraDetailsTable", "Title|/gbdb/x");
removeHubs();
return 0;
}
