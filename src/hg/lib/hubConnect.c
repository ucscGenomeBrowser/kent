/* hubConnect - stuff to manage connections to track hubs.  Most of this is mediated through
 * the hubStatus table in the hgcentral database.  Here there are routines to translate between
 * hub symbolic names and hub URLs,  to see if a hub is up or down or sideways (up but badly
 * formatted) etc.  Note that there is no C structure corresponding to a row in the hubStatus 
 * table by design.  We just want field-by-field access to this. */

/* Copyright (C) 2014 The Regents of the University of California 
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "linefile.h"
#include "hash.h"
#include "dystring.h"
#include "sqlNum.h"
#include "jksql.h"
#include "hdb.h"
#include "net.h"
#include "trackHub.h"
#include "hubConnect.h"
#include "hui.h"
#include "errCatch.h"
#include "obscure.h"
#include "hgConfig.h"
#include "grp.h"
#include "udc.h"
#include "hubPublic.h"
#include "autoUpgrade.h"
#include "genark.h"
#include "asmAlias.h"
#include "cheapcgi.h"
#include "htmshell.h"
#include "quickLift.h"
#include "customTrack.h"
#include "trashDir.h"
#include "dupTrack.h"

boolean isHubTrack(char *trackName)
/* Return TRUE if it's a hub track. */
{
return startsWith(hubTrackPrefix, trackName);
}

char *hubEncode(struct trackDb *tdb, char *text)
/* Return text escaped for HTML if it belongs to a track hub or to a custom track, otherwise
 * return it unchanged.  A hub's trackDb, autoSql schema and data file are all written by a
 * stranger, so anything from them has to be escaped before it goes in the page.  A custom
 * track's data comes from outside too, and one person can drop a custom track into another
 * person's session with a link that carries hgt.customText, so it gets the same treatment;
 * customFactory.c strips JavaScript from the track and label lines but leaves the data
 * fields alone, and the data fields are what this is called on.  Our own tracks are a
 * different case: they put real HTML in fields on purpose - ClinVar's review-status stars,
 * the CRISPR track's links in an extra column, the <BR> in the Denisova schema comments -
 * and escaping those would print the markup instead of rendering it. */
{
if (text != NULL && tdb != NULL && (isHubTrack(tdb->track) || isCustomTrack(tdb->track)))
    return htmlEncode(text);
return text;
}

static char *hubStatusTableName = NULL;
static char *_hubPublicTableName = NULL;

static char *getHubStatusTableName()
/* return the hubStatus table name from the environment, 
 * or hg.conf, or use the default.  Cache the result */
{
if (hubStatusTableName == NULL)
    hubStatusTableName = cfgOptionEnvDefault("HGDB_HUB_STATUS_TABLE",
	    hubStatusTableConfVariable, defaultHubStatusTableName);

return hubStatusTableName;
}

static char *hubUrlForId(struct sqlConnection *conn, unsigned hubId)
/* Return the URL of the hub with this hubStatus id, or NULL.  Only reads hubStatus: unlike
 * hubFromId() it never fetches the hub.  Free with freeMem(). */
{
char query[1024];
sqlSafef(query, sizeof query, "select hubUrl from %s where id=%u", getHubStatusTableName(), hubId);
return sqlQuickString(conn, query);
}

char *hubPublicTableName()
/* Get the name of the table that lists public hubs.  Don't free the result. */
{
if (_hubPublicTableName == NULL)
    _hubPublicTableName = cfgOptionEnvDefault("HGDB_HUB_PUBLIC_TABLE", hubPublicTableConfVariable,
                                             defaultHubPublicTableName);
return _hubPublicTableName;
}

boolean hubPublicHasEmail(struct sqlConnection *conn)
/* Return TRUE if the public hubs table has an email column.  Mirrors with an older
 * hgcentral do not have it, so try to add it first.  If that fails, return FALSE. */
{
char *table = hubPublicTableName();
if (!sqlColumnExists(conn, table, "email"))
    autoUpgradeTableAddColumn(conn, table, "email", "varchar(255)", FALSE, "NULL");
return sqlColumnExists(conn, table, "email");
}

boolean hubConnectTableExists()
/* Return TRUE if the hubStatus table exists. */
{
struct sqlConnection *conn = hConnectCentral();
boolean exists = sqlTableExists(conn, getHubStatusTableName());
hDisconnectCentral(&conn);
return exists;
}

void hubConnectStatusFree(struct hubConnectStatus **pHub)
/* Free hubConnectStatus */
{
struct hubConnectStatus *hub = *pHub;
if (hub != NULL)
    {
    freeMem(hub->hubUrl);
    freeMem(hub->errorMessage);
    trackHubClose(&hub->trackHub);
    freez(pHub);
    }
}

void hubConnectStatusFreeList(struct hubConnectStatus **pList)
/* Free a list of dynamically allocated hubConnectStatus's */
{
struct hubConnectStatus *el, *next;

for (el = *pList; el != NULL; el = next)
    {
    next = el->next;
    hubConnectStatusFree(&el);
    }
*pList = NULL;
}

static void hubConnectRemakeTrackHubVar(struct cart *cart)
/* Remake trackHub cart variable if need be from various check box vars. */
{
if (cartVarExists(cart, hgHubConnectRemakeTrackHub))
    {
    struct slPair *hubVarList = cartVarsWithPrefix(cart, hgHubConnectHubVarPrefix);
    int prefixLength = strlen(hgHubConnectHubVarPrefix);
    struct dyString *trackHubs = dyStringNew(0);
    struct slPair *hubVar;
    boolean firstOne = TRUE;
    for (hubVar = hubVarList; hubVar != NULL; hubVar = hubVar->next)
        {
	if (cartBoolean(cart, hubVar->name))
	    {
	    if (firstOne)
		firstOne = FALSE;
	    else
		dyStringAppendC(trackHubs, ' ');
	    dyStringAppend(trackHubs, hubVar->name + prefixLength);
	    }
	}
    slPairFreeList(&hubVarList);

    // now see if we should quicklift any hubs.  Use the "quickLift." prefix
    // (with trailing dot) so unrelated vars like "quickLifted*" or
    // "quickLiftSourceDb" don't get matched and parsed as <hubId>.<db>.
    struct sqlConnection *conn = hConnectCentral();
    hubVarList = cartVarsWithPrefix(cart, "quickLift.");
    for (hubVar = hubVarList; hubVar != NULL; hubVar = hubVar->next)
        {
        unsigned hubNumber = atoi(hubVar->name + strlen("quickLift."));
        char *hubUrl = hubUrlForId(conn, hubNumber);
        if (hubUrl == NULL)
            continue;
        char *errorMessage;
        unsigned hubId = hubFindOrAddUrlInStatusTable(cart, hubUrl, &errorMessage);

        if (firstOne)
            firstOne = FALSE;
        else
            dyStringAppendC(trackHubs, ' ');
        dyStringPrintf(trackHubs, "%d:%s", hubId,(char *)hubVar->val);
        }
    hDisconnectCentral(&conn);

    cartSetString(cart, hubConnectTrackHubsVarName, trackHubs->string);
    dyStringFree(&trackHubs);
    cartRemove(cart, hgHubConnectRemakeTrackHub);
    }
}

struct slName *hubConnectHubsInCart(struct cart *cart)
/* Return list of track hub ids that are turned on. */
{
hubConnectRemakeTrackHubVar(cart);
char *trackHubString = cartOptionalString(cart, hubConnectTrackHubsVarName);
return slNameListFromString(trackHubString, ' ');
}

boolean trackHubHasDatabase(struct trackHub *hub, char *database) 
/* Return TRUE if hub has contents for database */
{
if (hub != NULL)
    {
    struct trackHubGenome *genomes = hub->genomeList;	/* List of associated genomes. */

    for(; genomes; genomes = genomes->next)
	if (sameString(genomes->name, database))
	    return TRUE;
    }
return FALSE;
}

static struct trackHub *fetchHub(struct hubConnectStatus *hubStatus, char **errorMessage)
{
struct errCatch *errCatch = errCatchNew();
struct trackHub *tHub = NULL;
boolean gotWarning = FALSE;
char *url = hubStatus->hubUrl;
*errorMessage = NULL;

char hubName[64];
safef(hubName, sizeof(hubName), "hub_%d", hubStatus->id);

if (errCatchStart(errCatch))
    tHub = trackHubOpen(url, cloneString(hubName)); // open hub
errCatchEnd(errCatch);
if (errCatch->gotError)
    {
    gotWarning = TRUE;
    *errorMessage = cloneString(errCatch->message->string);
    }
errCatchFree(&errCatch);

if (gotWarning)
    {
    return NULL;
    }

return tHub;
}

static boolean
hubTimeToCheck(struct hubConnectStatus *hub, char *notOkStatus)
/* check to see if enough time has passed to re-check a hub that
 * has an error status.  Use udcTimeout as the length of time to wait.*/
{
time_t checkTime = udcCacheTimeout();
return dateIsOlderBy(notOkStatus, "%F %T", checkTime);
}

/* Given a hub ID return associated status. Returns NULL if no such hub.  If hub
 * exists but has problems will return with errorMessage field filled in. */
