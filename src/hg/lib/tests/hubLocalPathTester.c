/* hubLocalPathTester - print which local file names a hub, or a pasted custom track line,
 * may use when the code runs as a CGI with udc.localDir set.
 *
 * A hub names its files relative to its own files, for example
 * "include ../trackDb.geneAnnotations.txt" (hgTrackHubHelp.html).  In a CGI such a name is
 * resolved before it is checked against udc.localDir, and the resolved name is opened.  A
 * command-line program keeps the name as written.  A custom track line that is a local file
 * name is read when the file is inside udc.localDir.
 *
 * Usage: hubLocalPathTester inputDir
 * The makefile sets HGDB_CONF to a conf with udc.localDir=<inputDir>/data and
 * hubAnyLocalFile=off.  Paths are printed relative to inputDir, so the output does not depend
 * on where the tree is checked out.
 *
 * refs #38942 */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "linefile.h"
#include "dystring.h"
#include "errCatch.h"
#include "trackDb.h"
#include "trackHub.h"
#include "customPp.h"

static char *gRoot;	/* inputDir with a trailing slash */

static char *rel(char *s)
/* Return s with every copy of gRoot removed.  Result should be freeMem'd. */
{
return replaceChars(s, gRoot, "");
}

static void tryInclude(char *hubTrackDb)
/* Load a hub trackDb file that includes another file, and print the tracks or the error. */
{
char path[PATH_LEN];
safef(path, sizeof path, "%s%s", gRoot, hubTrackDb);
printf("include from %s: ", hubTrackDb);
struct errCatch *errCatch = errCatchNew();
if (errCatchStart(errCatch))
    {
    struct dyString *incFiles = dyStringNew(0);
    struct trackDb *tdb, *tdbList = trackDbFromRa(path, NULL, incFiles);
    printf("loaded");
    for (tdb = tdbList; tdb != NULL; tdb = tdb->next)
        printf(" %s", tdb->track);
    printf(", included %s", rel(trimSpaces(incFiles->string)));
    }
errCatchEnd(errCatch);
if (errCatch->gotError)
    printf("refused: %s", rel(trimSpaces(errCatch->message->string)));
printf("\n");
errCatchFree(&errCatch);
}

static void tryRelative(char *hubFile, char *path)
/* Expand path relative to a hub file, and print the result or the error. */
{
char base[PATH_LEN];
if (startsWith("https://", hubFile))
    safecpy(base, sizeof base, hubFile);
else
    safef(base, sizeof base, "%s%s", gRoot, hubFile);
printf("%s relative to %s: ", path, hubFile);
struct errCatch *errCatch = errCatchNew();
if (errCatchStart(errCatch))
    printf("%s", rel(trackHubRelativeUrl(base, path)));
errCatchEnd(errCatch);
if (errCatch->gotError)
    printf("refused: %s", rel(trimSpaces(errCatch->message->string)));
printf("\n");
errCatchFree(&errCatch);
}

static void tryPaste(char *file)
/* Give customPp a line that is just a local file name, and print the first line it returns.
 * When the file is read that is the file's first line; otherwise it is the name itself. */
{
char path[PATH_LEN];
safef(path, sizeof path, "%s%s", gRoot, file);
struct lineFile *lf = lineFileOnString("paste", TRUE, cloneString(path));
struct customPp *cpp = customPpNew(lf);
char *line = customPpNext(cpp);
printf("paste %s: %s\n", file, line == NULL ? "(nothing)" : rel(line));
}

int main(int argc, char *argv[])
{
if (argc != 2)
    errAbort("usage: hubLocalPathTester inputDir");
char root[PATH_LEN];
safef(root, sizeof root, "%s/", argv[1]);
gRoot = root;
setenv("REQUEST_METHOD", "GET", 1);	/* run the rules a CGI runs */

tryInclude("data/myHub/hg38/trackDb.txt");
tryInclude("data/outHub/hg38/trackDb.txt");
tryInclude("data/loopHub/trackDb.txt");
tryInclude("data/twiceHub/trackDb.1.txt");

tryRelative("data/myHub/hg38/trackDb.txt", "sub/../../bbi/x.bw");
tryRelative("data/myHub/hg38/trackDb.txt", "./x.bb");
tryRelative("data/myHub/hg38/trackDb.txt", "../../../outside.bw");
tryRelative("https://example.com/hub/hg38/trackDb.txt", "sub/../x.bb");

tryPaste("data/ct.bed");
tryPaste("data2/ct.bed");

unsetenv("REQUEST_METHOD");
printf("as a command-line program:\n");
tryRelative("data/myHub/hg38/trackDb.txt", "sub/../../bbi/x.bw");
return 0;
}
