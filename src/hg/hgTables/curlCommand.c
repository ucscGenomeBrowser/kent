/* curlCommand - show a curl command line that downloads the current Table Browser output. */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "hash.h"
#include "dystring.h"
#include "obscure.h"
#include "cheapcgi.h"
#include "htmshell.h"
#include "jsHelper.h"
#include "cart.h"
#include "hdb.h"
#include "hgConfig.h"
#include "trackHub.h"
#include "hubConnect.h"
#include "customTrack.h"
#include "textOut.h"
#include "hgTables.h"

boolean curlButtonEnabled()
/* Return TRUE if the "Download with curl" buttons are shown. */
{
return cfgOptionBooleanDefault("tableBrowserCurl", FALSE);
}

void makeCurlButton(char *nextStep)
/* Print a "Download with curl" button.  nextStep is the do-variable that the curl request
 * will send, e.g. hgtaDoGetBed; NULL on the main page. */
{
if (!curlButtonEnabled())
    return;
char varName[256];
if (nextStep == NULL)
    safecpy(varName, sizeof(varName), hgtaDoCurl);
else
    safef(varName, sizeof(varName), "%s%s", hgtaDoCurlPrefix, nextStep);
hPrintf(" ");
cgiMakeButtonWithMsg(varName, "Download with curl",
    "Show a command line that downloads this data with curl, e.g. for a script");
}

struct curlArg
/* One CGI variable of a curl request. */
    {
    struct curlArg *next;
    char *name;
    char *val;
    };

static void addArg(struct curlArg **pList, char *name, char *val)
/* Add name=val to the head of the list. */
{
struct curlArg *arg;
AllocVar(arg);
arg->name = cloneString(name);
arg->val = cloneString(val);
slAddHead(pList, arg);
}

static void addCartArg(struct curlArg **pList, char *name)
/* Add the cart variable name with its value, if it is in the cart. */
{
char *val = cartOptionalString(cart, name);
if (val != NULL)
    addArg(pList, name, val);
}

static void addCartBoolArg(struct curlArg **pList, char *name)
/* Add the checkbox variable name, if it is in the cart.  A checkbox counts as checked when its
 * variable is in the request at all, also as name=0, so an unchecked box is sent the way a
 * browser sends it: only its shadow variable. */
{
if (!cartVarExists(cart, name))
    return;
if (cartBoolean(cart, name))
    addArg(pList, name, "1");
else
    {
    char shadow[512];
    safef(shadow, sizeof(shadow), "%s%s", cgiBooleanShadowPrefix(), name);
    addArg(pList, shadow, "0");
    }
}

static void addCartPrefix(struct curlArg **pList, char *prefix)
/* Add all cart variables whose name starts with prefix. */
{
struct hashEl *el, *list = cartFindPrefix(cart, prefix);
slSort(&list, hashElCmp);
for (el = list; el != NULL; el = el->next)
    addArg(pList, el->name, el->val);
hashElFreeList(&list);
}

static void appendShellQuoted(struct dyString *dy, char *s)
/* Append s in single quotes, so a POSIX shell passes it on unchanged. */
{
dyStringAppendC(dy, '\'');
for (; *s != 0; s++)
    {
    if (*s == '\'')
        dyStringAppend(dy, "'\\''");
    else
        dyStringAppendC(dy, *s);
    }
dyStringAppendC(dy, '\'');
}

static char *localOutFileName(char *name)
/* Return the output file name the way the command writes it in the user's current directory:
 * only letters, digits, '.', '_' and '-', any other character turned into '_', and not starting
 * with '.' or '-', so it is neither a hidden file like .bashrc, a path, nor a curl option. */
{
char *fileName = cloneString(trimSpaces(name));
char *s;
for (s = fileName; *s != 0; s++)
    {
    if (!(isalnum((unsigned char)*s) || *s == '.' || *s == '_' || *s == '-'))
        *s = '_';
    }
while (*fileName == '.' || *fileName == '-')
    fileName++;
return fileName;
}