struct hubConnectStatus *hubConnectStatusForIdExt(struct sqlConnection *conn, int id, char *replaceDb, char *newDb, char *quickLiftChain)
/* Given a hub ID return associated status. For quickLifted hubs, replace the db with our current db and
 * keep track of the quickLiftChain for updating trackDb later.*/
{
struct hubConnectStatus *hub = NULL;
char query[1024];
sqlSafef(query, sizeof(query), 
    "select hubUrl,status, errorMessage,lastNotOkTime, shortLabel from %s where id=%d", getHubStatusTableName(), id);
struct sqlResult *sr = sqlGetResult(conn, query);
char **row = sqlNextRow(sr);
if (row != NULL)
    {
    AllocVar(hub);
    hub->id = id;
    hub->hubUrl = cloneString(row[0]);
    hub->status = sqlUnsigned(row[1]);
    hub->errorMessage = cloneString(row[2]);
    hub->shortLabel = cloneString(row[4]);
    if (isEmpty(row[2]) || hubTimeToCheck(hub, row[3]))
	{
	char *errorMessage = NULL;
	hub->trackHub = fetchHub( hub, &errorMessage);
        if (hub->trackHub)
            hub->trackHub->hubStatus = hub;
	hub->errorMessage = cloneString(errorMessage);
	hubUpdateStatus( hub->errorMessage, hub);
	if (!isEmpty(hub->errorMessage))
	    {
            boolean isCollection = (strstr(hub->hubUrl, "hgComposite") != NULL);
            if (isCollection)
                warn("You created a <a href=\"/cgi-bin/hgCollection\"><b>Track "
         "Collection</b></a> that has expired and been removed. Track Collections "
         "expire 48 hours after their last use. <a href=\"/cgi-bin/hgSession\"><b>"
         "Save your session</b></a> to preserve collections long-term and to allow sharing.");
            // commenting this out, but leaving it in the source because we might use it later.
            //else
                //warn("Could not connect to hub \"%s\": %s", hub->shortLabel, hub->errorMessage);
	    }
        if ((hub->trackHub != NULL) && (replaceDb != NULL))
            {
            struct trackHubGenome *genome = hub->trackHub->genomeList;

            for(; genome; genome = genome->next)
                {
                if (sameString(genome->name, replaceDb))
                    {
                    genome->name = newDb;
                    hashAdd(hub->trackHub->genomeHash, newDb, genome);
                    genome->quickLiftChain = quickLiftChain;
                    genome->quickLiftDb = replaceDb;
                    }
                }
            }
	}
    }
sqlFreeResult(&sr);
return hub;
}

struct hubConnectStatus *hubConnectStatusForId(struct sqlConnection *conn, int id)
{
return hubConnectStatusForIdExt(conn, id, NULL, NULL, NULL);
}

struct hubConnectStatus *hubConnectStatusListFromCartAll(struct cart *cart)
/* Return list of all track hubs that are referenced by cart. */
{
struct hubConnectStatus *hubList = NULL, *hub;
struct slPair *pair, *pairList = cartVarsWithPrefix(cart, hgHubConnectHubVarPrefix);
struct sqlConnection *conn = hConnectCentral();
for (pair = pairList; pair != NULL; pair = pair->next)
    {
    // is this hub turned connected??
    if (differentString(pair->val, "1"))
        continue;

    int id = hubIdFromCartName(pair->name);
    hub = hubConnectStatusForId(conn, id);
    if (hub != NULL)
	{
        slAddHead(&hubList, hub);
	}
    }
slFreeList(&pairList);
hDisconnectCentral(&conn);
slReverse(&hubList);
return hubList;
}

void removeQuickListReference(struct cart *cart, unsigned hubId, char *toDb)
{
// for now we're deleting quickLifted ups that aren't to the current datbase
char buffer[4096];

safef(buffer, sizeof buffer, "quickLift.%d.%s", hubId, toDb);
cartRemove(cart, buffer);
cartSetString(cart, hgHubConnectRemakeTrackHub, "on");
}

struct hubConnectStatus *hubConnectStatusListFromCart(struct cart *cart, char *db)
/* Return list of track hubs that are turned on by user in cart. */
{
struct hubConnectStatus *hubList = NULL;
struct slName *name, *nameList = hubConnectHubsInCart(cart);
struct sqlConnection *conn = hConnectCentral();
for (name = nameList; name != NULL; name = name->next)
    {
    // items in trackHub statement may need to be quickLifted.  This is implied
    // by the hubStatus id followed by a colon and then a index into the quickLiftChain table
    struct hubConnectStatus *hub = NULL;
    char *copy = cloneString(name->name);
    char *colon = strchr(copy, ':');
    if (colon)
        *colon++ = 0;
    int id = sqlSigned(copy);
    if (colon == NULL)  // not quickLifted
        hub = hubConnectStatusForId(conn, id);
    else
        {
        char query[4096];
        sqlSafef(query, sizeof(query), "select fromDb, toDb, path from %s where id = \"%s\"", quickLiftChainTable(), colon);
        struct sqlResult *sr = sqlGetResult(conn, query);
        char **row;
        char *replaceDb = NULL;
        char *quickLiftChain = NULL;
        char *toDb = NULL;
        while ((row = sqlNextRow(sr)) != NULL)
            {
            replaceDb = cloneString(row[0]);
            toDb = cloneString(row[1]);
            quickLiftChain = cloneString(row[2]);
            break; // there's only one
            }
        sqlFreeResult(&sr);

        // Only attach the quickLift hub when we're on its destination db.
        // Side trips to other dbs leave the cart var alone so the lift is
        // still there when the user comes back.
        if ((db == NULL) || sameOk(toDb, hubConnectSkipHubPrefix(db)))
            hub = hubConnectStatusForIdExt(conn, id, replaceDb, toDb, quickLiftChain);
        }
    if (hub != NULL)
	{
	if (!isEmpty(hub->errorMessage) && (strstr(hub->hubUrl, "hgComposite") != NULL))
            {
            // custom collection hub has disappeared.   Remove it from cart
            cartSetString(cart, hgHubConnectRemakeTrackHub, "on");
            char buffer[1024];
            safef(buffer, sizeof buffer, "hgHubConnect.hub.%d", id);
            cartRemove(cart, buffer);
            }
        else
            slAddHead(&hubList, hub);
	}
    }
slFreeList(&nameList);
hDisconnectCentral(&conn);
slReverse(&hubList);
return hubList;
}

int hubIdFromCartName(char *cartName)
/* Given something like "hgHubConnect.hub.123" return 123 */
{
assert(startsWith("hgHubConnect.hub.", cartName));

char *ptr1 = strchr(cartName, '.');
char *ptr2 = strchr(ptr1 + 1, '.');

return sqlUnsigned(ptr2+1);
}

char *hubNameFromGroupName(char *groupName)
/* Given something like "hub_123_myWig" return hub_123.  A name that is not a hub's, like
 * "map", comes back unchanged. */
{
char *hubName = cloneString(groupName);
if (isHubTrack(hubName))
    {
    char *ptr2 = strchr(hubName + strlen(hubTrackPrefix), '_');
    if (ptr2 != NULL)
        *ptr2 = 0;
    }
return hubName;
}

unsigned hubIdFromTrackName(char *trackName)
/* Given something like "hub_123_myWig" return 123 */
{
assert(startsWith("hub_", trackName));
char *ptr1 = trackName;
ptr1 += 4;
char *ptr2 = strchr(ptr1, '_');

if (ptr2 == NULL)
    errAbort("hub track %s not in correct format\n", trackName);
char save = *ptr2;
*ptr2 = 0;
unsigned val = sqlUnsigned(ptr1);
*ptr2 = save;
return  val;
}

boolean hubIdFromTrackNameNoAbort(char *trackName, unsigned *retId)
/* Like hubIdFromTrackName(), but return FALSE instead of aborting when trackName is not
 * hub_<digits>_<rest>. */
{
if (trackName == NULL || !startsWith("hub_", trackName))
    return FALSE;
char *idStart = trackName + strlen("hub_");
size_t idLen = strspn(idStart, "0123456789");
if (idLen == 0 || idLen > 9 || idStart[idLen] != '_')   // 9 digits always fit in an unsigned
    return FALSE;
char idBuf[16];
safencpy(idBuf, sizeof idBuf, idStart, idLen);
*retId = sqlUnsigned(idBuf);
return TRUE;
}

static char *hubUrlForTrack(char *trackName)
/* Return the URL of the hub that trackName belongs to, or NULL if there is none. */
{
unsigned hubId;
if (!hubIdFromTrackNameNoAbort(trackName, &hubId))
    return NULL;
struct sqlConnection *conn = hConnectCentral();
char *hubUrl = hubUrlForId(conn, hubId);
hDisconnectCentral(&conn);
return hubUrl;
}

boolean hubConnectTrackFileAllowed(char *trackName, char *url)
/* Return TRUE if url, a file named in a setting of the track, may be read.  This is for
 * settings that are not checked when the hub is loaded.  The answer depends on where the
 * track comes from: a hub, a custom track or the assembly's own trackDb.  A copy of a track
 * (see dupTrack.h) comes from where its source does. */
{
trackName = dupTrackSkipToSourceName(trackName);
if (!isHubTrack(trackName) && !isCustomTrack(trackName))
    return trackHubUrlAllowed(url);
if (trackHubFileAllowed(NULL, url))
    return TRUE;
/* A hub in trash or session data does not count as a local one here. */
char *hubUrl = hubUrlForTrack(trackName);
boolean allowed = hubUrl != NULL && !isTrashOrSessionDataPath(hubUrl)
                  && trackHubFileAllowed(hubUrl, url);
freeMem(hubUrl);
return allowed;
}

static boolean hasDotDot(char *path)
/* Return TRUE if one of the components of path is "..". */
{
char *s;
for (s = stringIn("..", path);  s != NULL;  s = stringIn("..", s + 1))
    {
    if ((s == path || s[-1] == '/') && (s[2] == '/' || s[2] == '\0'))
        return TRUE;
    }
return FALSE;
}

