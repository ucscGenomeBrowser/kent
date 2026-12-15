/* Stuff to help handle a track that is a duplicate of a another - sharing data
 * and type, but having it's own cart settings. */

#include "common.h"
#include "hash.h"
#include "dystring.h"
#include "cart.h"
#include "dupTrack.h"
#include "ra.h"
#include "portable.h"
#include "trashDir.h"

static char *dupFileNameFromCart(struct cart *cart)
/* Return the name of the trash file holding the dupe track stanzas, or NULL.  The value comes
 * out of the cart, so only use it if it names a file the server itself made. */
{
char *dupFileName = cartUsualString(cart, DUP_TRACKS_VAR, NULL);
if (dupFileName != NULL && !isServerUserFilePath(dupFileName))
    return NULL;
return dupFileName;
}

/* A copy of a track is named dup_N_<track>, N a small number.  A copy of a hub track keeps the
 * hub's prefix in front, hub_<id>_dup_N_<track>, so that it is still a hub track to every test
 * of a name (isHubTrack()), and so that it is escaped, renamed and removed like the hub's own
 * tracks: the text of a hub is not ours. */

static char *afterNumberedPrefix(char *name, char *prefix)
/* If name starts with prefix, then a number, then '_', return the rest, else NULL. */
{
if (name == NULL || !startsWith(prefix, name))
    return NULL;
char *s = name + strlen(prefix);
if (!isdigit(s[0]))
    return NULL;
s = skipNumeric(s);
if (s[0] != '_')
    return NULL;
return s + 1;
}

boolean isDupTrack(char *track)
/* determine if track name refers to a copy of a track (dup_N_track or hub_ID_dup_N_track) */
{
char *afterHub = afterNumberedPrefix(track, "hub_");
return afterNumberedPrefix(afterHub != NULL ? afterHub : track, DUP_TRACK_PREFIX) != NULL;
}

char *dupTrackSkipToSourceName(char *dupeTrackName)
/* If it looks like it's a dupe track return the name of the track it copies:
 * dup_N_track gives track, hub_ID_dup_N_track gives hub_ID_track.  Otherwise return the name. */
{
char *afterHub = afterNumberedPrefix(dupeTrackName, "hub_");
if (afterHub != NULL)
    {
    char *rest = afterNumberedPrefix(afterHub, DUP_TRACK_PREFIX);
    if (rest == NULL)
        return dupeTrackName;
    struct dyString *dy = dyStringNew(0);
    dyStringAppendN(dy, dupeTrackName, afterHub - dupeTrackName);
    dyStringAppend(dy, rest);
    return dyStringCannibalize(&dy);
    }
char *rest = afterNumberedPrefix(dupeTrackName, DUP_TRACK_PREFIX);
return (rest != NULL) ? rest : dupeTrackName;
}

static char *makeDupName(char *sourceName, int n)
/* Return the name of copy n of sourceName */
{
char *source = dupTrackSkipToSourceName(sourceName);
char *afterHub = afterNumberedPrefix(source, "hub_");
struct dyString *dy = dyStringNew(0);
if (afterHub != NULL)
    dyStringPrintf(dy, "%.*s%s%d_%s", (int)(afterHub - source), source, DUP_TRACK_PREFIX, n,
                   afterHub);
else
    dyStringPrintf(dy, "%s%d_%s", DUP_TRACK_PREFIX, n, source);
return dyStringCannibalize(&dy);
}

static void dupTrackWriteList(struct cart *cart, struct dupTrack *list)
/* Write the copies in list to a new trash file and point the cart at it.  An existing file is
 * never changed: once a session is saved it is a link to that session's own file, and other
 * people may load the same session. */
{
struct tempName dupTn;
trashDirDateFile(&dupTn, "dup", "dup", ".ra");
FILE *f = mustOpen(dupTn.forCgi, "w");
struct dupTrack *dup;
for (dup = list; dup != NULL; dup = dup->next)
    {
    if (dup != list)
	fputc('\n', f);
    struct slPair *tag;
    for (tag = dup->tagList; tag != NULL; tag = tag->next)
	fprintf(f, "%s %s\n", tag->name, (char *)(tag->val));
    }
carefulClose(&f);
cartSetString(cart, DUP_TRACKS_VAR, dupTn.forCgi);
}

/* The cart vars of a track are the track's own (its visibility), track.<setting>, and a few
 * with an underscore.  Any other track_* var may well belong to another track, e.g. to the copy
 * dup_0_foo_bar of the track foo_bar when the track is dup_0_foo. */
static char *trackUnderscoreVars[] = {"_sel", "_imgOrd", "_hideKids"};