static void appendCurl(struct dyString *dy, char *url, char *options, struct curlArg *args)
/* Append one curl command line that POSTs args to url. */
{
dyStringPrintf(dy, "curl %s", options);
appendShellQuoted(dy, url);
struct curlArg *arg;
for (arg = args; arg != NULL; arg = arg->next)
    {
    // Name and value are sent already encoded, so the quoted text holds only letters, digits
    // and . _ + %, which no shell (bash, zsh, PowerShell) reads as anything but text.
    char *encName = cgiEncode(arg->name);
    char *encVal = cgiEncode(arg->val);
    dyStringAppend(dy, " \\\n  --data ");
    struct dyString *nameVal = dyStringNew(0);
    dyStringPrintf(nameVal, "%s=%s", encName, encVal);
    appendShellQuoted(dy, nameVal->string);
    dyStringFree(&nameVal);
    freeMem(encName);
    freeMem(encVal);
    }
dyStringAppend(dy, "\n");
}

static void addHubUrlForTable(struct curlArg **pList, struct hash *hubsDone, char *table)
/* If table is a track of a hub that is attached to a native assembly, add the hubUrl that
 * attaches that hub in a new cart. */
{
if (table == NULL || trackHubDatabase(database) || !isHubTrack(table))
    return;
unsigned hubId;
if (!hubIdFromTrackNameNoAbort(table, &hubId))
    return;
char idStr[32];
safef(idStr, sizeof(idStr), "%u", hubId);
if (hashLookup(hubsDone, idStr))
    return;
hashAdd(hubsDone, idStr, NULL);
struct sqlConnection *conn = hConnectCentral();
struct hubConnectStatus *hub = hubConnectStatusForId(conn, hubId);
hDisconnectCentral(&conn);
if (hub != NULL && isNotEmpty(hub->hubUrl))
    addArg(pList, "hubUrl", hub->hubUrl);
}

static struct curlArg *baseArgs(struct hash *hubsDone)
/* Return the variables that select the assembly, track and table, in reverse order. */
{
struct curlArg *list = NULL;
char *hubUrl = NULL;
char *db = hubConnectPortableDb(database, &hubUrl);
if (hubUrl != NULL)
    {
    addArg(&list, "hubUrl", hubUrl);
    addArg(&list, "genome", db);
    }
else
    addArg(&list, "db", db);
addHubUrlForTable(&list, hubsDone, curTable);
// the current group and track, not the cart's: a new cart may not have them yet
if (curGroup != NULL)
    addArg(&list, hgtaGroup, curGroup->name);
if (curTrack != NULL)
    addArg(&list, hgtaTrack, curTrack->track);
addArg(&list, hgtaTable, curTable);
return list;
}

static void addSelectedFieldArgs(struct curlArg **pList)
/* Add the field checkboxes of the selected fields page that are checked. */
{
addCartArg(pList, hgtaDatabase);
addCartArg(pList, hgtaFieldSelectTable);
char checkPrefix[128];
safef(checkPrefix, sizeof(checkPrefix), "%scheck.", hgtaFieldSelectPrefix);
int checkPrefixSize = strlen(checkPrefix);
struct hashEl *el, *list = cartFindPrefix(cart, checkPrefix);
slSort(&list, hashElCmp);
for (el = list; el != NULL; el = el->next)
    {
    if (!sameString(el->val, "0") && primaryOrLinked(el->name + checkPrefixSize))
        addArg(pList, el->name, el->val);
    }
hashElFreeList(&list);
char linkedPrefix[128];
safef(linkedPrefix, sizeof(linkedPrefix), "%slinked.", hgtaFieldSelectPrefix);
list = cartFindPrefix(cart, linkedPrefix);
slSort(&list, hashElCmp);
for (el = list; el != NULL; el = el->next)
    {
    if (!sameString(el->val, "0"))
        addArg(pList, el->name, el->val);
    }
hashElFreeList(&list);
}

static boolean filterFieldIsActive(char *fieldPrefix)
/* Return TRUE if the filter on one field, whose cart variables all start with fieldPrefix
 * (hgta_fil.v.<db>.<table>.<field>.), does filter.  The filter page saves every field with its
 * default value, which is a no-op. */
{
char var[1024];
safef(var, sizeof(var), "%s%s", fieldPrefix, filterCmpVar);
char *cmp = cartOptionalString(cart, var);
if (cmp != NULL)
    return isNotEmpty(cmp) && !sameString(cmp, "ignored");
safef(var, sizeof(var), "%s%s", fieldPrefix, filterPatternVar);
char *pat = cartOptionalString(cart, var);
if (pat != NULL)
    return isNotEmpty(pat) && !sameString(pat, "*");
safef(var, sizeof(var), "%s%s", fieldPrefix, filterRawQueryVar);
char *rawQuery = cartOptionalString(cart, var);
if (rawQuery != NULL)
    return !isEmpty(skipLeadingSpaces(rawQuery));
return TRUE;
}