static boolean detailsFilesMayBeCopied(char *value)
/* Check the value of one of the settings that name files for the details page, a list of
 * name=file or name|file.  Return FALSE if hgc would refuse one of the files in a hub that a
 * CGI wrote. */
{
boolean ok = TRUE;
char *copy = cloneString(value);
char *s, *next;
for (s = copy;  ok && s != NULL;  s = next)
    {
    next = strpbrk(s, "=|, \t");
    if (next != NULL)
        *next++ = 0;
    if (s[0] == '/')
        {
        trackHubResolveLocalDots(s);
        ok = trackHubFileAllowed(NULL, s);
        }
    }
freeMem(copy);
return ok;
}

boolean hubConnectMayCopySetting(struct trackDb *tdb, char *name, char *value)
/* Return TRUE if a CGI that writes a hub (a track collection or a quickLift hub) may copy this
 * setting of tdb into it.  A setting that names a file by its full path is copied only if tdb
 * may use that file where it is now.  One that names a file with ".." is not copied, since it
 * would name another file from the new hub.  The settings for the details page are copied only
 * if hgc will read their files for a track of the new hub. */
{
if (value == NULL)
    return TRUE;
if (sameString(name, "detailsUrls") || sameString(name, "detailsTabUrls")
    || sameString(name, "detailsStaticTable") || sameString(name, "extraDetailsTable"))
    return detailsFilesMayBeCopied(value);
boolean isHtml = sameString(name, "html");
if (!isHtml && !trackSettingIsFile(name))
    return TRUE;

/* Look at the name as the reader of the new hub will. */
char *path = trimSpaces(cloneString(value));
if (isHtml)
    {
    char *skipped;
    while ((skipped = trimSpaces(hubConnectSkipHubPrefix(path))) != path)
        path = skipped;
    }
if (isRemoteUrl(path))
    return TRUE;
if (hasDotDot(path))
    return FALSE;
if (path[0] != '/')
    return TRUE;
trackHubResolveLocalDots(path);
if (trackHubFileAllowed(NULL, path))
    return TRUE;
char *trackName = dupTrackSkipToSourceName(tdb->track);
if (!isHubTrack(trackName) && !isCustomTrack(trackName))
    return trackHubUrlAllowed(path);
char *hubUrl = hubUrlForTrack(trackName);
boolean allowed = trackHubFileAllowed(hubUrl, path);
freeMem(hubUrl);
return allowed;
}

char *hubConnectSkipHubPrefix(char *trackName)
/* Given something like "hub_123_myWig" return myWig.  Don't free this, it's not allocated */
{
if(!startsWith("hub_", trackName))
    return trackName;

// a hub's own genome or track can be called hub_<something> without an id; keep it as is
char *afterId = strchr(trackName + 4, '_');
if (afterId == NULL)
    return trackName;
return afterId + 1;
}

struct hubConnectStatus *hubFromIdNoAbort(unsigned hubId)
/* Given a hub ID number, return corresponding trackHub structure. */
{
struct sqlConnection *conn = hConnectCentral();
struct hubConnectStatus *status = hubConnectStatusForId(conn, hubId);
hDisconnectCentral(&conn);
return status;
}

struct hubConnectStatus *hubFromId(unsigned hubId)
/* Given a hub ID number, return corresponding trackHub structure. 
 * ErrAbort if there's a problem. */
{
struct hubConnectStatus *status = hubFromIdNoAbort(hubId);
if (status == NULL)
    errAbort("The hubId %d was not found", hubId);
if (!isEmpty(status->errorMessage))
    errAbort("%s", status->errorMessage);
return status;
}

static struct trackDb *findSuperTrack(struct trackDb *tdbList, char *trackName)
/*  discover any supertracks, and if there are some add them 
 *  to the subtrack list of the supertrack */
{
struct trackDb *tdb;
struct trackDb *p = NULL;
struct trackDb *next;

for(tdb = tdbList; tdb; tdb = next)
    {
    /* save away the next pointer becuase we may detach this node and
     * add it to its supertrack parent */
    next = tdb->next;
    /* Walk up the chain: a supertrack may sit inside another supertrack, and
     * neither is in tdbList, so an outer one is only named by an ancestor of a
     * track that is.  Only an immediate child is added as a subtrack. */
    struct trackDb *ancestor;
    for (ancestor = tdb->parent; ancestor != NULL; ancestor = ancestor->parent)
	{
	if (sameString(trackName, ancestor->track))
	    {
	    /* found a supertrack with the right name */
	    p = ancestor;
	    if (ancestor == tdb->parent)
		slAddHead(&p->subtracks, tdb);
	    break;
	    }
	}
    }

return p;
}


void hubConnectAddDescription(char *database, struct trackDb *tdb)
/* Fetch tdb->track's html description (or nearest ancestor's non-empty description)
 * and store in tdb->html. */
{
unsigned hubId = hubIdFromTrackName(tdb->track);
struct hubConnectStatus *hub = hubFromId(hubId);
struct trackHubGenome *hubGenome = trackHubFindGenome(hub->trackHub, database);
trackHubPolishTrackNames(hub->trackHub, tdb);
trackHubAddDescription(hubGenome->trackDbFile, tdb);
}

static void addQuickToHash(struct hash *hash, char *chain, char *db)
{
hashAdd(hash, "quickLiftUrl", chain);
hashAdd(hash, "quickLiftDb", db);
}

static void assignQuickLift(struct trackDb *tdbList, char *quickLiftChain, char *db)
/* step through a trackDb list and assign a quickLift chain to each track */
{
if (tdbList == NULL)
    return;

struct trackDb *tdb;
for(tdb = tdbList; tdb; tdb = tdb->next)
    {
    assignQuickLift(tdb->subtracks, quickLiftChain, db);

    addQuickToHash( tdb->settingsHash, quickLiftChain, db);

    /* every ancestor, since a supertrack may itself be a member of another supertrack */
    struct trackDb *ancestor;
    for (ancestor = tdb->parent; ancestor != NULL; ancestor = ancestor->parent)
        addQuickToHash( ancestor->settingsHash, quickLiftChain, db);
    }
}

void quickLiftAssignChainOne(struct trackDb *tdb, char *quickLiftChain, char *db)
/* Assign a quickLift chain to one track.  See hubConnect.h. */
{
/* trackDbHashSettings(), because settingsHash is built lazily and a native tdb that
 * nothing has asked for a setting yet still has none.  hashReplace(), because a
 * track can be stamped on more than one request path, and hashAdd() would leave the
 * first stamp shadowed underneath the second.  refs #37788 */
struct hash *settings = trackDbHashSettings(tdb);
hashReplace(settings, "quickLiftUrl", quickLiftChain);
hashReplace(settings, "quickLiftDb", db);
}

// a string to define trackDb for quickLift chain
char *chainTdbString = 
    "shortLabel %s Chain\n"
    "longLabel %s Chain\n"
    "type bigChain %s\n"
    "bigDataUrl %s\n"
    "quickLiftUrl %s\n"
    "quickLiftDb %s\n"
    "otherTwoBitUrl %s\n";

// a string to define trackDb for quickLift chain
char *controlTdbString = 
    "shortLabel Alignment Differences\n"
    "longLabel Alignment Differences\n"
    "type bigQuickLiftChain %s\n"
    "chainType reverse\n"
    "bigDataUrl %s\n"
    "quickLiftUrl %s\n"
    "quickLiftDb %s\n"
    "otherTwoBitUrl %s\n";

static struct trackDb *makeQuickLiftChainTdb(struct trackHubGenome *hubGenome,  struct hubConnectStatus *hub)
// make a trackDb entry for a quickLift chain
{
struct trackDb *tdb;

AllocVar(tdb);

char buffer[4096];
safef(buffer, sizeof buffer, "hub_%d_quickLiftChain", hub->id);
tdb->table = tdb->track = cloneString(buffer);
char otherTwoBitFile[4096];
hNibForChrom(hubGenome->quickLiftDb, NULL, otherTwoBitFile);
safef(buffer, sizeof buffer, controlTdbString, hubGenome->quickLiftDb, hubGenome->quickLiftChain, hubGenome->quickLiftChain, hubGenome->quickLiftDb, otherTwoBitFile);
tdb->settings = cloneString(buffer);
tdb->settingsHash = trackDbSettingsFromString(tdb, buffer);
trackDbFieldsFromSettings(tdb);
tdb->visibility = tvDense;

return tdb;
}

static struct trackDb *fixForQuickLift(struct trackDb *tdbList, struct trackHubGenome *hubGenome, struct hubConnectStatus *hub)
// assign a quickLift chain to the tdbList and make a trackDb entry for the chain. 
{
assignQuickLift(tdbList, hubGenome->quickLiftChain, hub->trackHub->defaultDb);

struct trackDb *quickLiftTdb = makeQuickLiftChainTdb(hubGenome, hub);
quickLiftTdb->grp = tdbList->grp;
slAddHead(&tdbList, quickLiftTdb);

return tdbList;
}

struct trackDb *hubConnectAddHubForTrackAndFindTdb( char *database, 
    char *trackName, struct trackDb **pTdbList, struct hash *trackHash)
