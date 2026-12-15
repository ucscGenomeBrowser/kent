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

boolean isDupTrack(char *track)
/* determine if track name refers to a copy of a track (dup_N_track) */
{
return (startsWith(DUP_TRACK_PREFIX, track));
}

char *dupTrackSkipToSourceName(char *dupeTrackName)
/* If it looks like it's a dupe track then skip over duppy part 
 * in particular skip over dup_N_ form prefix for numerical N. */
{
char *name = dupeTrackName;

if ((name != NULL ) && startsWith(DUP_TRACK_PREFIX, name))
    {
    char *s = name + strlen(DUP_TRACK_PREFIX);
    if (isdigit(s[0]))
        {
	s = skipNumeric(s);
	if (s[0] == '_')
	    return s+1;
	}
    }
return name;
}

static void makeDupName(char *sourceName, int n, char *buf, int bufSize)
/* Create name for dupe */
{
char *source = dupTrackSkipToSourceName(sourceName);
safef(buf, bufSize, "%s%d_%s", DUP_TRACK_PREFIX, n, source);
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

static void cartCloneConfigVarsForTrack(struct cart *cart, char *track, char *newTrack)
/* Copy the cart vars track, track.* and track_* to newTrack, newTrack.* and newTrack_*.
 * A plain prefix would also copy the settings of other tracks whose names start with track. */
{
struct dyString *prefix = dyStringNew(0);
struct dyString *newPrefix = dyStringNew(0);
char *val = cartOptionalString(cart, track);
if (val != NULL)
    cartSetString(cart, newTrack, val);
char *seps = "._";
for (; *seps != 0; seps++)
    {
    dyStringClear(prefix);
    dyStringPrintf(prefix, "%s%c", track, *seps);
    dyStringClear(newPrefix);
    dyStringPrintf(newPrefix, "%s%c", newTrack, *seps);
    cartCloneVarsWithPrefix(cart, prefix->string, newPrefix->string);
    }
dyStringFree(&prefix);
dyStringFree(&newPrefix);
}

static void cartRemoveConfigVarsForTrack(struct cart *cart, char *track)
/* Remove track, track.* and track_*.  Perhaps this is more cautious than
 * track*? */
{
cartRemove(cart, track);
int nameSize = strlen(track);
char namePlusBuf[nameSize+2];
strcpy(namePlusBuf, track);
namePlusBuf[nameSize] = '.';
namePlusBuf[nameSize+1] = 0; 
cartRemovePrefix(cart, namePlusBuf);
namePlusBuf[nameSize] = '_';
cartRemovePrefix(cart, namePlusBuf);
}

char *dupTrackInCartAndTrash(char *sourceTrack, struct cart *cart, struct trackDb *sourceTdb)
/* Update cart vars to reflect existance of duplicate of sourceTrack.
 * Also write out a new dupe track trash file */
{
/* Read the copies made so far, if the trash cleaner has not removed them. */
struct dupTrack *dupList = dupTrackListFromCart(cart);

/* Make up a name of format dup_N_sourceTrack where N is a small unique number */
int bufSize = strlen(sourceTrack) + 32;
char dupeTrackName[bufSize];
int i;
for (i = 0; ; ++i)
    {
    makeDupName(sourceTrack, i, dupeTrackName, sizeof(dupeTrackName));
    if (dupTrackFindInList(dupList, dupeTrackName) == NULL)
	break;
    }

/* Label the copies like a file manager does: "Name (copy)", "Name (copy 2)", ... */
int dupNo = i + 1;
char copyTag[32];
if (dupNo == 1)
    safef(copyTag, sizeof(copyTag), "(copy)");
else
    safef(copyTag, sizeof(copyTag), "(copy %d)", dupNo);
char *source = dupTrackSkipToSourceName(sourceTrack);
char *shortLabel = (sourceTdb != NULL) ? sourceTdb->shortLabel : source;
char *longLabel = (sourceTdb != NULL) ? sourceTdb->longLabel : source;

struct dupTrack *dup;
AllocVar(dup);
dup->name = cloneString(dupeTrackName);
dup->source = cloneString(source);
slAddHead(&dup->tagList, slPairNew("track", cloneString(dup->name)));
slAddHead(&dup->tagList, slPairNew("source", cloneString(dup->source)));
slAddHead(&dup->tagList, slPairNew("shortLabel", catThreeStrings(shortLabel, " ", copyTag)));
slAddHead(&dup->tagList, slPairNew("longLabel", catThreeStrings(longLabel, " ", copyTag)));
slReverse(&dup->tagList);
dupList = slCat(dupList, dup);

dupTrackWriteList(cart, dupList);
cartRemoveConfigVarsForTrack(cart, dupeTrackName);  // left over from an earlier copy, if any
cartCloneConfigVarsForTrack(cart, sourceTrack, dupeTrackName);
return cloneString(dupeTrackName);
}

static void dupTracksRemoveAllFromCart(struct cart *cart)
/* Remove all trace of dupe tracks from cart */
{
cartRemovePrefix(cart, DUP_TRACK_PREFIX);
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

static char *renameHubInTrack(char *name, char *oldHubPrefix, unsigned newHubId)
/* If name, or the source part of a copy's name, starts with oldHubPrefix (hub_<id>_),
 * return a new string with that hub id replaced by newHubId, else return NULL. */
{
char *source = dupTrackSkipToSourceName(name);
if (!startsWith(oldHubPrefix, source))
    return NULL;
struct dyString *dy = dyStringNew(0);
dyStringAppendN(dy, name, source - name);
dyStringPrintf(dy, "hub_%u_%s", newHubId, source + strlen(oldHubPrefix));
return dyStringCannibalize(&dy);
}

void dupTrackRenameHub(struct cart *cart, unsigned oldHubId, unsigned newHubId)
/* A session saved on another server has given a hub a different id here.  Rename the copies of
 * that hub's tracks and their cart vars from hub id oldHubId to newHubId. */
{
char oldHubPrefix[64];
safef(oldHubPrefix, sizeof(oldHubPrefix), "hub_%u_", oldHubId);

/* The cart vars: dup_N_hub_<old>_track, dup_N_hub_<old>_track.setting, ... */
struct slPair *var, *varList = cartVarsWithPrefix(cart, DUP_TRACK_PREFIX);
for (var = varList; var != NULL; var = var->next)
    {
    char *newName = renameHubInTrack(var->name, oldHubPrefix, newHubId);
    if (newName != NULL)
	{
	char *val = cloneString(var->val);
	cartRemove(cart, var->name);
	cartSetString(cart, newName, val);
	freeMem(val);
	freeMem(newName);
	}
    }
slFreeList(&varList);

/* The list of copies */
struct dupTrack *dup, *dupList = dupTrackListFromCart(cart);
boolean changed = FALSE;
for (dup = dupList; dup != NULL; dup = dup->next)
    {
    char *newName = renameHubInTrack(dup->name, oldHubPrefix, newHubId);
    if (newName == NULL)
	continue;
    dup->name = newName;
    dup->source = dupTrackSkipToSourceName(newName);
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