static void cartCloneConfigVarsForTrack(struct cart *cart, char *track, char *newTrack)
/* Copy the cart vars of track (see above) to the same vars of newTrack. */
{
struct dyString *var = dyStringNew(0);
struct dyString *newVar = dyStringNew(0);
char *val = cartOptionalString(cart, track);
if (val != NULL)
    cartSetString(cart, newTrack, val);
int i;
for (i = 0; i < ArraySize(trackUnderscoreVars); i++)
    {
    dyStringClear(var);
    dyStringPrintf(var, "%s%s", track, trackUnderscoreVars[i]);
    val = cartOptionalString(cart, var->string);
    if (val != NULL)
        {
        dyStringClear(newVar);
        dyStringPrintf(newVar, "%s%s", newTrack, trackUnderscoreVars[i]);
        cartSetString(cart, newVar->string, val);
        }
    }
dyStringClear(var);
dyStringPrintf(var, "%s.", track);
dyStringClear(newVar);
dyStringPrintf(newVar, "%s.", newTrack);
cartCloneVarsWithPrefix(cart, var->string, newVar->string);
dyStringFree(&var);
dyStringFree(&newVar);
}

static void cartRemoveConfigVarsForTrack(struct cart *cart, char *track)
/* Remove the cart vars of track (see above). */
{
cartRemove(cart, track);
struct dyString *var = dyStringNew(0);
int i;
for (i = 0; i < ArraySize(trackUnderscoreVars); i++)
    {
    dyStringClear(var);
    dyStringPrintf(var, "%s%s", track, trackUnderscoreVars[i]);
    cartRemove(cart, var->string);
    }
dyStringClear(var);
dyStringPrintf(var, "%s.", track);
cartRemovePrefix(cart, var->string);
dyStringFree(&var);
}

char *dupTrackInCartAndTrash(char *sourceTrack, struct cart *cart, struct trackDb *sourceTdb)
/* Update cart vars to reflect existance of duplicate of sourceTrack, whose trackDb is
 * sourceTdb.  sourceTrack may also be a copy of sourceTdb, whose settings the new copy then
 * starts with.  Also write out a new dupe track trash file */
{
if (sourceTdb == NULL)
    errAbort("dupTrackInCartAndTrash: no trackDb for %s", sourceTrack);
/* The names come from the trackDb, never from sourceTrack, which is what the page was asked for:
 * that can hold any text, while the names and labels here are written to a ra file. */
char *source = sourceTdb->track;
char *varsFrom = source;
if (isDupTrack(sourceTrack) && sameString(dupTrackSkipToSourceName(sourceTrack), source))
    varsFrom = sourceTrack;

/* Read the copies made so far, if the trash cleaner has not removed them. */
struct dupTrack *dupList = dupTrackListFromCart(cart);

/* Find the smallest unused N for the name */
char *dupeTrackName = NULL;
int i;
for (i = 0; ; ++i)
    {
    dupeTrackName = makeDupName(source, i);
    if (dupTrackFindInList(dupList, dupeTrackName) == NULL)
	break;
    freeMem(dupeTrackName);
    }

/* Label the copies like a file manager does: "Name (copy)", "Name (copy 2)", ... */
int dupNo = i + 1;
char copyTag[32];
if (dupNo == 1)
    safef(copyTag, sizeof(copyTag), "(copy)");
else
    safef(copyTag, sizeof(copyTag), "(copy %d)", dupNo);
char *shortLabel = catThreeStrings(sourceTdb->shortLabel, " ", copyTag);
char *longLabel = catThreeStrings(sourceTdb->longLabel, " ", copyTag);
/* One line each in the ra file */
subChar(shortLabel, '\n', ' ');
subChar(shortLabel, '\r', ' ');
subChar(longLabel, '\n', ' ');
subChar(longLabel, '\r', ' ');

struct dupTrack *dup;
AllocVar(dup);
dup->name = dupeTrackName;
dup->source = cloneString(source);
slAddHead(&dup->tagList, slPairNew("track", cloneString(dup->name)));
slAddHead(&dup->tagList, slPairNew("source", cloneString(dup->source)));
slAddHead(&dup->tagList, slPairNew("shortLabel", shortLabel));
slAddHead(&dup->tagList, slPairNew("longLabel", longLabel));
slReverse(&dup->tagList);
dupList = slCat(dupList, dup);

dupTrackWriteList(cart, dupList);
cartRemoveConfigVarsForTrack(cart, dupeTrackName);  // left over from an earlier copy, if any
cartCloneConfigVarsForTrack(cart, varsFrom, dupeTrackName);
return cloneString(dupeTrackName);
}

static void dupTracksRemoveAllFromCart(struct cart *cart)
/* Remove all trace of dupe tracks from cart: dup_* (the native copies, and the cart var naming
 * the list) and hub_ID_dup_N_* (the copies of hub tracks). */
{
cartRemovePrefix(cart, DUP_TRACK_PREFIX);
struct slPair *var, *varList = cartVarsWithPrefix(cart, "hub_");
for (var = varList; var != NULL; var = var->next)
    if (isDupTrack(var->name))
        cartRemove(cart, var->name);
slFreeList(&varList);
}