/* Go find hub for trackName (which will begin with hub_), and load the tracks
 * for it, appending to end of list and adding to trackHash.  Return the
 * trackDb associated with trackName. This will also fill in the html fields,
 * but just for that track and it's parents. */ 
{
unsigned hubId = hubIdFromTrackName(trackName);
struct hubConnectStatus *hub = hubFromId(hubId);
struct trackHubGenome *hubGenome = trackHubFindGenome(hub->trackHub, database);
if (hubGenome == NULL)
    {
    /* Usually a link to a track of an assembly hub (g=hub_<id>_<track>) was opened in a cart
     * that is on another assembly.  On a web page say so, and how to get out of it; hubApi
     * answers in JSON and the command line has no links, so they get the short message. */
    char *script = cgiScriptName();
    struct trackHubGenome *firstGenome = hub->trackHub->genomeList;
    if (cgiIsOnWeb() && (script == NULL || !endsWith(script, "hubApi")) && firstGenome != NULL)
        {
        /* hubUrl= with genome= connects any kind of hub: a track hub on hg19 needs it as much
         * as an assembly hub, or its tracks are not there when the page opens. */
        char *genomeName = trackHubSkipHubName(firstGenome->name);
        struct dyString *openArgs = dyStringNew(0);
        cgiEncodeIntoDy("hubUrl", hub->hubUrl, openArgs);
        cgiEncodeIntoDy("genome", genomeName, openArgs);
        errAbort("Cannot find genome %s in hub %s"
            "<p>The track <b>%s</b> belongs to the track hub above, but this hub has no data "
            "for the assembly <b>%s</b> that the Genome Browser is showing now. This happens "
            "when a link to a track names a different assembly than the one in your current "
            "Genome Browser session, or names no assembly at all.</p>"
            "<p>To continue:</p><ul>"
            "<li><a href='../cgi-bin/hgTracks?%s'>Open the assembly <b>%s</b> of this hub</a>, "
            "then open the track's settings from there.</li>"
            "<li>Or <a href='../cgi-bin/hgGateway?db=%s'>go back to the assembly %s</a>.</li>"
            "<li>If you keep seeing this error, "
            "<a href='../cgi-bin/cartReset'>reset all Genome Browser settings</a>. This removes "
            "your track settings and connected hubs, but not your saved sessions.</li></ul>",
            database, hub->hubUrl, trackHubSkipHubName(trackName), database,
            openArgs->string, genomeName, database, database);
        }
    errAbort("Cannot find genome %s in hub %s", database, hub->hubUrl);
    }
boolean foundFirstGenome = FALSE;
struct hash *trackDbNameHash = newHash(5);
struct trackDb *tdbList = hubAddTracks(hub, database, &foundFirstGenome, trackDbNameHash, NULL);
char *fixTrackName = cloneString(trackName);
trackHubFixName(fixTrackName);
rAddTrackListToHash(trackHash, tdbList, NULL, FALSE);
if (pTdbList != NULL)
    *pTdbList = slCat(*pTdbList, tdbList);
struct trackDb *tdb = hashFindVal(trackHash, fixTrackName);
if (tdb == NULL) 
    // superTracks aren't in the hash... look in tdbList
    tdb = findSuperTrack(tdbList, fixTrackName);

if (tdb == NULL) 
    errAbort("Can't find track %s in %s", fixTrackName, hub->trackHub->url);

/* Add html for track and parents. */
/* Note: this does NOT add the HTML for supertrack kids */
struct trackDb *parent;
for (parent = tdb; parent != NULL; parent = parent->parent)
    trackHubAddDescription(hubGenome->trackDbFile, parent);

return tdb;
}

static char *getDbList(struct trackHub *tHub, int *pCount)
/* calculate dbList for hubStatus table from trackHub */
{
struct hashEl *hel;
struct dyString *dy = dyStringNew(1024);
struct hashCookie cookie = hashFirst(tHub->genomeHash);
int dbCount = 0;
while ((hel = hashNext(&cookie)) != NULL)
    {
    dbCount++;
    dyStringPrintf(dy,"%s,", hel->name);
    }
*pCount = dbCount;

return dy->string;
}

static void insertHubUrlInStatus(char *url)
/* add a url to the hubStatus table */
{
struct sqlConnection *conn = hConnectCentral();
char query[4096];
char *statusTable = getHubStatusTableName();

sqlGetLockWithTimeout(conn, "central_hubStatus", 15);

// Try to grab a row right before we insert but after the lock.
sqlSafef(query, sizeof(query), "select id from %s where hubUrl = \"%s\"", statusTable, url);
struct sqlResult *sr = sqlGetResult(conn, query);

if (sqlNextRow(sr) == NULL)  // if we got something from this query, someone added it right before we locked it
    {
    if (sqlFieldIndex(conn, statusTable, "firstAdded") >= 0)
        sqlSafef(query, sizeof(query), "insert into %s (hubUrl,shortLabel,longLabel,dbCount,dbList,status,lastOkTime,lastNotOkTime,errorMessage,firstAdded) values (\"%s\",\"\",\"\",0,NULL,0,\"\",\"\",\"\",now())", statusTable, url);
    else
        sqlSafef(query, sizeof(query), "insert into %s (hubUrl) values (\"%s\")",
	statusTable, url);
    sqlUpdate(conn, query);
    }
sqlFreeResult(&sr);
sqlReleaseLock(conn, "central_hubStatus");
hDisconnectCentral(&conn);
}

static unsigned getHubId(char *url, char **errorMessage)
/* find id for url in hubStatus table */
{
struct sqlConnection *conn = hConnectCentral();
char query[4096];
char **row;
boolean foundOne = FALSE;
int id = 0;

char *statusTableName = getHubStatusTableName();
sqlSafef(query, sizeof(query), "select id,errorMessage from %s where hubUrl = \"%s\"", statusTableName, url);

struct sqlResult *sr = sqlGetResult(conn, query);

while ((row = sqlNextRow(sr)) != NULL)
    {
    if (foundOne)
	errAbort("more than one line in %s with hubUrl %s\n", 
	    statusTableName, url);

    foundOne = TRUE;

    char *thisId = row[0], *thisError = row[1];

    if (!isEmpty(thisError))
	*errorMessage = cloneString(thisError);

    id = sqlUnsigned(thisId);
    }
sqlFreeResult(&sr);

hDisconnectCentral(&conn);

return id;
}

static struct hubConnectStatus *getAndSetHubStatus( struct cart *cart, char *url, 
    boolean set)
/* make sure url is in hubStatus table, fetch the hub to get latest
 * labels and db information.
 * Set the cart variable to turn the hub on if set == TRUE.  
 */
{
char *errorMessage = NULL;
unsigned id;

/* first see if url is in hubStatus table */
if ((id = getHubId(url, &errorMessage)) == 0)
    {
    /* the url is not in the hubStatus table, add it */
    insertHubUrlInStatus(url);
    if ((id = getHubId(url, &errorMessage)) == 0)
	{
	errAbort("opened hub, but could not get it out of the hubStatus table");
	}
    }

/* allocate a hub */
struct hubConnectStatus *hub = NULL;

AllocVar(hub);
hub->id = id;
hub->hubUrl = cloneString(url);

/* new fetch the contents of the hub to fill in the status table */
struct trackHub *tHub = fetchHub( hub, &errorMessage);
if (tHub != NULL)
    hub->trackHub = tHub;
if (errorMessage != NULL)
    hub->errorMessage = cloneString(errorMessage);

/* update the status table with the lastest label and database information */
hubUpdateStatus( errorMessage, hub);

/* if we're turning on the hub, set the cart variable */
if (set)
    {
    char hubName[32];
    safef(hubName, sizeof(hubName), "%s%u", hgHubConnectHubVarPrefix, id);
    cartSetString(cart, hubName, "1");
    }

return hub;
}

unsigned hubFindOrAddUrlInStatusTable(struct cart *cart, char *url, char **errorMessage)
/* find this url in the status table, and return its id and errorMessage (if an errorMessage exists) */
{
int id = 0;

*errorMessage = NULL;

if ((id = getHubId(url, errorMessage)) > 0)
    return id;

getAndSetHubStatus( cart, url, FALSE);

if ((id = getHubId(url, errorMessage)) == 0)
    errAbort("inserted new hubUrl %s, but cannot find it", url);

return id;
}

// global to hold hubUrl we added if any
static struct hubConnectStatus *gNewHub = NULL;

struct hubConnectStatus  *hubConnectNewHub()
/* return the hub for the hubUrl we added (if any) */
{
return gNewHub;
}

static void disconnectHubsSamePrefix(struct cart *cart, char *url)
/* disconnect all the hubs with the same prefix */
{
char *prefix = cloneString(url);
char *ptr = strrchr(prefix, '/');
if (ptr == NULL)
    return;
*ptr = 0;

char query[2048];
sqlSafef(query, sizeof(query), "select id from %s where hubUrl like  \"%s%%\"", getHubStatusTableName(), prefix);

struct sqlConnection *conn = hConnectCentral();
struct sqlResult *sr = sqlGetResult(conn, query);
char **row;
while ((row = sqlNextRow(sr)) != NULL)
    {
    int id = sqlUnsigned(row[0]);
    char buffer[512];

    safef(buffer, sizeof(buffer), "hgHubConnect.hub.%d", id);
    cartRemove(cart, buffer);
    }
sqlFreeResult(&sr);

hDisconnectCentral(&conn);
}