static void addFilterArgs(struct curlArg **pList)
/* Add the filter variables of the fields that filter. */
{
struct curlArg *filterArgs = NULL;
struct hashEl *el, *list = cartFindPrefix(cart, hgtaFilterVarPrefix);
slSort(&list, hashElCmp);
for (el = list; el != NULL; el = el->next)
    {
    char *lastDot = strrchr(el->name, '.');
    char *fieldPrefix = cloneStringZ(el->name, lastDot - el->name + 1);
    // the output line limit of wiggle, BAM, VCF etc. lives with the filters
    if (sameString(lastDot + 1, filterMaxOutputVar) || filterFieldIsActive(fieldPrefix))
        addArg(&filterArgs, el->name, el->val);
    freeMem(fieldPrefix);
    }
hashElFreeList(&list);
if (filterArgs != NULL)
    {
    addCartArg(pList, hgtaFilterTable);
    slReverse(&filterArgs);
    while (filterArgs != NULL)
        slAddHead(pList, slPopHead(&filterArgs));
    }
}

static void addSubtrackMergeArgs(struct curlArg **pList)
/* Add the subtrack merge settings and the subtracks it uses. */
{
addCartPrefix(pList, hgtaSubtrackMergePrefix);
struct slRef *ref, *refList = trackDbListGetRefsToDescendantLeaves(curTrack->subtracks);
for (ref = refList; ref != NULL; ref = ref->next)
    {
    struct trackDb *tdb = ref->val;
    char selVar[512];
    safef(selVar, sizeof(selVar), "%s_sel", tdb->table);
    addCartArg(pList, selVar);
    }
slFreeList(&refList);
}

static boolean isOptionsPageOutput(char *output)
/* Return TRUE if this output type has an options page before the data is sent. */
{
return sameString(output, outSelectedFields) || sameString(output, outSequence) ||
       sameString(output, outBed) || sameString(output, outCustomTrack) ||
       sameString(output, outPalOptions);
}

static boolean isKnownNextStep(char *nextStep)
/* Return TRUE if nextStep is a do-variable this page can build a command for. */
{
static char *steps[] = {hgtaDoTopSubmit, hgtaDoPrintSelectedFields, hgtaDoGenomicDna,
    hgtaDoGenePredSequence, hgtaDoGetBed, hgtaDoGetCustomTrackFile};
return stringArrayIx(nextStep, steps, ArraySize(steps)) >= 0;
}

static void printBackLink()
/* Print a link back to the Table Browser main page. */
{
hPrintf("<P><A HREF='%s?%s'>Back to the Table Browser</A></P>\n",
    getScriptName(), cartSidUrlString(cart));
}

static void printMessagePage(char *message)
/* Print a page with a message and a link back to the main page. */
{
htmlOpen("Download with curl");
hPrintf("<P>%s</P>\n", message);
printBackLink();
htmlClose();
}

static boolean argsNeedSession(struct curlArg *args)
/* Return TRUE if the request uses a hub or a custom track.  Without an hgsid such a request
 * gets the captcha, see tableBrowserCaptchaSkip() in hg/lib/cart.c. */
{
struct curlArg *arg;
for (arg = args; arg != NULL; arg = arg->next)
    {
    if (startsWith("hub", arg->name) || sameString("genome", arg->name) ||
        startsWith("hub_", arg->val) || startsWith("ct_", arg->val))
        return TRUE;
    }
return FALSE;
}