void undupTrackInCartAndTrash(char *dupName, struct cart *cart)
/* Update cart vars to reflect removal of dupTrack.  Also write a new, smaller
 * trash file, or none at all */
{
char *dupFileName = dupFileNameFromCart(cart);
if (dupFileName == NULL)
    return;  // Nothing to do here

/* Make newList a copy of the old list with our own stanza removed */
struct dupTrack *dupList = dupTrackReadAll(dupFileName);
struct dupTrack *newList = NULL;
struct dupTrack *dup, *next;
for (dup = dupList; dup != NULL; dup = next)
    {
    next = dup->next;
    if (!sameString(dupName, dup->name))
	slAddHead(&newList, dup);
    }
slReverse(&newList);

/* If we have any dupes left, write them to file, otherwise remove dup variable from cart */
if (newList == NULL)
    dupTracksRemoveAllFromCart(cart);
else
    {
    dupTrackWriteList(cart, newList);
    cartRemoveConfigVarsForTrack(cart, dupName);
    }
}

void dupTrackRenameHub(struct cart *cart, unsigned oldHubId, unsigned newHubId)
/* A session saved on another server has given a hub a different id here.  Rename the copies of
 * that hub's tracks in the list of copies from hub id oldHubId to newHubId.  Their cart vars,
 * hub_ID_dup_N_*, are renamed with the rest of the hub's. */
{
if (cartOptionalString(cart, DUP_TRACKS_VAR) == NULL)
    return;  // No copies, which is nearly always
char oldHubPrefix[64];
safef(oldHubPrefix, sizeof(oldHubPrefix), "hub_%u_", oldHubId);
char newHubPrefix[64];
safef(newHubPrefix, sizeof(newHubPrefix), "hub_%u_", newHubId);
int oldLen = strlen(oldHubPrefix);

struct dupTrack *dup, *dupList = dupTrackListFromCart(cart);
boolean changed = FALSE;
for (dup = dupList; dup != NULL; dup = dup->next)
    {
    if (!startsWith(oldHubPrefix, dup->name) || !startsWith(oldHubPrefix, dup->source))
	continue;
    dup->name = catTwoStrings(newHubPrefix, dup->name + oldLen);
    dup->source = catTwoStrings(newHubPrefix, dup->source + oldLen);
    struct slPair *tag;
    for (tag = dup->tagList; tag != NULL; tag = tag->next)
	{
	if (sameString(tag->name, "track"))
	    tag->val = dup->name;
	else if (sameString(tag->name, "source"))
	    tag->val = dup->source;
	}
    changed = TRUE;
    }
if (changed)
    dupTrackWriteList(cart, dupList);
}

struct dupTrack *dupTrackReadAll(char *fileName)
/* Read in ra file and return it as a list of dupTracks */
{
struct dupTrack *list = NULL;
struct slPair *tagList;
struct lineFile *lf = lineFileMayOpen(fileName, TRUE);
if (lf == NULL)
    return NULL;

while ((tagList = raNextStanzAsPairs(lf)) != NULL)
    {
    char *name = slPairFindVal(tagList, "track");
    if (name == NULL)
	errAbort("Trackless stanza ending line %d of %s", lf->lineIx, lf->fileName);
    char *source = slPairFindVal(tagList, "source");
    if (source == NULL)
       errAbort("Sourceless stanza ending line %d of %s", lf->lineIx, lf->fileName);
    struct dupTrack *dup;
    AllocVar(dup);
    dup->name = cloneString(name);
    dup->source = cloneString(source);
    dup->tagList = tagList;
    slAddHead(&list, dup);
    }
lineFileClose(&lf);
slReverse(&list);
return list;
}

static void dupTrackAddInfoToTdb(struct dupTrack *dup, struct trackDb *tdb)
/* Add tags from dup to tdb */
{
struct slPair *tag;
for (tag = dup->tagList; tag != NULL; tag = tag->next)
    {
    if (!sameString(tag->name, "track"))
	{
	if (sameString(tag->name, "longLabel"))
	    tdb->longLabel = tag->val;
	else if (sameString(tag->name, "shortLabel"))
	    tdb->shortLabel = tag->val;
	hashAdd(tdb->settingsHash, tag->name, tag->val);
	}
    }
}

struct dupTrack *dupTrackListFromCart(struct cart *cart)
/* Consult cart for dup track variable and if it's there return
 * list of dupes */
{
char *dupFileName = dupFileNameFromCart(cart);
if (dupFileName == NULL)
    return NULL;
struct dupTrack *list = dupTrackReadAll(dupFileName);
if (list == NULL)	// Trash cleaner got it, so clean up cart too
    dupTracksRemoveAllFromCart(cart);
return list;
}

struct dupTrack *dupTrackFindInList(struct dupTrack *list, char *name)
/* Return matching element in list */
{
struct dupTrack *dup;
for (dup = list; dup != NULL; dup = dup->next)
   if (sameString(dup->name, name))
       break;
return dup;
}

struct trackDb *dupTdbFrom(struct trackDb *sourceTdb, struct dupTrack *dup)
/* Generate a duplicate trackDb */
{
/* Start with a basic shallow clone */
struct trackDb *tdb = CloneVar(sourceTdb);
tdb->next = NULL;
tdb->track = cloneString(dup->name);
dupTrackAddInfoToTdb(dup, tdb);
return tdb;
}