static char  *checkForNew( struct cart *cart)
/* see if the user just typed in a new hub url, or we have one or more hubUrl 
 * on the command line.  Return the new database if there is one. */
{
char *newDatabase = NULL;
boolean doClear = FALSE;
char *assemblyDb = cartOptionalString(cart, hgHubGenome);
char *wantFirstDb = cartOptionalString(cart, hgHubDoFirstDb);

struct slName *urls = cartOptionalSlNameList(cart, hgHubDataClearText);
if (urls)
    doClear = TRUE;
else
    urls  = cartOptionalSlNameList(cart, hgHubDataText);

if (urls == NULL)
    return NULL;

for(; urls; urls = urls->next)
    {
    char *url = cloneString(urls->name);
    if (doClear)
        disconnectHubsSamePrefix(cart, url);

    trimSpaces(url);

    // go and grab the hub and set the cart variables to connect it
    struct hubConnectStatus *hub;
    gNewHub = hub = getAndSetHubStatus( cart, url, TRUE);

    if (newDatabase == NULL)  // if we haven't picked a new database yet
        {
        if ((wantFirstDb != NULL) && (hub->trackHub != NULL)) // choose the first db
            newDatabase = hub->trackHub->defaultDb;
        else if (assemblyDb != NULL)
            {
            // Check to see if the user specified an assembly within
            // an assembly hub.
            struct trackHub *trackHub = hub->trackHub;
            if (trackHub != NULL)
                {
                struct trackHubGenome *genomeList = trackHub->genomeList;

                for(; genomeList; genomeList = genomeList->next)
                    {
                    // genome= can give the bare name or the full name; a track hub's genome
                    // can itself be a hub_<id>_ name from another hub.  refs #30832
                    if (sameString(assemblyDb, genomeList->name)
                        || sameString(assemblyDb, hubConnectSkipHubPrefix(genomeList->name)))
                        {
                        if (hub->errorMessage)
                            errAbort("Hub error: %s", hub->errorMessage);
                        newDatabase = genomeList->name;
                        break;
                        }
                    }
                }
            }
        }
    }

cartRemove(cart, hgHubDataClearText);
cartRemove(cart, hgHubDataText);
cartRemove(cart, hgHubDoFirstDb);
cartRemove(cart, hgHubGenome);
return newDatabase;
}

unsigned hubResetError(char *url)
/* clear the error for this url in the hubStatus table,return the id */
{
struct sqlConnection *conn = hConnectCentral();
char query[512];

sqlSafef(query, sizeof(query), "select id from %s where hubUrl = \"%s\"", getHubStatusTableName(), url);
unsigned id = sqlQuickNum(conn, query);

if (id == 0)
    errAbort("could not find url %s in status table (%s)\n", 
	url, getHubStatusTableName());

sqlSafef(query, sizeof(query), "update %s set errorMessage=\"\" where hubUrl = \"%s\"", getHubStatusTableName(), url);

sqlUpdate(conn, query);
hDisconnectCentral(&conn);

return id;
}

unsigned hubClearStatus(char *url)
/* drop the information about this url from the hubStatus table */
{
struct sqlConnection *conn = hConnectCentral();
char query[512];

sqlSafef(query, sizeof(query), "select id from %s where hubUrl = \"%s\"", getHubStatusTableName(), url);
unsigned id = sqlQuickNum(conn, query);

if (id == 0)
    errAbort("could not find url %s in status table (%s)\n", 
	url, getHubStatusTableName());

sqlSafef(query, sizeof(query), "delete from %s where hubUrl = \"%s\"", getHubStatusTableName(), url);

sqlUpdate(conn, query);
hDisconnectCentral(&conn);

return id;
}

void hubDisconnect(struct cart *cart, char *url)
/* drop the information about this url from the hubStatus table, and 
 * the cart variable the references this hub */
{
/* clear the hubStatus table */
unsigned id = hubClearStatus(url);

/* remove the cart variable */
char buffer[1024];
safef(buffer, sizeof buffer, "hgHubConnect.hub.%d", id);
cartRemove(cart, buffer);
}

void hubUpdateStatus(char *errorMessage, struct hubConnectStatus *hub)
/* set the error message in the hubStatus table */
{
struct sqlConnection *conn = hConnectCentral();
char query[1024 * 1024];
struct trackHub *tHub = NULL;

if (hub != NULL)
    tHub = hub->trackHub;

if (errorMessage != NULL)
    {
    // make sure there is no newline at the end.  This should be unneccesary
    // but there are many, many places where newlines are added in calls
    // to warn and errAbort
    char buffer[64 * 1024];
    safecpy(buffer, sizeof buffer, errorMessage);
    while (lastChar(buffer) == '\n')
	buffer[strlen(buffer) - 1] = '\0';
    sqlSafef(query, sizeof(query),
	"update %s set errorMessage=\"%s\", lastNotOkTime=now() where id=%d",
	getHubStatusTableName(), buffer, hub->id);
    sqlUpdate(conn, query);
    }
else if (tHub != NULL)
    {
    int dbCount = 0;
    char *dbList = getDbList(tHub, &dbCount);
    // users may include quotes in their hub names requiring escaping
    sqlSafef(query, sizeof(query),
	"update %s set shortLabel=\"%s\",longLabel=\"%s\",dbCount=\"%d\",dbList=\"%s\",errorMessage=\"\",lastOkTime=now() where id=%d",
	getHubStatusTableName(), tHub->shortLabel, tHub->longLabel, 
	dbCount, dbList,
	hub->id);
    sqlUpdate(conn, query);
    }
hDisconnectCentral(&conn);
}

static void grpListAddHubName(struct grp *grpList, struct trackHub *hub)
/* Add the hub name to the groups defined by a hub. */
{
char buffer[4096];

for (; grpList; grpList = grpList->next)
    {
    safef(buffer, sizeof buffer, "%s_%s", hub->name, grpList->name);
    grpList->name = cloneString(buffer);
    safef(buffer, sizeof buffer, "Hub: %s : %s", hub->shortLabel, grpList->label);
    grpList->label = cloneString(buffer);
    }
}

struct trackDb *hubAddTracks(struct hubConnectStatus *hub, char *database, boolean *foundFirstGenome, struct hash *trackDbNameHash, struct grp **hubGroups)
/* Load up stuff from data hub and append to list. The hubUrl points to
 * a trackDb.ra format file. Only the first example of a genome gets to 
 * populate groups, the others get a group for the trackHub.  A particular 
 * trackDb is only read once even if referenced from more than one hub.  */
{
struct trackDb *tdbList = NULL;
/* Load trackDb.ra file and make it into proper trackDb tree */
struct trackHub *trackHub = hub->trackHub;

if (trackHub != NULL)
    {
    struct trackHubGenome *hubGenome = trackHubFindGenome(trackHub, database);
    if ((hubGenome == NULL) || hashLookup(trackDbNameHash,  hubGenome->trackDbFile))
        hubGenome = NULL; // we already saw this trackDb, so ignore this stanza
    else
        hashStore(trackDbNameHash,  hubGenome->trackDbFile);

    if (hubGenome != NULL)
	{
        // add groups
	if (hubGenome->groups != NULL)
            {
            struct grp *list = readGroupRa(hubGenome->groups);
            grpListAddHubName(list, hub->trackHub);

            if (hubGroups)
                *hubGroups = slCat(*hubGroups, list);
            }

        tdbList = trackHubAddTracksGenome(hubGenome);

        if (tdbList && hubGenome->quickLiftChain)
            tdbList = fixForQuickLift(tdbList, hubGenome, hub);
	}
    }
return tdbList;
}

static struct grp *grpFromHub(struct hubConnectStatus *hub)
/* Make up a grp structur from hub */
{
struct grp *grp;
AllocVar(grp);
char name[16];
safef(name, sizeof(name), "hub_%d", hub->id);
grp->name = cloneString(name);
if (startsWith("Quick", hub->shortLabel))
    grp->label = hub->shortLabel;
else
    {
    char buffer[4096];
    safef(buffer, sizeof buffer, "Hub: %s", hub->shortLabel);
    grp->label = cloneString(buffer);
    }
return grp;
}

struct trackDb *hubCollectTracks( char *database,  struct grp **pGroupList)
/* Generate trackDb structures for all the tracks in attached hubs.  
 * Make grp structures for each hub. Returned group list is reversed. */
{
// return the cached copy if it exists
static struct trackDb *hubTrackDbs;
static struct grp *hubGroups;

if (hubTrackDbs != NULL)
    {
    if (pGroupList != NULL)
	*pGroupList = hubGroups;
    return hubTrackDbs;
    }

struct hubConnectStatus *hub, *hubList =  hubConnectGetHubs();
struct trackDb *tdbList = NULL;
boolean foundFirstGenome = FALSE;
struct hash *trackDbNameHash = newHash(5);
for (hub = hubList; hub != NULL; hub = hub->next)
    {
    if (isEmpty(hub->errorMessage))
	{
        /* error catching in so it won't just abort  */
        struct errCatch *errCatch = errCatchNew();
        if (errCatchStart(errCatch))
	    {
	    struct trackDb *thisList = hubAddTracks(hub, database, &foundFirstGenome, trackDbNameHash, &hubGroups);
	    tdbList = slCat(tdbList, thisList);
	    }
        errCatchEnd(errCatch);
        if (errCatch->gotError)
	    {
	    warn("%s", errCatch->message->string);
	    hubUpdateStatus( errCatch->message->string, hub);
	    }
	else
	    {
            struct grp *grp = grpFromHub(hub);
            slAddHead(&hubGroups, grp);
	    hubUpdateStatus(NULL, hub);
	    }

        errCatchFree(&errCatch);
	}
    else
        {
        /* create an empty group to hold the error message. */
        struct grp *grp = grpFromHub(hub);
        grp->errMessage = hub->errorMessage;
        slAddHead(&hubGroups, grp);
        }
    }

hubTrackDbs = tdbList;
if (pGroupList != NULL)
    *pGroupList = hubGroups;
return tdbList;
}

