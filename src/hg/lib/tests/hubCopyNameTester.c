/* hubCopyNameTester - print whether a copy of a track collection's hub file may name the same
 * local files as the file it was copied from, on a server that has hubAnyLocalFile=on.
 *
 * Usage: hubCopyNameTester rootDir
 * Run it in rootDir/cgi-bin, so that ../trash is rootDir/trash.  The makefile makes the
 * directories and runs it with the collectionHubCopyOnWrite gate off, when a session load makes
 * the copy, and on, when a session save does.  It writes hubStatus rows to hgcentralregress and
 * takes them out again.
 *
 * refs #39024 */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "portable.h"
#include "jksql.h"
#include "hdb.h"
#include "hgConfig.h"
#include "cart.h"
#include "customComposite.h"
#include "quickLift.h"
#include "sessionData.h"
#include "trackHub.h"

static char *gRoot;	/* rootDir with a trailing slash */

static void removeHubs()
/* Take this test's rows out of hubStatus, at both ends of the run. */
{
struct sqlConnection *conn = hConnectCentral();
char query[1024];
sqlSafef(query, sizeof query, "delete from hubStatus where shortLabel = 'hubCopyNameTester'");
sqlUpdate(conn, query);
hDisconnectCentral(&conn);
}

static void tryCopy(char *var, char *source)
/* Write a hub to source, have it copied, and print what the source and the copy may name. */
{
char *path = replaceChars(source, "ROOT/", gRoot);
char dir[PATH_LEN];
splitPath(path, dir, NULL, NULL);
makeDirsOnPath(dir);
FILE *f = mustOpen(path, "w");
fprintf(f, "hub collection\nshortLabel hubCopyNameTester\nlongLabel collection\nuseOneFile on\n"
        "email regressTest@example.org\n\ngenome hg38\n");
carefulClose(&f);

struct cart *cart = cartOfNothing();
cartSetString(cart, var, path);
if (cartCollectionHubCopyOnWrite())
    sessionDataSaveSession(cart, "tester", "hubCopyName", "01");
else
    cartCopyLocalHubsOnSessionLoad(cart);

char *copy = cartString(cart, var);
char *file = replaceChars("ROOT/other/x.bb", "ROOT/", gRoot);
printf("%s %s: %s, source %s, copy %s\n", var, source,
       sameString(copy, path) ? "not copied" : fileExists(copy) ? "copied" : "copy is missing",
       trackHubFileAllowed(path, file) ? "allowed" : "refused",
       trackHubFileAllowed(copy, file) ? "allowed" : "refused");
}

int main(int argc, char *argv[])
{
if (argc != 2)
    errAbort("usage: hubCopyNameTester rootDir");
char root[PATH_LEN];
safef(root, sizeof root, "%s/", argv[1]);
gRoot = root;
if (!sameString(cfgOption("central.db"), "hgcentralregress"))
    errAbort("this test writes rows, so it must be pointed at hgcentralregress, not %s",
             cfgOption("central.db"));
setenv("REQUEST_METHOD", "GET", 1);	/* run the rules a CGI runs */
setenv("SERVER_SOFTWARE", "Apache", 1);	/* so that trashDir() is ../trash, as in a CGI */

removeHubs();
printf("collectionHubCopyOnWrite %s\n", cartCollectionHubCopyOnWrite() ? "on" : "off");
tryCopy(customCompositeCartName "-hg38", "ROOT/sessions/aa/other/1/hgComposite/001/hub_1.txt");
tryCopy(customCompositeCartName "-hg38", "ROOT/sessions/aa/other/1/ct/ct_1.ctfile");
if (cartCollectionHubCopyOnWrite())
    {
    tryCopy(quickLiftCartName "-hg38", "ROOT/sessions/aa/other/1/quickLift/001/hub_1.txt");
    tryCopy(quickLiftCartName "-hg38", "ROOT/sessions/aa/other/1/ct/ct_2.ctfile");
    }
else
    {
    tryCopy(customCompositeCartName "-hg38", "../trash/hgComposite/001/hub_1.txt");
    tryCopy(customCompositeCartName "-hg38", "../trash/ct/ct_1.ctfile");
    }
removeHubs();
return 0;
}