void doCurlCommand(struct sqlConnection *conn, char *nextStep)
/* Show a curl command line that downloads the data that the button nextStep would send.
 * nextStep is hgtaDoTopSubmit on the main page.  If the output type has an options page,
 * the main page's button shows that page first, which then has its own curl button. */
{
if (!curlButtonEnabled())
    errAbort("Sorry, the curl command is not available on this server.");
char *output = cartUsualString(cart, hgtaOutputType, outPrimaryTable);
if (!isKnownNextStep(nextStep))
    errAbort("Unknown output step for the curl command.");
if (sameString(output, outPalOptions))
    {
    printMessagePage("Sorry, the curl command is not available for the "
        "multiple alignment protein output format.");
    return;
    }
if (sameString(nextStep, hgtaDoTopSubmit) && isOptionsPageOutput(output))
    {
    // the user still has to choose the options of this format, the page has a curl button
    doTopSubmit(conn);
    return;
    }
if (sameString(nextStep, hgtaDoGenePredSequence))
    {
    char *seqType = cartUsualString(cart, hgtaGeneSeqType, "genomic");
    if (!sameWord(seqType, "protein") && !sameWord(seqType, "mRNA"))
        {
        // genomic sequence has one more options page, which has a curl button
        doGenePredSequence(conn);
        return;
        }
    }

struct hash *hubsDone = hashNew(0);
char *url = catTwoStrings(hLocalHostCgiBinUrl(), "hgTables");
char *regionType = cartUsualString(cart, hgtaRegionType, hgtaRegionTypeGenome);
if (sameString(regionType, hgtaRegionTypeUserRegions) && userRegionsFileName() == NULL)
    regionType = hgtaRegionTypeGenome;
// the lists of regions and identifiers are read from the session
boolean hasLists = sameString(regionType, hgtaRegionTypeUserRegions) ||
    identifierFileName() != NULL;

struct curlArg *args = baseArgs(hubsDone);
addArg(&args, hgtaRegionType, regionType);
if (sameString(regionType, hgtaRegionTypeRange))
    addCartArg(&args, "position");
addArg(&args, hgtaOutputType, output);
addCartArg(&args, hgtaOutSep);
char *fileName = localOutFileName(cartUsualString(cart, hgtaOutFileName, ""));
char *localFileName = fileName;  // name of the file that curl -o writes
if (isNotEmpty(fileName))
    {
    addArg(&args, hgtaOutFileName, fileName);
    addCartArg(&args, hgtaCompressType);
    // "Get output" adds the compression suffix to the download name, see textOutInit()
    char *compressType = cartUsualString(cart, hgtaCompressType, textOutCompressNone);
    if (isNotEmpty(compressType) && !sameWord(compressType, textOutCompressNone))
        {
        char *suffix = getCompressSuffix(compressType);
        if (!endsWith(fileName, suffix))
            localFileName = catTwoStrings(fileName, suffix);
        }
    }
if (anyFilter())
    addFilterArgs(&args);
if (anyIntersection())
    {
    char *vars[] = {hgtaIntersectGroup, hgtaIntersectTrack, hgtaIntersectTable,
        hgtaIntersectOp, hgtaMoreThreshold, hgtaLessThreshold};
    char *boolVars[] = {hgtaInvertTable, hgtaInvertTable2};
    int i;
    addHubUrlForTable(&args, hubsDone, cartString(cart, hgtaIntersectTable));
    for (i = 0; i < ArraySize(vars); i++)
        addCartArg(&args, vars[i]);
    for (i = 0; i < ArraySize(boolVars); i++)
        addCartBoolArg(&args, boolVars[i]);
    }
if (anySubtrackMerge(database, curTable))
    addSubtrackMergeArgs(&args);
if (sameString(nextStep, hgtaDoPrintSelectedFields))
    addSelectedFieldArgs(&args);
else if (sameString(nextStep, hgtaDoGenomicDna))
    {
    char *vars[] = {"hgSeq.promoterSize", "hgSeq.downstreamSize", "hgSeq.granularity",
        "hgSeq.padding5", "hgSeq.padding3", "hgSeq.casing", "hgSeq.repMasking"};
    char *boolVars[] = {"hgSeq.promoter", "hgSeq.utrExon5", "hgSeq.cdsExon", "hgSeq.utrExon3",
        "hgSeq.intron", "hgSeq.downstream", "hgSeq.splitCDSUTR", "hgSeq.maskRepeats",
        "hgSeq.revComp"};
    int i;
    addCartArg(&args, hgtaGeneSeqType);
    for (i = 0; i < ArraySize(vars); i++)
        addCartArg(&args, vars[i]);
    for (i = 0; i < ArraySize(boolVars); i++)
        addCartBoolArg(&args, boolVars[i]);
    }
else if (sameString(nextStep, hgtaDoGenePredSequence))
    addCartArg(&args, hgtaGeneSeqType);
else if (sameString(nextStep, hgtaDoGetBed) || sameString(nextStep, hgtaDoGetCustomTrackFile))
    {
    char *vars[] = {"fbQual", "fbUpBases", "fbExonBases", "fbIntronBases", "fbDownBases",
        hgtaCtWigOutType};
    int i;
    for (i = 0; i < ArraySize(vars); i++)
        addCartArg(&args, vars[i]);
    addCartBoolArg(&args, hgtaPrintCustomTrackHeaders);
    // the track line settings are only used when there is a track line
    if (sameString(nextStep, hgtaDoGetCustomTrackFile) ||
        cartUsualBoolean(cart, hgtaPrintCustomTrackHeaders, FALSE))
        {
        char *ctVars[] = {hgtaCtName, hgtaCtDesc, hgtaCtVis, hgtaCtUrl};
        for (i = 0; i < ArraySize(ctVars); i++)
            addCartArg(&args, ctVars[i]);
        }
    }
boolean useSession = hasLists || argsNeedSession(args);
if (useSession)
    addArg(&args, "hgsid", cartSessionId(cart));
// skip the captcha, and do not set a cookie, see tableBrowserCaptchaSkip() in hg/lib/cart.c
addArg(&args, "noCookie", "1");
addArg(&args, nextStep, "1");
slReverse(&args);

struct dyString *options = dyStringNew(0);
dyStringAppend(options, "-s ");
if (isNotEmpty(fileName))
    {
    dyStringAppend(options, "-o ");
    appendShellQuoted(options, localFileName);
    dyStringAppend(options, " ");
    }
struct dyString *cmd = dyStringNew(0);
appendCurl(cmd, url, options->string, args);
dyStringFree(&options);

/* The page. */
htmlOpen("Download with curl");
hPrintf("<P>Paste the command below into a terminal (Linux, Mac or the Windows "
    "Subsystem for Linux). Windows 10 and 11 include curl: run the command in PowerShell, "
    "where it is called <TT>curl.exe</TT>. ");
hPrintf("<SPAN id='tbCurlWin' style='display:none'>The command below has been adapted for "
    "PowerShell. </SPAN>");
if (isNotEmpty(fileName))
    hPrintf("The output is written to the file <TT>%s</TT>. ", htmlEncode(localFileName));
else
    hPrintf("The output is printed to the terminal. To save it, set an output filename on the "
        "Table Browser page or add e.g. <TT>-o out.txt</TT> to the command. ");
hPrintf("</P>\n");
if (useSession)
    hPrintf("<P style='color:#a00000'><B>Note:</B> The command contains the ID of your "
        "Genome Browser session (<TT>hgsid</TT>), because it uses %s. "
        "It works only for a few days, until the session expires. Do not share the command: "
        "the session ID gives access to your custom tracks and settings. If you change these "
        "in the Table Browser, the command uses the new ones.</P>\n",
        hasLists ? "a list of identifiers or regions from your session" :
                   "data that is loaded through your session");

hPrintf("<button id='tbCurlCopy' data-target='tbCurlCmd'>Copy to clipboard</button>\n");
jsOnEventById("click", "tbCurlCopy", "copyToClipboard(event);");
hPrintf("<PRE id='tbCurlCmd' style='white-space:pre-wrap; word-break:break-all; "
    "background:#f4f4f4; padding:8px; border:1px solid #ccc'>%s</PRE>\n",
    htmlEncode(cmd->string));
// On Windows, make the command work in PowerShell: curl is an alias for Invoke-WebRequest
// there, a backslash does not continue a line, and a quote inside single quotes is doubled.
jsInline("if (navigator.userAgent.indexOf('Windows') >= 0) {\n"
    "  var pre = document.getElementById('tbCurlCmd');\n"
    "  pre.textContent = pre.textContent.replace(/^curl /, 'curl.exe ')"
    ".split(' \\\\\\n  ').join(' ').split(\"'\\\\''\").join(\"''\");\n"
    "  document.getElementById('tbCurlWin').style.display = 'inline';\n"
    "}\n");

printBackLink();
htmlClose();
dyStringFree(&cmd);
hashFree(&hubsDone);
}