static struct hubConnectStatus *globalHubList;

struct hubConnectStatus *hubConnectGetHubs()
/* return the static global to the track data hubs */
{
return globalHubList;
}

struct trackHub *hubConnectGetHub(char *hubUrl)
/* Return the connected hub for hubUrl, or NULL if not found.  Do not free result. */
{
struct hubConnectStatus *status;
for (status = globalHubList;  status != NULL;  status = status->next)
    {
    if (sameString(status->hubUrl, hubUrl))
        return status->trackHub;
    }
return NULL;
}

struct trackHub *hubConnectGetHubForDb(char *db)
/* Return the connected hub for db, or NULL if not found.  Do not free result. */
{
if (!startsWith("hub_", db))
    return NULL;
unsigned hubId = hubIdFromTrackName(db);
struct hubConnectStatus *status;
for (status = globalHubList;  status != NULL;  status = status->next)
    {
    if (status->id == hubId)
        return status->trackHub;
    }
return NULL;
}

static unsigned lookForUndecoratedDb(char *name)
// Look for this undecorated in the attached assembly hubs
{
struct trackHubGenome *genome = trackHubGetGenomeUndecorated(name);

if (genome == NULL)
    return FALSE;

struct trackHub *trackHub = genome->trackHub;

if ((trackHub != NULL) && (trackHub->hubStatus != NULL))
    return trackHub->hubStatus->id;
return 0;
}

static unsigned lookForGenarkHub(struct sqlConnection *conn, struct cart *cart, char *genarkPrefix, char *name, boolean *added)
// See if genark hosts an assembly hub for this accession; if so attach it
// and return its hub id (0 if genark doesn't have it, or the attach failed).
{
char query[4096];
char buffer[4096];
sqlSafef(query, sizeof query, "select hubUrl from %s where gcAccession='%s'", genarkTableName(), name);
if (sqlQuickQuery(conn, query, buffer, sizeof buffer))
    {
    char url[4096];
    safef(url, sizeof url, "%s/%s", genarkPrefix, buffer);

    struct hubConnectStatus *status = getAndSetHubStatus( cart, url, TRUE);

    if (status)
        {
        *added = TRUE;
        return status->id;
        }
    }
return 0;
}

static boolean lookForLonelyHubs(struct cart *cart, struct hubConnectStatus  *hubList, char **newDatabase, char *genarkPrefix)
// We go through the hubs and see if any of them reference an assembly
// that is NOT currently loaded, but we know a URL to load it.
{
struct sqlConnection *conn = hConnectCentral();
if (!sqlTableExists(conn, genarkTableName()))
    return FALSE;

boolean added = FALSE;

struct hubConnectStatus  *hub;
for(hub = hubList; hub; hub = hub->next)
    {
    struct trackHub *tHub = hub->trackHub;
    if (tHub == NULL)
        continue;

    struct trackHubGenome *genomeList = tHub->genomeList, *genome;

    for(genome = genomeList; genome; genome = genome->next)
        {
        char *name = genome->name;

        // a non-NULL twoBitPath means this genome carries its own sequence,
        // i.e. it's a real assembly hub, not just a track hub naming an
        // assembly it expects to find hosted elsewhere.  Its own declared
        // GCA/GCF accession is what should be displayed -- don't redirect it
        // to a different, merely "equivalent" hub via asmAlias.
        if (genome->twoBitPath != NULL)
            continue;

        char *aliasName = asmAliasFind(name);

        // if the assembly is already active under its alias (a classic
        // database, or a hub already attached under that name), there's
        // nothing more to do
        if (hDbIsActive(aliasName))
            continue;

        char buffer[4096];
        unsigned newId = 0;

        // Prefer keeping the hub on the accession exactly as the hub author
        // declared it: only fall back to an asmAlias-equivalent accession
        // if the declared one isn't available anywhere -- not already
        // attached, and genark doesn't host it either.
        char *targetName = name;
        if (!(newId = lookForUndecoratedDb(name)))
            newId = lookForGenarkHub(conn, cart, genarkPrefix, name, &added);

        if (!newId && differentString(aliasName, name))
            {
            targetName = aliasName;
            if (!(newId = lookForUndecoratedDb(aliasName)))
                newId = lookForGenarkHub(conn, cart, genarkPrefix, aliasName, &added);
            }

        // if we found an id, change some names to use it as a decoration
        if (newId)
            {
            safef(buffer, sizeof buffer, "hub_%d_%s", newId, targetName);

            genome->name = cloneString(buffer);

            // genome was registered in tHub->genomeHash under its original
            // name when the hub was parsed; trackHubFindGenome() looks
            // genomes up by name through that hash, so re-register it under
            // its new name now that we've renamed it in place, the same way
            // hubConnectStatusForIdExt() does for quickLifted hubs.
            hashAdd(tHub->genomeHash, genome->name, genome);
            hashAdd(tHub->genomeHash, hubConnectSkipHubPrefix(genome->name), genome);

            // if our new database is an undecorated db (either as the hub
            // author declared it, or its asmAlias-equivalent form), decorate it
            if (*newDatabase && (sameString(*newDatabase, name) || sameString(*newDatabase, aliasName)))
                *newDatabase = cloneString(buffer);
            }
        }
    }

hDisconnectCentral(&conn);
return added;
}

static char *getCuratedHubPrefix()
/* figure out what sandbox we're in. */
{
char *curatedHubPrefix = cfgOption("curatedHubPrefix");
if (isEmpty(curatedHubPrefix))
    curatedHubPrefix = "public";

return curatedHubPrefix;
}

static boolean genarkCurated(char *dirPath, char **hubUrl)
/* Given a dirPath to a GenArk hub, find the appropriate hub.txt */
{
boolean ret = FALSE;
if (dirPath != NULL && isDirectory(dirPath))
    {
    *hubUrl = NULL;
    char *prefix = getCuratedHubPrefix();

    /* Try <prefix>.hub.txt first */
    char candidate[4096];
    safef(candidate, sizeof candidate, "%s/%s.hub.txt", dirPath, prefix);
    if (fileExists(candidate))
        {
        *hubUrl = cloneString(candidate);
	ret = TRUE;
        }
    else	/* no specific 'prefix.hub.txt' than simply use the 'hub.txt' */
        {
        safef(candidate, sizeof candidate, "%s/hub.txt", dirPath);
        if (fileExists(candidate))
	    {
	    *hubUrl = cloneString(candidate);
	    ret = TRUE;
	    }
        }
    }

return ret;
}


// nibPath: hub:/gbdb/hs1/hubs - 'hs1' style
// nibPath: hub:/gbdb/genark/GCF/036/323/735/GCF_036323735.1 - GenArk style

boolean hubConnectGetCuratedUrl(char *db, char **hubUrl)
/* Check to see if this db is a curated hub and if so return its hubUrl */
{
struct sqlConnection *conn = hConnectCentral();
char query[4096];
sqlSafef(query, sizeof query, "SELECT nibPath from %s where name = '%s' AND nibPath like '%s%%'",
          dbDbTable(), db, hubCuratedPrefix);

char *dir = sqlQuickString(conn, query);
boolean ret = !isEmpty(dir);
hDisconnectCentral(&conn);

if (hubUrl != NULL) // if user passed in hubUrl, calculate what it should be
    {
    *hubUrl = NULL;
    if (!isEmpty(dir))   // this is a curated hub
        {
        char *path = dir + sizeof(hubCuratedPrefix) - 1;
        char url[4096];
        safef(url, sizeof url, "%s/%s", path, getCuratedHubPrefix());
	if (isDirectory(url))	// 'hs1' style curated hub
	    {
	    safef(url, sizeof url, "%s/%s/hub.txt", path,getCuratedHubPrefix());
            *hubUrl = cloneString(url);
	    }
	else
	    {
	    if (genarkCurated(path, hubUrl))
		{
                ret = TRUE;
		}
	    }
        }
    }

return ret;
}

boolean hubConnectIsCurated(char *db)
/* Look in the dbDb table to see if this hub is curated. */
{
return hubConnectGetCuratedUrl(db, NULL);
}

static boolean hubUrlInCuratedDir(char *dir, char *hubUrl)
/* Return TRUE if hubUrl is <dir>/<prefix>/hub.txt ('hs1' style) or
 * <dir>/<prefix>.hub.txt or <dir>/hub.txt (GenArk style). */
{
int dirLen = strlen(dir);
if (dirLen == 0 || !startsWith(dir, hubUrl) || hubUrl[dirLen] != '/')
    return FALSE;
char *rest = hubUrl + dirLen + 1;
char *slash = strchr(rest, '/');
if (slash == NULL)          // GenArk
    return endsWith(rest, "hub.txt");
if (slash > rest)           // hs1, with a non-empty <prefix>
    return sameString(slash + 1, "hub.txt");
return FALSE;
}

boolean hubConnectIsCuratedHubUrl(char *db, char *hubUrl)
/* Return TRUE if hubUrl is any of the curated copies of the assembly hub for db,
 * whichever curatedHubPrefix (alpha, beta, public, a sandbox name) it belongs to.
 * hubConnectGetCuratedUrl() only returns the copy this server's curatedHubPrefix
 * points to, so a link made on one sandbox fails that test on every other one.
 * The copies all sit in the dbDb nibPath directory. */
{
if (isEmpty(db) || isEmpty(hubUrl) || strstr(hubUrl, "..") != NULL)
    return FALSE;
struct sqlConnection *conn = hConnectCentral();
char query[4096];
sqlSafef(query, sizeof query, "SELECT nibPath from %s where name = '%s' AND nibPath like '%s%%'",
          dbDbTable(), db, hubCuratedPrefix);
char *nibPath = sqlQuickString(conn, query);
hDisconnectCentral(&conn);
if (isEmpty(nibPath))
    return FALSE;

// lookForCuratedHubs() stores the hub.txt URL after hReplaceGbdb(), which picks
// gbdbLoc1 or gbdbLoc2 per file.  On a mirror the directory and the hub.txt can
// resolve differently, so try the raw path and both replacements.
char *dir = nibPath + strlen(hubCuratedPrefix);
boolean ret = hubUrlInCuratedDir(dir, hubUrl);
if (!ret)
    {
    char *loc1Dir = hReplaceGbdbLocal(dir);
    ret = hubUrlInCuratedDir(loc1Dir, hubUrl);
    freeMem(loc1Dir);
    }
char *gbdbLoc2 = cfgOption("gbdbLoc2");
if (!ret && gbdbLoc2 != NULL && startsWith("/gbdb/", dir))
    {
    char *loc2Dir = replaceChars(dir, "/gbdb/", gbdbLoc2);
    ret = hubUrlInCuratedDir(loc2Dir, hubUrl);
    freeMem(loc2Dir);
    }
freeMem(nibPath);
return ret;
}

boolean hubConnectIdIsCuratedHub(char *db, unsigned hubId)
/* Return TRUE if the hub with this hubStatus id is a curated copy of the assembly
 * hub for db (see hubConnectIsCuratedHubUrl).  Only reads the hub's URL: unlike
 * hubFromId() it never fetches the hub, so an id taken from a CGI parameter
 * cannot make us open or re-check an arbitrary hub. */
{
struct sqlConnection *conn = hConnectCentral();
char *hubUrl = hubUrlForId(conn, hubId);
hDisconnectCentral(&conn);
boolean ret = hubConnectIsCuratedHubUrl(db, hubUrl);
freeMem(hubUrl);
return ret;
}

boolean hubConnectIdHasGenome(unsigned hubId, char *genome)
/* Return TRUE if the hub with this hubStatus id lists genome, with or without its hub_<id>_
 * prefix, in the dbList that hubStatus keeps for it.  Like hubConnectIdIsCuratedHub() this
 * only reads hubStatus and never fetches the hub. */
{
struct sqlConnection *conn = hConnectCentral();
char query[1024];
sqlSafef(query, sizeof query, "select dbList from %s where id=%u", getHubStatusTableName(), hubId);
char *dbList = sqlQuickString(conn, query);
hDisconnectCentral(&conn);
boolean ret = FALSE;
if (dbList != NULL)
    {
    struct slName *name, *list = slNameListFromComma(dbList);
    for (name = list; name != NULL && !ret; name = name->next)
        ret = sameString(trackHubSkipHubName(name->name), genome);
    slFreeList(&list);
    freeMem(dbList);
    }
return ret;
}

boolean hubConnectIsCuratedDb(char *database)
/* Return TRUE if database is a curated hub assembly.  For an attached hub assembly,
 * hub_<id>_<genome>, the attached hub must be the curated hub itself.  A hub is free to
 * name one of its genomes after a curated assembly, and taking that name alone reads the
 * genome's dbDb fields, including defaultPos and organism, from the curated assembly
 * rather than from the hub.  refs #38867 */
{
char *undecorated = trackHubSkipHubName(database);
if (!trackHubDatabase(database))
    return hubConnectIsCurated(undecorated);
struct trackHubGenome *genome = trackHubGetGenome(database);
if ((genome == NULL) || (genome->trackHub == NULL))
    return FALSE;
return hubConnectIsCuratedHubUrl(undecorated, genome->trackHub->url);
}

static int lookForCuratedHubs(struct cart *cart, char *db,  char *curatedHubPrefix)
/* Check to see if db is a curated hub which will require the hub to be attached. 
 * The variable curatedHubPrefix has the release to use (alpha, beta, public, or a user name ) */
{
struct sqlConnection *conn = hConnectCentral();
char query[4096];
sqlSafef(query, sizeof query, "SELECT nibPath from %s where name = '%s' AND nibPath like '%s%%'",
          dbDbTable(), db, hubCuratedPrefix);

char *dir = cloneString(sqlQuickString(conn, query));
hDisconnectCentral(&conn);

if (!isEmpty(dir))
    {
    char *path = &dir[sizeof hubCuratedPrefix - 1];
    char urlBuf[4096];
    safef(urlBuf, sizeof urlBuf, "%s/%s", path, curatedHubPrefix);
    char *url = NULL;
    if (isDirectory(urlBuf))	// 'hs1' style curated hub
	{
	safef(urlBuf, sizeof urlBuf, "%s/%s/hub.txt", path, curatedHubPrefix);
	url = hReplaceGbdb(urlBuf);
	}
    else	// GenArk style curated hub
	{
	safef(urlBuf, sizeof urlBuf, "%s/%s.hub.txt", path, curatedHubPrefix);
	if (fileExists(urlBuf))
	    url = hReplaceGbdb(urlBuf);
	else
	    {
	    safef(urlBuf, sizeof urlBuf, "%s/hub.txt", path);
	    url = hReplaceGbdb(urlBuf);
	    }
	}

    struct hubConnectStatus *status = getAndSetHubStatus( cart, url, TRUE);

    if (status && isEmpty(status->errorMessage))
	{
	char buffer[4096];
	/* For GenArk-style hubs the hub.txt names the genome by accession
	 * (e.g. GCF_036323735.1), not by the dbDb browser name (e.g. rn8).
	 * Use the actual genome name from the fetched hub so that the cart
	 * db matches what is registered in hubAssemblyHash.  The genome
	 * name is already hub-decorated (hub_<id>_<genomeName>) at this
	 * point, so use it directly.
	  */
	char *genomeName = db;
	if (status->trackHub && status->trackHub->genomeList)
           genomeName = trackHubSkipHubName(status->trackHub->genomeList->name);
	safef(buffer, sizeof buffer, "hub_%d_%s", status->id, genomeName);

        cartSetString(cart, "db", buffer);
        if (cgiOptionalString("db"))
            {
            /* user specified db on URL, we need to decorate and put it back. */
            cgiVarSet("db",  cloneString(buffer));
            }

        return status->id;
        }
    else
        {
        if (status && isNotEmpty(status->errorMessage))
            errAbort("Hub error: url %s: error  %s.", url, status->errorMessage);
        else
            errAbort("Cannot open hub %s.", url);
        }

    }
return 0;
}

void hubConnectPortHubStatus(struct cart *cart)
/* When a session has been saved on a different host it may have cart variables that reference hubStatus id's
 * that are different than what the local machine has.  Look for these cases using the "assumesHub" cart variable
 * that maps id numbers to URL's. */
{
char *assumesHubStr = cartOptionalString(cart, "assumesHub");
if (assumesHubStr == NULL)
    return;

struct slPair *pairs = slPairListFromString(assumesHubStr, FALSE);
for(; pairs; pairs = pairs->next)
    {
    char *url = (char *)pairs->val;
    unsigned sessionHubId = atoi(pairs->name);
    char *errMessage;
    unsigned localHubId = hubFindOrAddUrlInStatusTable(cart, url, &errMessage);

    if (localHubId != sessionHubId)  // the hubStatus id on the local machine is different than in the session
        {
        // first look for visibility and settings for tracks on this hub
        char wildCard[4096];

        safef(wildCard, sizeof wildCard, "hub_%d_*", sessionHubId);
        struct slPair *cartVars = cartVarsLike(cart, wildCard);

        for(; cartVars; cartVars = cartVars->next)
            {
            char *rest = trackHubSkipHubName(cartVars->name);
            char newVarName[4096];

            // add the new visibility/setting
            safef(newVarName, sizeof newVarName, "hub_%d_%s", localHubId, rest);
            cartSetString(cart, newVarName, cartVars->val);

            // remove the old visibility/setting
            cartRemove(cart, cartVars->name);
            }

        // the list of copies of this hub's tracks; their cart vars, hub_<id>_dup_N_*, were
        // renamed above with the hub's own
        dupTrackRenameHub(cart, sessionHubId, localHubId);

        // if the current db is an assembly hub on this remapped hub,
        // rewrite the db value and any db-keyed cart vars (e.g. "position.<db>")
        char oldHubDbPrefix[64];
        safef(oldHubDbPrefix, sizeof oldHubDbPrefix, "hub_%u_", sessionHubId);
        char *db = cartOptionalString(cart, "db");
        if (db != NULL && startsWith(oldHubDbPrefix, db))
            {
            char oldDb[4096];
            char newDb[4096];
            safef(oldDb, sizeof oldDb, "%s", db);
            safef(newDb, sizeof newDb, "hub_%u_%s", localHubId, oldDb + strlen(oldHubDbPrefix));

            // rename cart vars whose key ends with ".<oldDb>" (e.g. position.<db>)
            char dbWildCard[4096];
            safef(dbWildCard, sizeof dbWildCard, "*.%s", oldDb);
            struct slPair *dbKeyedVars = cartVarsLike(cart, dbWildCard);
            for (; dbKeyedVars; dbKeyedVars = dbKeyedVars->next)
                {
                int prefixLen = strlen(dbKeyedVars->name) - strlen(oldDb);
                char newName[4096];
                safef(newName, sizeof newName, "%.*s%s", prefixLen, dbKeyedVars->name, newDb);
                cartSetString(cart, newName, dbKeyedVars->val);
                cartRemove(cart, dbKeyedVars->name);
                }

            cartSetString(cart, "db", newDb);
            }

        // turn on this remapped hub
        char hubName[4096];
        cartSetString(cart, hgHubConnectRemakeTrackHub, "on");
        safef(hubName, sizeof(hubName), "%s%u", hgHubConnectHubVarPrefix, localHubId);
        cartSetString(cart, hubName, "1");

        // remove the old hub connection
        safef(hubName, sizeof(hubName), "%s%u", hgHubConnectHubVarPrefix, sessionHubId);
        cartRemove(cart, hubName);
        }
    }

cartRemove(cart, "assumesHub");
}

char *hubConnectLoadHubs(struct cart *cart)
/* load the track data hubs.  Set a static global to remember them */
{
char *dbSpec = asmAliasFindUnlessGenArk(cartOptionalString(cart, "db"));
char *curatedHubPrefix = getCuratedHubPrefix();
if (dbSpec != NULL)
    {
    /* An assembly that came from an attached hub keeps that hub.  A hub is free to name one of
     * its genomes after a curated assembly, and attaching the curated hub of that name here
     * replaces the assembly the cart is on with a different one.  refs #38867 */
    char *undecorated = trackHubSkipHubName(dbSpec);
    unsigned hubId;
    if (!hubIdFromTrackNameNoAbort(dbSpec, &hubId) || hubConnectIdIsCuratedHub(undecorated, hubId))
        lookForCuratedHubs(cart, undecorated, curatedHubPrefix);
    }

char *newDatabase = checkForNew( cart);
newDatabase = asmAliasFindUnlessGenArk(newDatabase);
cartSetString(cart, hgHubConnectRemakeTrackHub, "on");

hubConnectPortHubStatus(cart);

// hubConnectPortHubStatus may have rewritten db to point at a remapped assembly hub id
dbSpec = asmAliasFindUnlessGenArk(cartOptionalString(cart, "db"));

struct hubConnectStatus  *hubList =  hubConnectStatusListFromCart(cart, dbSpec);

char *genarkPrefix = cfgOption("genarkHubPrefix");
if (genarkPrefix && lookForLonelyHubs(cart, hubList, &newDatabase, genarkPrefix))
    hubList = hubConnectStatusListFromCart(cart, dbSpec);

globalHubList = hubList;

return newDatabase;
}

char *hubNameFromUrl(char *hubUrl)
/* Given the URL for a hub, return its hub_# name. */
{
if (hubUrl == NULL)
    return NULL;

char query[PATH_LEN*4];
sqlSafef(query, sizeof(query), "select concat('hub_', id) from %s where hubUrl = '%s'",
         getHubStatusTableName(), hubUrl);
struct sqlConnection *conn = hConnectCentral();
char *name = sqlQuickString(conn, query);
hDisconnectCentral(&conn);
return name;
}

static boolean isGenarkHubUrl(char *name, char *hubUrl)
/* Return TRUE if hubUrl is the GenArk hub of the assembly with this accession. */
{
char *genark = genarkUrl(name);
boolean ret = (genark != NULL && sameString(genark, hubUrl));
freeMem(genark);
return ret;
}

char *hubConnectPortableDb(char *db, char **retHubUrl)
/* Return the name that selects assembly db in any cart, also one that has never connected
 * db's hub, and set *retHubUrl to the URL of a hub that has to be connected with it, or NULL.
 * A native assembly, an unparseable name or a hub that is no longer in hubStatus come back
 * unchanged with no URL; the curated or GenArk copy of an assembly (hub_<id>_hs1,
 * hub_<id>_GCF_...) comes back as the bare name, which the cart reconnects by itself; any other
 * assembly hub comes back as its bare name with the hub's URL, to use as genome= with hubUrl=.
 * Do not free either result.  The last answer is kept, since menuBar() and the page can both
 * ask for the same db. */
{
static char *lastDb = NULL, *lastName = NULL, *lastHubUrl = NULL;
*retHubUrl = NULL;
unsigned hubId;
if (!hubIdFromTrackNameNoAbort(db, &hubId))
    return db;
if (lastDb != NULL && sameString(lastDb, db))
    {
    *retHubUrl = lastHubUrl;
    return lastName;
    }
char *name = trackHubSkipHubName(db);
/* The hub of the cart's own assembly is already loaded, so take its URL from memory; any other
 * hub costs a hubStatus query, which never fetches the hub. */
char *hubUrl;
if (trackHubDatabase(db))
    hubUrl = cloneString(trackHubGetGenome(db)->trackHub->url);
else
    {
    struct sqlConnection *conn = hConnectCentral();
    hubUrl = hubUrlForId(conn, hubId);
    hDisconnectCentral(&conn);
    }
char *portableName = db;
char *portableHubUrl = NULL;
if (isNotEmpty(hubUrl))
    {
    /* The bare name is enough only when this hub is the curated or GenArk copy of that name.
     * A user hub may call its own assembly "hg38" or "GCF_000001405.40", and the bare name
     * would then open ours instead of theirs.  Most hub traffic is GenArk, so for an accession
     * ask about GenArk first. */
    boolean isAccession = (startsWith("GCF_", name) || startsWith("GCA_", name));
    boolean bareIsEnough = isAccession ?
        (isGenarkHubUrl(name, hubUrl) || hubConnectIsCuratedHubUrl(name, hubUrl)) :
        (hubConnectIsCuratedHubUrl(name, hubUrl) || isGenarkHubUrl(name, hubUrl));
    portableName = name;
    if (!bareIsEnough)
        portableHubUrl = hubUrl;
    }
freeMem(lastDb);
freeMem(lastHubUrl);
lastDb = cloneString(db);
lastName = lastDb + (portableName - db);    // portableName points into db
lastHubUrl = cloneString(portableHubUrl);
freeMem(hubUrl);
*retHubUrl = lastHubUrl;
return lastName;
}

char *hubConnectDbUrlArgs(char *db)
/* Return the CGI arguments, URL-encoded and without a leading '&', that select the assembly db in
 * any cart, also one that has never connected db's hub: "db=<name>" for a native assembly, a
 * curated hub such as hs1 or a GenArk assembly (the cart connects those from the name), else
 * "hubUrl=<url>&genome=<name>".  A bare "db=hub_<id>_<name>" only works in a cart that is
 * already connected to that hub, and hub ids differ between servers; a cart without the hub
 * silently falls back to the default assembly.  Use this for every link that can be opened
 * outside the current cart: share links, URLs put into the address bar, links in email.
 * A hub that is no longer in hubStatus has nothing better to offer: its db comes back as
 * db=hub_<id>_<name>, which still only works in a cart connected to it.  Costs up to four
 * hgcentral queries for a hub assembly (see hubConnectPortableDb()), none for a native one.
 * Free the result with freeMem(). */
{
struct dyString *dy = dyStringNew(0);
char *hubUrl;
char *name = hubConnectPortableDb(db, &hubUrl);
if (hubUrl == NULL)
    cgiEncodeIntoDy("db", name, dy);
else
    {
    cgiEncodeIntoDy("hubUrl", hubUrl, dy);
    cgiEncodeIntoDy("genome", name, dy);
    }
return dyStringCannibalize(&dy);
}

void addPublicHubsToHubStatus(struct cart *cart, struct sqlConnection *conn, char *publicTable, char  *statusTable)
/* Add urls in the hubPublic table to the hubStatus table if they aren't there already */
{
char query[1024];
sqlSafef(query, sizeof(query),
        "select %s.hubUrl from %s left join %s on %s.hubUrl = %s.hubUrl where %s.hubUrl is NULL",
        publicTable, publicTable, statusTable, publicTable, statusTable, statusTable);
struct sqlResult *sr = sqlGetResult(conn, query);
char **row;
while ((row = sqlNextRow(sr)) != NULL)
    {
    char *errorMessage = NULL;
    char *url = row[0];

    // add this url to the hubStatus table
    hubFindOrAddUrlInStatusTable(cart, url, &errorMessage);
    }
}

struct hash *buildPublicLookupHash(struct sqlConnection *conn, char *publicTable, char *statusTable,
        struct hash **pHash)
/* Return a hash linking hub URLs to struct hubEntries.  Also make pHash point to a hash that just stores
 * the names of the public hubs (for use later when determining if hubs were added by the user) */
{
struct hash *hubLookup = newHash(5);
struct hash *publicLookup = newHash(5);
char query[512];
bool hasDescription = sqlColumnExists(conn, publicTable, "descriptionUrl");
if (hasDescription)
    sqlSafef(query, sizeof(query), "select p.hubUrl,p.shortLabel,p.longLabel,p.dbList,"
            "s.errorMessage,s.id,p.descriptionUrl from %s p,%s s where p.hubUrl = s.hubUrl",
	    publicTable, statusTable);
else
    sqlSafef(query, sizeof(query), "select p.hubUrl,p.shortLabel,p.longLabel,p.dbList,"
            "s.errorMessage,s.id from %s p,%s s where p.hubUrl = s.hubUrl",
	    publicTable, statusTable);

struct sqlResult *sr = sqlGetResult(conn, query);
char **row;
while ((row = sqlNextRow(sr)) != NULL)
    {
    struct hubEntry *hubInfo = hubEntryTextLoad(row, hasDescription);
    hubInfo->tableHasDescriptionField = hasDescription;
    hashAddUnique(hubLookup, hubInfo->hubUrl, hubInfo);
    hashStore(publicLookup, hubInfo->hubUrl);
    }
sqlFreeResult(&sr);
*pHash = publicLookup;
return hubLookup;
}
