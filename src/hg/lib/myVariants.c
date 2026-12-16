#include "common.h"
#include "linefile.h"
#include "dystring.h"
#include "jksql.h"
#include "myVariants.h"
#include "myVariantsShare.h"
#include "customTrack.h"
#include "hdb.h"
#include "hgConfig.h"
#include "cheapcgi.h"
#include "trashDir.h"
#include "obscure.h"
#include "wikiLink.h"
#include "htmshell.h"
#include "hui.h"
#include "hVarSubst.h"
#include "hmac.h"

/* In the order the add dialog and the details page list them. */
char *myVariantsItemTypes[] = { "snv", "cnv", "transcript", "regulatory", "primer", "other" };
int myVariantsNumItemTypes = ArraySize(myVariantsItemTypes);

/* Labels for myVariantsItemTypes, in the same order. */
char *myVariantsItemTypeLabels[] = {
    "Small variant (SNV or indel)", "Copy number variant (CNV)", "Transcript",
    "Cis-regulatory element", "Primer", "Other"
};

/* Subtypes of the item types that have them.  CNV terms follow gnomAD. */
static char *cnvSubTypes[] = {
    "deletion", "duplication", "insertion", "inversion",
    "translocation", "complex", "breakend"
};
static char *regulatorySubTypes[] = {
    "promoter", "enhancer", "TF binding site", "boundary element"
};
static char *primerSubTypes[] = {
    "pair", "forward", "reverse", "probe"
};

char **myVariantsSubTypes(char *itemType, int *retCount)
/* Return the allowed subtypes of itemType and set *retCount to how many there
 * are.  Returns NULL with a count of 0 for a type that has no subtypes. */
{
char **list = NULL;
int count = 0;
if (sameOk(itemType, "cnv"))
    {
    list = cnvSubTypes;
    count = ArraySize(cnvSubTypes);
    }
else if (sameOk(itemType, "regulatory"))
    {
    list = regulatorySubTypes;
    count = ArraySize(regulatorySubTypes);
    }
else if (sameOk(itemType, "primer"))
    {
    list = primerSubTypes;
    count = ArraySize(primerSubTypes);
    }
*retCount = count;
return list;
}

char *myVariantsSubTypeLabel(char *itemType)
/* Return the label for the subtype of itemType, such as "CNV type", or NULL
 * for a type that has no subtypes. */
{
if (sameOk(itemType, "cnv"))
    return "CNV type";
if (sameOk(itemType, "regulatory"))
    return "Element type";
if (sameOk(itemType, "primer"))
    return "Primer type";
return NULL;
}

char *myVariantsCanonicalItemType(char *s)
/* Return the matching canonical entry from myVariantsItemTypes (case-insensitive),
 * or NULL if s is empty or not in the allow-list. */
{
if (isEmpty(s))
    return NULL;
int ix = stringArrayIx(s, myVariantsItemTypes, myVariantsNumItemTypes);
return ix < 0 ? NULL : myVariantsItemTypes[ix];
}

char *myVariantsCanonicalSubType(char *itemType, char *s)
/* Return the matching canonical subtype of itemType (case-insensitive), or NULL
 * if s is empty or is not one of that type's subtypes. */
{
if (isEmpty(s))
    return NULL;
int count;
char **list = myVariantsSubTypes(itemType, &count);
int ix = stringArrayIx(s, list, count);
return ix < 0 ? NULL : list[ix];
}

boolean isMyVariantsType(char *type)
/* TRUE if type names the myVariants custom-track type. NULL-safe. */
{
return sameOk(type, MYVARIANTS_TYPE);
}

boolean isMyVariantsTrack(char *trackName)
/* TRUE if trackName is a myVariants custom track (own or shared). NULL-safe. */
{
return trackName != NULL && startsWith(MYVARIANTS_TRACK_PREFIX, trackName);
}

boolean isMyVariantsSharedTrack(char *trackName)
/* TRUE if trackName is a myVariants shared custom track: the shared prefix
 * followed by a share id. NULL-safe. */
{
if (trackName == NULL || !startsWith(MYVARIANTS_SHARED_TRACK_PREFIX, trackName))
    return FALSE;
char *id = trackName + strlen(MYVARIANTS_SHARED_TRACK_PREFIX);
return isNotEmpty(id) && strlen(id) <= 9 && isAllDigits(id);
}

char *myVariantsWriteToken(char *userName)
/* Return the write token for userName: an HMAC of the login made with
 * login.cookieSalt, so a page on another site cannot know it.  NULL if
 * userName is empty or login.cookieSalt is not set.  Caller frees. */
{
char *salt = cfgOption(CFG_LOGIN_COOKIE_SALT);
if (isEmpty(userName) || isEmpty(salt))
    return NULL;
struct dyString *dy = dyStringCreate("myVariants:%s", userName);
char *token = hmacSha256(salt, dyStringContents(dy));
dyStringFree(&dy);
return token;
}

boolean myVariantsWriteTokenOk(char *userName, char *token)
/* TRUE if token is the write token for userName.  NULL-safe. */
{
if (isEmpty(token))
    return FALSE;
char *expected = myVariantsWriteToken(userName);
boolean ok = (expected != NULL && sameString(expected, token));
freeMem(expected);
return ok;
}

boolean myVariantsRequestIsPost()
/* TRUE if this CGI request came in as a POST, or was spoofed on the command
 * line. */
{
return cgiWasSpoofed() || sameOk(getenv("REQUEST_METHOD"), "POST");
}

int myVariantsMaxProjects()
/* Return the most projects one user may have. */
{
char *setting = cfgOption(MYVARIANTS_MAX_PROJECTS_CFG);
if (isEmpty(setting) || !isAllDigits(setting) || strlen(setting) > 9)
    return MYVARIANTS_MAX_PROJECTS_DEFAULT;
return atoi(setting);
}

boolean myVariantsAtProjectLimit(char *userName)
/* TRUE if userName already has as many projects as allowed. */
{
struct myVariantsProject *projects = myVariantsListProjects(userName);
boolean atLimit = slCount(projects) >= myVariantsMaxProjects();
myVariantsProjectFreeList(&projects);
return atLimit;
}

void myVariantsStripControlChars(char *s)
/* Remove control characters other than tab, newline and carriage return from
 * s, in place.  The page printers abort on some of them, so text a user saves
 * goes through this first.  NULL-safe. */
{
if (s == NULL)
    return;
char *in, *out = s;
for (in = s; *in != 0; in++)
    {
    unsigned char c = (unsigned char)*in;
    if (c >= 0x20 || c == '\t' || c == '\n' || c == '\r')
        *out++ = *in;
    }
*out = 0;
}

char *myVariantsProjectLimitMessage()
/* Return the message that says the user has too many tracks.  Caller frees. */
{
struct dyString *dy = dyStringCreate("You already have %d annotation tracks, which is the "
    "most allowed.  Delete one you no longer need, then try again.", myVariantsMaxProjects());
return dyStringCannibalize(&dy);
}

static int *exonFramesFromString(char *s, unsigned blockCount)
/* Parse an exonFrames list.  Returns NULL when it is empty, which it is for
 * anything but a coding transcript, else one frame per block. */
{
int *frames = NULL;
int count = 0;
sqlSignedDynamicArray(s, &frames, &count);
if (count != 0 && count != blockCount)
    errAbort("myVariants: %d exonFrames for %u blocks", count, blockCount);
return frames;
}

void myVariantsStaticLoad(char **row, struct myVariants *ret)
/* Load a row from myVariants table into ret. The contents of ret will be replaced at the next call to this function. */
{
int sizeOne;
ret->bin = sqlUnsigned(row[0]);
ret->chrom = row[1];
ret->chromStart = sqlUnsigned(row[2]);
ret->chromEnd = sqlUnsigned(row[3]);
ret->name = row[4];
ret->score = sqlUnsigned(row[5]);
safecpy(ret->strand, sizeof(ret->strand), row[6]);
ret->thickStart = sqlUnsigned(row[7]);
ret->thickEnd = sqlUnsigned(row[8]);
ret->itemRgb = sqlUnsigned(row[9]);
ret->blockCount = sqlUnsigned(row[10]);
sqlSignedDynamicArray(row[11], &ret->blockSizes, &sizeOne);
assert(sizeOne == ret->blockCount);
sqlSignedDynamicArray(row[12], &ret->chromStarts, &sizeOne);
assert(sizeOne == ret->blockCount);
ret->description = row[13];
ret->db = row[14];
ret->ref = row[15];
ret->alt = row[16];
ret->mouseover = row[17];
ret->itemType = row[18];
ret->subType = row[19];
ret->exonFrames = exonFramesFromString(row[20], ret->blockCount);
ret->id = sqlUnsigned(row[21]);
}

struct myVariants *myVariantsLoadByQuery(struct sqlConnection *conn, char *query)
/* Load all myVariants from table that satisfy the query given. Dispose of this with myVariantsFreeList(). */
{
struct myVariants *list = NULL, *el;
struct sqlResult *sr;
char **row;
sr = sqlGetResult(conn, query);
while ((row = sqlNextRow(sr)) != NULL)
    {
    el = myVariantsLoad(row);
    slAddHead(&list, el);
    }
slReverse(&list);
sqlFreeResult(&sr);
return list;
}

static char *commaIntList(int *arr, int n)
/* Build a "n1,n2,...,nN," string from an int array.  Caller frees. */
{
struct dyString *dy = dyStringNew(n * 8);
int i;
for (i = 0; i < n; i++)
    dyStringPrintf(dy, "%d,", arr[i]);
return dyStringCannibalize(&dy);
}

void myVariantsSaveToDb(struct sqlConnection *conn, struct myVariants *el, char *tableName, int updateSize)
/* Save myVariants as a row to the table specified by tableName.
 * Uses explicit column names so custom fields in el->customFields are included.
 * If el->name is NULL or empty, fills it in post-INSERT as "Annotation N" using
 * the row's auto-increment id; sqlLastAutoId wraps MariaDB's mysql_insert_id,
 * which is per-connection and unaffected by concurrent INSERTs on other
 * connections. */
{
struct dyString *update = dyStringNew(updateSize);
sqlDyStringPrintf(update, "insert into %s (bin,chrom,chromStart,chromEnd,name,score,strand,thickStart,thickEnd,itemRgb,blockCount,blockSizes,chromStarts,description,db,ref,alt,mouseover,itemType,subType,exonFrames", tableName);

/* Append custom field column names, quoted because one can be named order. */
struct slPair *cf;
for (cf = el->customFields; cf != NULL; cf = cf->next)
    sqlDyStringPrintf(update, ",`%s`", cf->name);

char *insertName = isEmpty(el->name) ? "" : el->name;
char *blockSizesStr = commaIntList(el->blockSizes, el->blockCount);
char *chromStartsStr = commaIntList(el->chromStarts, el->blockCount);
char *exonFramesStr = commaIntList(el->exonFrames, el->exonFrames ? el->blockCount : 0);
sqlDyStringPrintf(update, ") values (%u,'%s',%u,%u,'%s',%u,'%s',%u,%u,%u,%u,'%s','%s','%s','%s','%s','%s','%s','%s','%s','%s'",
    el->bin, el->chrom, el->chromStart, el->chromEnd, insertName, el->score, el->strand,
    el->thickStart, el->thickEnd, el->itemRgb, el->blockCount, blockSizesStr, chromStartsStr,
    el->description, el->db, el->ref, el->alt, el->mouseover,
    isEmpty(el->itemType) ? "snv" : el->itemType,
    isEmpty(el->subType) ? "" : el->subType,
    exonFramesStr);
freeMem(blockSizesStr);
freeMem(chromStartsStr);
freeMem(exonFramesStr);

/* Append custom field values */
for (cf = el->customFields; cf != NULL; cf = cf->next)
    sqlDyStringPrintf(update, ",'%s'", (char *)cf->val);

sqlDyStringPrintf(update, ")");
sqlUpdate(conn, update->string);
dyStringFree(&update);

if (isEmpty(el->name))
    {
    unsigned int newId = sqlLastAutoId(conn);
    struct dyString *nameUpdate = sqlDyStringCreate(
        "update %s set name = 'Annotation %u' where id = %u",
        tableName, newId, newId);
    sqlUpdate(conn, dyStringCannibalize(&nameUpdate));
    el->id = newId;
    freez(&el->name);
    struct dyString *dy = dyStringNew(0);
    dyStringPrintf(dy, "Annotation %u", newId);
    el->name = dyStringCannibalize(&dy);
    }
}

struct myVariants *myVariantsLoad(char **row)
/* Load a myVariants from row fetched with select * from myVariants from database. Dispose of this with myVariantsFree(). */
{
struct myVariants *ret;
AllocVar(ret);
int sizeOne;
ret->bin = sqlUnsigned(row[0]);
ret->chrom = cloneString(row[1]);
ret->chromStart = sqlUnsigned(row[2]);
ret->chromEnd = sqlUnsigned(row[3]);
ret->name = cloneString(row[4]);
ret->score = sqlUnsigned(row[5]);
safecpy(ret->strand, sizeof(ret->strand), row[6]);
ret->thickStart = sqlUnsigned(row[7]);
ret->thickEnd = sqlUnsigned(row[8]);
ret->itemRgb = sqlUnsigned(row[9]);
ret->blockCount = sqlUnsigned(row[10]);
sqlSignedDynamicArray(row[11], &ret->blockSizes, &sizeOne);
assert(sizeOne == ret->blockCount);
sqlSignedDynamicArray(row[12], &ret->chromStarts, &sizeOne);
assert(sizeOne == ret->blockCount);
ret->description = cloneString(row[13]);
ret->db = cloneString(row[14]);
ret->ref = cloneString(row[15]);
ret->alt = cloneString(row[16]);
ret->mouseover = cloneString(row[17]);
ret->itemType = cloneString(row[18]);
ret->subType = cloneString(row[19]);
ret->exonFrames = exonFramesFromString(row[20], ret->blockCount);
ret->id = sqlUnsigned(row[21]);
return ret;
}

struct myVariants *myVariantsLoadAll(char *fileName)
/* Load all myVariants from a whitespace-separated file. Dispose of this with myVariantsFreeList(). */
{
struct myVariants *list = NULL, *el;
struct lineFile *lf = lineFileOpen(fileName, TRUE);
char *row[MYVARIANTS_NUM_COLS];
while (lineFileRow(lf, row))
    {
    el = myVariantsLoad(row);
    slAddHead(&list, el);
    }
lineFileClose(&lf);
slReverse(&list);
return list;
}

struct myVariants *myVariantsLoadAllByChar(char *fileName, char chopper)
/* Load all myVariants from a chopper separated file. Dispose of this with myVariantsFreeList(). */
{
struct myVariants *list = NULL, *el;
struct lineFile *lf = lineFileOpen(fileName, TRUE);
char *row[MYVARIANTS_NUM_COLS];
while (lineFileNextCharRow(lf, chopper, row, ArraySize(row)))
    {
    el = myVariantsLoad(row);
    slAddHead(&list, el);
    }
lineFileClose(&lf);
slReverse(&list);
return list;
}

struct myVariants *myVariantsCommaIn(char **pS, struct myVariants *ret)
/* Create a myVariants out of a comma separated string. This will fill in ret if non-null, otherwise will return a new myVariants */
{
char *s = *pS;
if (ret == NULL)
    AllocVar(ret);
ret->bin = sqlUnsignedComma(&s);
ret->chrom = sqlStringComma(&s);
ret->chromStart = sqlUnsignedComma(&s);
ret->chromEnd = sqlUnsignedComma(&s);
ret->name = sqlStringComma(&s);
ret->score = sqlUnsignedComma(&s);
sqlFixedStringComma(&s, ret->strand, sizeof(ret->strand));
ret->thickStart = sqlUnsignedComma(&s);
ret->thickEnd = sqlUnsignedComma(&s);
ret->itemRgb = sqlUnsignedComma(&s);
ret->blockCount = sqlUnsignedComma(&s);
    {
    int i;
    s = sqlEatChar(s, '{');
    if (ret->blockCount > 0)
        AllocArray(ret->blockSizes, ret->blockCount);
    for (i=0; i<ret->blockCount; ++i)
        ret->blockSizes[i] = sqlSignedComma(&s);
    s = sqlEatChar(s, '}');
    s = sqlEatChar(s, ',');
    }
    {
    int i;
    s = sqlEatChar(s, '{');
    if (ret->blockCount > 0)
        AllocArray(ret->chromStarts, ret->blockCount);
    for (i=0; i<ret->blockCount; ++i)
        ret->chromStarts[i] = sqlSignedComma(&s);
    s = sqlEatChar(s, '}');
    s = sqlEatChar(s, ',');
    }
ret->description = sqlStringComma(&s);
ret->db = sqlStringComma(&s);
ret->ref = sqlStringComma(&s);
ret->alt = sqlStringComma(&s);
ret->mouseover = sqlStringComma(&s);
ret->itemType = sqlStringComma(&s);
ret->subType = sqlStringComma(&s);
    {
    /* Empty braces for anything but a coding transcript. */
    s = sqlEatChar(s, '{');
    if (*s != '}' && ret->blockCount > 0)
        {
        int i;
        AllocArray(ret->exonFrames, ret->blockCount);
        for (i=0; i<ret->blockCount; ++i)
            ret->exonFrames[i] = sqlSignedComma(&s);
        }
    s = sqlEatChar(s, '}');
    s = sqlEatChar(s, ',');
    }
ret->id = sqlUnsignedComma(&s);
*pS = s;
return ret;
}

void myVariantsFree(struct myVariants **pEl)
/* Free a single dynamically allocated myVariants such as created with myVariantsLoad(). */
{
struct myVariants *el;
if ((el = *pEl) == NULL) return;
freeMem(el->chrom);
freeMem(el->name);
freeMem(el->blockSizes);
freeMem(el->chromStarts);
freeMem(el->description);
freeMem(el->db);
freeMem(el->ref);
freeMem(el->alt);
freeMem(el->mouseover);
freeMem(el->itemType);
freeMem(el->subType);
freeMem(el->exonFrames);
slPairFreeValsAndList(&el->customFields);
freez(pEl);
}

void myVariantsFreeList(struct myVariants **pList)
/* Free a list of dynamically allocated myVariants's */
{
struct myVariants *el, *next;
for (el = *pList; el != NULL; el = next)
    {
    next = el->next;
    myVariantsFree(&el);
    }
*pList = NULL;
}

void myVariantsOutput(struct myVariants *el, FILE *f, char sep, char lastSep)
/* Print out myVariants. Separate fields with sep. Follow last field with lastSep. */
{
fprintf(f, "%u", el->bin);
fputc(sep,f);
if (sep == ',') fputc('"',f);
fprintf(f, "%s", el->chrom);
if (sep == ',') fputc('"',f);
fputc(sep,f);
fprintf(f, "%u", el->chromStart);
fputc(sep,f);
fprintf(f, "%u", el->chromEnd);
fputc(sep,f);
if (sep == ',') fputc('"',f);
fprintf(f, "%s", el->name);
if (sep == ',') fputc('"',f);
fputc(sep,f);
fprintf(f, "%u", el->score);
fputc(sep,f);
if (sep == ',') fputc('"',f);
fprintf(f, "%s", el->strand);
if (sep == ',') fputc('"',f);
fputc(sep,f);
fprintf(f, "%u", el->thickStart);
fputc(sep,f);
fprintf(f, "%u", el->thickEnd);
fputc(sep,f);
fprintf(f, "%u", el->itemRgb);
fputc(sep,f);
fprintf(f, "%u", el->blockCount);
fputc(sep,f);
    {
    int i;
    if (sep == ',') fputc('{',f);
    for (i=0; i<el->blockCount; ++i)
        {
        fprintf(f, "%d", el->blockSizes[i]);
        fputc(',', f);
        }
    if (sep == ',') fputc('}',f);
    }
fputc(sep,f);
    {
    int i;
    if (sep == ',') fputc('{',f);
    for (i=0; i<el->blockCount; ++i)
        {
        fprintf(f, "%d", el->chromStarts[i]);
        fputc(',', f);
        }
    if (sep == ',') fputc('}',f);
    }
fputc(sep,f);
if (sep == ',') fputc('"',f);
fprintf(f, "%s", el->description);
if (sep == ',') fputc('"',f);
fputc(sep,f);
if (sep == ',') fputc('"',f);
fprintf(f, "%s", el->db);
if (sep == ',') fputc('"',f);
fputc(sep,f);
if (sep == ',') fputc('"',f);
fprintf(f, "%s", el->ref);
if (sep == ',') fputc('"',f);
fputc(sep,f);
if (sep == ',') fputc('"',f);
fprintf(f, "%s", el->alt);
if (sep == ',') fputc('"',f);
fputc(sep,f);
if (sep == ',') fputc('"',f);
fprintf(f, "%s", el->mouseover);
if (sep == ',') fputc('"',f);
fputc(sep,f);
if (sep == ',') fputc('"',f);
fprintf(f, "%s", el->itemType ? el->itemType : "");
if (sep == ',') fputc('"',f);
fputc(sep,f);
if (sep == ',') fputc('"',f);
fprintf(f, "%s", el->subType ? el->subType : "");
if (sep == ',') fputc('"',f);
fputc(sep,f);
    {
    int i;
    if (sep == ',') fputc('{',f);
    for (i=0; el->exonFrames != NULL && i<el->blockCount; ++i)
        {
        fprintf(f, "%d", el->exonFrames[i]);
        fputc(',', f);
        }
    if (sep == ',') fputc('}',f);
    }
fputc(sep,f);
fprintf(f, "%u", el->id);
fputc(lastSep,f);
}

/* Keep in step with myVariants.as - this is the copy the schema page shows. */
static char *myVariantsAutoSqlString =
"table myVariants\n"
"\"One annotation in a My Annotations track.\"\n"
"    (\n"
"    uint bin;         \"Range index used internally; not part of the annotation\"\n"
"    string chrom;     \"Reference sequence chromosome or scaffold\"\n"
"    uint   chromStart;\"Start position in chromosome\"\n"
"    uint   chromEnd;  \"End position in chromosome\"\n"
"    string name;      \"Label shown on the annotation\"\n"
"    uint  score;      \"Unused. Annotations are colored by itemRgb\"\n"
"    char[1] strand;   \"+ or - for strand, . when not known\"\n"
"    uint   thickStart;\"Start of the thick part; the coding start for a transcript\"\n"
"    uint   thickEnd;  \"End of the thick part; the coding end for a transcript\"\n"
"    uint itemRgb;     \"Display color, RGB 8 bits each as in bed\"\n"
"    uint blockCount;  \"Number of blocks\"\n"
"    int[blockCount] blockSizes; \"Comma separated list of block sizes\"\n"
"    int[blockCount] chromStarts; \"Start positions relative to chromStart\"\n"
"    lstring description; \"Longer notes about the annotation\"\n"
"    string db;        \"Assembly this annotation is on (hg38, mm39, etc.)\"\n"
"    string ref;       \"Reference allele on the forward genomic strand\"\n"
"    string alt;       \"Alternate allele on the forward genomic strand\"\n"
"    string mouseover;  \"Short text shown when hovering over the annotation\"\n"
"    string itemType;   \"Annotation type: transcript, snv, cnv, regulatory, primer or other\"\n"
"    string subType;    \"Kind of cnv, regulatory element or primer; empty for other types\"\n"
"    lstring exonFrames; \"Reading frame of each block, -1 if not coding; empty unless a coding transcript\"\n"
"    uint id;          \"Row identifier used internally; not part of the annotation\"\n"
"    )\n"
;

struct asObject *myVariantsAsObj()
/* Return asObject describing fields of myVariants */
{
return asParseText(myVariantsAutoSqlString);
}

char *myVariantsGetDatabaseForUser(char *userName)
/* Hash the userName and map it to 1..31 inclusive for deciding what
 * database the table should be created in */
{
if (!userName)
    return NULL;

unsigned hashed = hashString(userName);
unsigned clamped = (hashed % 31) + 1;
struct dyString *dbName = dyStringCreate("customData%02u", clamped);
return dyStringCannibalize(&dbName);
}

static char *encodeUserNameForIdentifier(char *userName)
/* Return a SQL-identifier-safe encoding of userName.  Alphanumeric and
 * underscore characters are kept verbatim; every other byte becomes _XX where
 * XX is its lowercase two-digit hex value.  Two logins can encode the same way
 * ("a.b" and "a_2eb"), so the encoding only makes a table recognizable; the
 * random suffix myVariantsNewTableName adds is what makes it unique.  Caller
 * frees. */
{
if (isEmpty(userName))
    return cloneString("");
struct dyString *dy = dyStringNew(strlen(userName) + 8);
char *p;
for (p = userName; *p; p++)
    {
    unsigned char c = (unsigned char)*p;
    if (isalnum(c) || c == '_')
        dyStringAppendC(dy, c);
    else
        dyStringPrintf(dy, "_%02x", c);
    }
return dyStringCannibalize(&dy);
}

/* Longest encoded login allowed in a table name.  MySQL identifiers stop at 64
 * characters, and the prefix, separator and random suffix take 20. */
#define MYVARIANTS_ENCODED_USER_MAXLEN 30

static char *myVariantsNewTableName(char *userName)
/* Build an unused SQL table name for a new project of this user's:
 * myVariants_<encoded login>_<8 random characters>.  The suffix is random rather
 * than the registry id because the table is created before the registry row, so
 * the id is not known yet, and because a name that never changes lets a project
 * be renamed without renaming its track.  Caller frees. */
{
char *encoded = encodeUserNameForIdentifier(userName);
/* The login is in the name to make a stray table recognizable, not to make it
 * unique; the random suffix does that.  So truncating it is safe. */
if (strlen(encoded) > MYVARIANTS_ENCODED_USER_MAXLEN)
    encoded[MYVARIANTS_ENCODED_USER_MAXLEN] = 0;
/* A suffix of digits alone would make the table of a user whose login is
 * "shared" look like a shared track, myVariants_shared_<share id>. */
char *key = makeRandomKey(32);
while (isAllDigits(key))
    {
    freeMem(key);
    key = makeRandomKey(32);
    }
struct dyString *dy = dyStringCreate(MYVARIANTS_TRACK_PREFIX "%s_%s", encoded, key);
freeMem(encoded);
freeMem(key);
return dyStringCannibalize(&dy);
}

static void myVariantsCreateItemTable(struct sqlConnection *conn, char *dbTable)
/* Create one project's annotation table.  Keep in step with myVariants.sql and
 * with myVariantsAutoSqlString above. */
{
struct dyString *createTable = sqlDyStringCreate(
        "CREATE TABLE %s (\n"
        "    bin int unsigned not null,\n"
        "    chrom varchar(255) not null,\n"
        "    chromStart int unsigned not null,\n"
        "    chromEnd int unsigned not null,\n"
        "    name varchar(255) not null,\n"
        "    score int unsigned not null,\n"
        "    strand char(1) not null,\n"
        "    thickStart int unsigned not null,\n"
        "    thickEnd int unsigned not null,\n"
        "    itemRgb int unsigned not null,\n"
        "    blockCount int unsigned not null,\n"
        "    blockSizes longblob not null,\n"
        "    chromStarts longblob not null,\n"
        "    description longblob not null,\n"
        "    db varchar(255) not null,\n"
        "    ref varchar(255) not null,\n"
        "    alt varchar(255) not null,\n"
        "    mouseover varchar(255) not null,\n"
        "    itemType varchar(16) not null default 'snv',\n"
        "    subType varchar(32) not null default '',\n"
        "    exonFrames longblob not null,\n"
        "    id int auto_increment,\n"
        "    PRIMARY KEY(id),\n"
        "    INDEX(chrom(16),bin),\n"
        "    INDEX(db)\n"
        ") ENGINE=InnoDB;", dbTable);
sqlUpdate(conn, dyStringCannibalize(&createTable));
}

struct myVariantsProject *myVariantsNewProject(char *userName, char *label,
    boolean *retCreated)
/* Create a project for userName: a new annotation table plus the registry row
 * that names it.  The table is created first, so a request that dies part way
 * leaves a table no row points at, never a row pointing at a table that is not
 * there.  Returns the existing project when the label is already taken, so a
 * user cannot end up with two tracks they cannot tell apart.  Returns NULL if
 * userName is empty, label is empty or only whitespace, or the label is too
 * long.  retCreated, when not NULL, is set TRUE only for a project this call
 * made, so a caller that means to alter the new project's table does not alter
 * one the user already had.  Caller frees with myVariantsProjectFreeList. */
{
if (retCreated != NULL)
    *retCreated = FALSE;
char *cleanLabel = cloneString(label);
myVariantsStripControlChars(cleanLabel);
label = cleanLabel;
if (isEmpty(userName) || isEmpty(skipLeadingSpaces(label))
    || strlen(label) > MYVARIANTS_LABEL_MAXLEN)
    {
    freeMem(cleanLabel);
    return NULL;
    }

struct sqlConnection *central = hConnectCentral();
if (!sqlTableExists(central, MYVARIANTS_PROJECT_TABLE))
    {
    hDisconnectCentral(&central);
    freeMem(cleanLabel);
    return NULL;
    }
/* Two projects with the same label would draw two tracks a user cannot tell
 * apart, so reuse the existing one instead of making a second. */
struct myVariantsProject *found = myVariantsProjectByLabelOnConn(central, userName, label);
if (found != NULL)
    {
    hDisconnectCentral(&central);
    freeMem(cleanLabel);
    return found;
    }
/* Each project is a table, so the number of them has a ceiling. */
if (myVariantsAtProjectLimit(userName))
    {
    hDisconnectCentral(&central);
    freeMem(cleanLabel);
    return NULL;
    }

char *shardDb = myVariantsGetDatabaseForUser(userName);
char *tableName = myVariantsNewTableName(userName);
struct dyString *dy = dyStringCreate("%s.%s", shardDb, tableName);
char *dbTable = dyStringCannibalize(&dy);

struct sqlConnection *conn = hAllocConn(CUSTOM_TRASH);
myVariantsCreateItemTable(conn, dbTable);
hFreeConn(&conn);

struct myVariantsProject *created = myVariantsProjectInsert(central, userName, dbTable, label);
myVariantsForgetProjects();
if (created == NULL)
    {
    /* Another request claimed this label between the lookup and the insert.
     * Take theirs and drop the table just made, so the loser of the race does
     * not leave one behind on every attempt. */
    created = myVariantsProjectByLabelOnConn(central, userName, label);
    conn = hAllocConn(CUSTOM_TRASH);
    struct dyString *drop = sqlDyStringCreate("DROP TABLE IF EXISTS %s", dbTable);
    sqlUpdate(conn, dyStringCannibalize(&drop));
    hFreeConn(&conn);
    }
else if (retCreated != NULL)
    *retCreated = TRUE;
hDisconnectCentral(&central);
freeMem(shardDb);
freeMem(tableName);
freeMem(dbTable);
freeMem(cleanLabel);
return created;
}

/* One request asks for the project list several times: the pending-edit sweep,
 * the track build, and the block that hands the list to the page's JavaScript.
 * The answer cannot change between them, so it is read once.  A CGI serves one
 * request and exits, so there is nothing to invalidate. */
static struct myVariantsProject *cachedProjects = NULL;
static char *cachedProjectsUser = NULL;

static struct myVariantsProject *cloneProjectList(struct myVariantsProject *list)
/* Copy a project list so the caller can free what it is given without
 * disturbing the cache.  Order is kept. */
{
struct myVariantsProject *copy = NULL, *proj;
for (proj = list; proj != NULL; proj = proj->next)
    {
    struct myVariantsProject *one;
    AllocVar(one);
    one->id = proj->id;
    one->userName = cloneString(proj->userName);
    one->dbTable = cloneString(proj->dbTable);
    one->label = cloneString(proj->label);
    one->createdAt = cloneString(proj->createdAt);
    slAddHead(&copy, one);
    }
slReverse(&copy);
return copy;
}

void myVariantsForgetProjects()
/* Drop the cached project list, so the next call reads it again.  Anything that
 * creates, renames or removes a project calls this. */
{
myVariantsProjectFreeList(&cachedProjects);
freez(&cachedProjectsUser);
}

struct myVariantsProject *myVariantsListProjects(char *userName)
/* Return every project this user owns, oldest first.  NULL if none, or if the
 * registry table is not installed.  Caller frees with
 * myVariantsProjectFreeList. */
{
if (isEmpty(userName))
    return NULL;
if (cachedProjectsUser == NULL || !sameString(cachedProjectsUser, userName))
    {
    myVariantsForgetProjects();
    struct sqlConnection *central = hConnectCentral();
    if (sqlTableExists(central, MYVARIANTS_PROJECT_TABLE))
        cachedProjects = myVariantsProjectList(central, userName);
    hDisconnectCentral(&central);
    cachedProjectsUser = cloneString(userName);
    }
return cloneProjectList(cachedProjects);
}

struct myVariantsProject *myVariantsDefaultProject(char *userName)
/* Return the project a save with no project chosen goes into: the user's oldest
 * one, or a new project named MYVARIANTS_DEFAULT_PROJECT when they have none.
 * Every annotation belongs to a project, so this is what the quick-add paths
 * and a first-time user get.  Caller frees. */
{
if (isEmpty(userName))
    return NULL;
struct myVariantsProject *list = myVariantsListProjects(userName);
if (list != NULL)
    {
    struct myVariantsProject *oldest = list;
    list = list->next;
    oldest->next = NULL;
    myVariantsProjectFreeList(&list);
    return oldest;
    }
return myVariantsNewProject(userName, MYVARIANTS_DEFAULT_PROJECT, NULL);
}

struct myVariantsProject *myVariantsProjectForUser(char *userName, unsigned id)
/* Return the project with this id if userName owns it, otherwise NULL.  This is
 * the ownership check for a project id that came in from a form or a URL.
 * Caller frees with myVariantsProjectFreeList. */
{
if (isEmpty(userName) || id == 0)
    return NULL;
struct sqlConnection *central = hConnectCentral();
struct myVariantsProject *proj = NULL;
if (sqlTableExists(central, MYVARIANTS_PROJECT_TABLE))
    proj = myVariantsProjectById(central, id);
hDisconnectCentral(&central);
if (proj != NULL && !sameOk(proj->userName, userName))
    myVariantsProjectFreeList(&proj);
return proj;
}

struct myVariantsProject *myVariantsFindProject(char *userName, char *trackName)
/* Return the project userName owns that draws as trackName, or NULL when
 * trackName is not one of theirs.  This is the ownership check for an own
 * track: a track name that does not come back is one the caller may not read.
 * Caller frees. */
{
if (isEmpty(userName) || isEmpty(trackName))
    return NULL;
struct myVariantsProject *list = myVariantsListProjects(userName), *proj;
struct myVariantsProject *found = NULL;
for (proj = list; proj != NULL; proj = proj->next)
    {
    if (sameOk(myVariantsProjectTrackName(proj), trackName))
        {
        found = proj;
        break;
        }
    }
if (found != NULL)
    {
    slRemoveEl(&list, found);
    found->next = NULL;
    }
myVariantsProjectFreeList(&list);
return found;
}

boolean myVariantsRenameProject(unsigned id, char *userName, char *label)
/* Set a project's label.  userName must own it, and the label must not be empty
 * or only whitespace.  Returns TRUE if a row was updated.  The table and the
 * track name are untouched, so visibility and the other per-track cart
 * variables survive a rename. */
{
char *cleanLabel = cloneString(label);
myVariantsStripControlChars(cleanLabel);
boolean ok = FALSE;
if (isNotEmpty(userName) && isNotEmpty(skipLeadingSpaces(cleanLabel)))
    {
    struct sqlConnection *central = hConnectCentral();
    if (sqlTableExists(central, MYVARIANTS_PROJECT_TABLE))
        ok = myVariantsProjectRename(central, id, userName, cleanLabel);
    myVariantsForgetProjects();
    hDisconnectCentral(&central);
    }
freeMem(cleanLabel);
return ok;
}

boolean myVariantsDropProject(unsigned id, char *userName)
/* Delete a project: its share, its registry row, then its table, in that
 * order, so a request that dies part way leaves a table no row points at.
 * userName must own the project.  Returns TRUE if it was deleted. */
{
if (isEmpty(userName))
    return FALSE;
struct sqlConnection *central = hConnectCentral();
if (!sqlTableExists(central, MYVARIANTS_PROJECT_TABLE))
    {
    hDisconnectCentral(&central);
    return FALSE;
    }
struct myVariantsProject *proj = myVariantsProjectById(central, id);
if (proj == NULL || !sameString(proj->userName, userName))
    {
    myVariantsProjectFreeList(&proj);
    hDisconnectCentral(&central);
    return FALSE;
    }
char *dbTable = cloneString(proj->dbTable);
myVariantsProjectFreeList(&proj);
if (sqlTableExists(central, MYVARIANTS_SHARE_TABLE))
    myVariantsRevokeSharesForProject(central, id);
boolean ok = myVariantsProjectDeleteRow(central, id, userName);
myVariantsForgetProjects();
hDisconnectCentral(&central);

if (ok)
    {
    /* The table can go away between asking and dropping, and a concurrent
     * delete should not abort. */
    struct sqlConnection *conn = hAllocConn(CUSTOM_TRASH);
    struct dyString *drop = sqlDyStringCreate("DROP TABLE IF EXISTS %s", dbTable);
    sqlUpdate(conn, dyStringCannibalize(&drop));
    hFreeConn(&conn);
    }
freeMem(dbTable);
return ok;
}

int myVariantsCountForDb(char *dbTable, char *targetDb)
/* Return how many annotations dbTable holds on targetDb.  0 if the table is
 * gone. */
{
if (isEmpty(dbTable) || isEmpty(targetDb))
    return 0;
/* A missing table makes the query fail, which reads as a count of 0.  One
 * query, because this runs for every project on every page. */
struct sqlConnection *conn = hAllocConn(CUSTOM_TRASH);
int count = 0;
char query[512];
sqlSafef(query, sizeof(query), "SELECT count(*) FROM %s WHERE db='%s'", dbTable, targetDb);
struct sqlResult *sr = sqlGetResultExt(conn, query, NULL, NULL);
if (sr != NULL)
    {
    char **row = sqlNextRow(sr);
    if (row != NULL && row[0] != NULL)
        count = sqlSigned(row[0]);
    sqlFreeResult(&sr);
    }
hFreeConn(&conn);
return count;
}

char *myVariantsSharedTrackName(struct myVariantsShare *share)
/* Return the track name a share draws as: MYVARIANTS_SHARED_TRACK_PREFIX and
 * the share id.  The token is not in the name, so cart variables named for the
 * track do not carry it into a saved session.  Caller frees. */
{
struct dyString *dy = dyStringCreate(MYVARIANTS_SHARED_TRACK_PREFIX "%u", share->id);
return dyStringCannibalize(&dy);
}

struct myVariantsShare *myVariantsResolveSharedTrack(char *trackName, struct cart *cart)
/* For a "myVariants_shared_<id>" custom-track name, look up and revalidate the
 * share record from hgcentral.  Returns NULL if the track is not a shared
 * track, the cart does not hold the share's token, or the share has been
 * revoked.  The returned share carries the validated projectId and permission;
 * callers should use these, not any cart-supplied value, for authorization and
 * scoping.  Caller frees with myVariantsShareFree.
 *
 * The token is the credential: anyone holding it may view the project, and may
 * edit it when the share says so.  The cart variable is the record that this
 * session was given the token, which is why cartLoadUserSession drops these
 * variables when a user loads somebody else's saved session - a session must
 * not pass the credential on. */
{
if (cart == NULL || !isMyVariantsSharedTrack(trackName))
    return NULL;
unsigned id = sqlUnsigned(trackName + strlen(MYVARIANTS_SHARED_TRACK_PREFIX));
struct sqlConnection *conn = hConnectCentral();
struct myVariantsShare *share = NULL;
if (sqlTableExists(conn, MYVARIANTS_SHARE_TABLE))
    share = myVariantsGetShareById(conn, id);
/* The id is in the track name for anyone to read, so it grants nothing.  The
 * token in the cart is what says this session was given the link. */
if (share != NULL)
    {
    char cartVar[256];
    safef(cartVar, sizeof(cartVar), MYVAR_SHARED_CART_PREFIX "%s", share->shareToken);
    if (!cartVarExists(cart, cartVar))
        myVariantsShareFree(&share);
    }
/* Opening the link is not enough when the share is restricted: what this user
 * may do replaces the link's own permission in the share handed back. */
if (share != NULL)
    {
    int access = myVariantsShareAccessFor(conn, share, getUserName());
    if (access == MYVAR_PERM_NONE)
        myVariantsShareFree(&share);
    else
        share->permission = access;
    }
hDisconnectCentral(&conn);
return share;
}

char *myVariantsShareDbTable(struct myVariantsShare *share)
/* Return the fully qualified table the share's project is stored in, or NULL
 * if the project is gone.  Caller frees. */
{
if (share == NULL)
    return NULL;
struct sqlConnection *central = hConnectCentral();
struct myVariantsProject *proj = NULL;
if (sqlTableExists(central, MYVARIANTS_PROJECT_TABLE))
    proj = myVariantsProjectById(central, share->projectId);
hDisconnectCentral(&central);
if (proj == NULL)
    return NULL;
/* A project id is only meaningful together with the owner the share names, so
 * confirm the two still agree before handing back a table. */
if (!sameOk(proj->userName, share->ownerUser))
    {
    myVariantsProjectFreeList(&proj);
    return NULL;
    }
char *dbTable = cloneString(proj->dbTable);
myVariantsProjectFreeList(&proj);
return dbTable;
}

char *myVariantsScopeWhere(char *database, char *trackName)
/* Return a SQL WHERE-clause fragment limiting a myVariants query to the rows a
 * page on database should see.  A project's table holds its annotations on
 * every assembly, so this is the assembly clause; the project itself is the
 * table, and needs no clause.  Returns NULL when there is nothing to add.
 * Caller frees. */
{
if (isEmpty(trackName) || !isMyVariantsTrack(trackName) || isEmpty(database))
    return NULL;
struct dyString *dy = sqlDyStringCreate("db='%s'", database);
return dyStringCannibalize(&dy);
}

void myVariantsStripHiddenFields(struct slName **pFieldList)
/* Remove any field whose name starts with "_hidden_" from the list in place.
 * Handles bare names ("_hidden_foo") and dotted/qualified names
 * ("db.table._hidden_foo") by checking the segment after the last '.'.
 * Used by hgTables for myVariants_shared_* tables so a recipient does not
 * see columns the owner has hidden. (Custom non-hidden columns are kept,
 * since they are part of the data the owner intentionally shared.) */
{
struct slName *kept = NULL, *fld, *next;
for (fld = *pFieldList; fld != NULL; fld = next)
    {
    next = fld->next;
    char *bare = strrchr(fld->name, '.');
    bare = bare ? bare + 1 : fld->name;
    if (startsWithNoCase("_hidden_", bare))
        freeMem(fld);
    else
        slAddHead(&kept, fld);
    }
slReverse(&kept);
*pFieldList = kept;
}

boolean myVariantsIsHiddenField(char *table, char *field)
/* TRUE if table is a myVariants table, bare or as db.table, and field is one
 * of its "_hidden_" columns.  NULL-safe. */
{
if (table == NULL || field == NULL)
    return FALSE;
char *bare = strrchr(table, '.');
bare = bare ? bare + 1 : table;
return isMyVariantsTrack(bare) && startsWithNoCase("_hidden_", field);
}

static char *myVariantsDescriptionHtml(char *trackName, char *ctDb)
/* Return the shared description page for a My Annotations track, with $db and
 * $track filled in so its Data Access links point at this track.  NULL if the
 * file is not installed.  Caller frees. */
{
char descPath[PATH_LEN];
safef(descPath, sizeof descPath, "%s/inc/myVariantsDesc.html", hDocumentRoot());
if (!fileExists(descPath))
    return NULL;
char *html = NULL;
readInGulp(descPath, &html, NULL);
if (isEmpty(html))
    {
    freeMem(html);
    return NULL;
    }
struct trackDb *tdb;
AllocVar(tdb);
tdb->track = trackName;
tdb->table = trackName;
hVarSubstInVar(trackName, tdb, ctDb, &html);
freeMem(tdb);
return html;
}

static struct customTrack *myVariantsTrackForProject(char *trackName, char *dbTable,
    char *shortLabel, char *longLabel, char *ctDb, int itemCount)
/* Build one My Annotations custom track.  There is no ct file: the annotations
 * are in SQL and every field here comes out of the registry, so the track is
 * assembled in memory rather than written to a file and parsed back.  That
 * also means no custom-track text a user can write ever names one of these
 * tables. */
{
struct customTrack *ct;
AllocVar(ct);
struct trackDb *tdb = customTrackTdbDefault();
tdb->track = cloneString(trackName);
tdb->table = cloneString(trackName);
tdb->shortLabel = cloneString(shortLabel);
tdb->longLabel = cloneString(longLabel);
tdb->type = cloneString(MYVARIANTS_TYPE);
tdb->grp = cloneString(MYVARIANTS_GROUP_NAME);
tdb->visibility = tvPack;
tdb->html = myVariantsDescriptionHtml(tdb->track, ctDb);
ct->tdb = tdb;
ct->genomeDb = cloneString(ctDb);
ct->dbTableName = cloneString(dbTable);
ct->fieldCount = MYVARIANTS_NUM_COLS;
/* dbTrackType is the loader type, and the annotations really are in SQL, so the
 * type checks in hgTables read it here as they always have.  dbTrack and
 * dbDataLoad stay FALSE on purpose: setting dbDataLoad sends every parse
 * through ctDbTableExists, which touches customTrash.metaInfo, and dbTrash
 * drops what it finds there after a few days.  These tables hold the user's
 * own data and must not be swept. */
ct->dbTrackType = cloneString(MYVARIANTS_TYPE);
ctAddToSettings(ct, "tdbType", MYVARIANTS_TYPE);
ctAddToSettings(ct, "itemRgb", "on");
ctAddToSettings(ct, "group", MYVARIANTS_GROUP_NAME);
/* ctAddToSettings hashes the pointer it is given rather than a copy, so the
 * value has to outlive this function. */
char countBuf[32];
safef(countBuf, sizeof countBuf, "%d", itemCount);
ctAddToSettings(ct, "itemCount", cloneString(countBuf));
/* Transcripts draw codons and amino acids when zoomed in.  Their coding region
 * is given by thickStart and thickEnd, which is what makes the track settings
 * page offer the codon coloring menu. */
ctAddToSettings(ct, BASE_COLOR_DEFAULT, BASE_COLOR_DRAW_GENOMIC_CODONS);
ctAddToSettings(ct, BASE_COLOR_USE_CDS, "given");
/* Filters on annotation type and on subtype, as
 * itemType:Annotation_type="value|label,..." subType:Subtype="value|label,...".
 * A subtype's label names its type, since the list holds every type's. */
if (ArraySize(myVariantsItemTypeLabels) != myVariantsNumItemTypes)
    errAbort("myVariantsItemTypeLabels does not match myVariantsItemTypes");
struct dyString *filter = dyStringNew(0);
dyStringAppend(filter, "itemType:Annotation_type=\"");
int ix;
for (ix = 0; ix < myVariantsNumItemTypes; ix++)
    {
    if (ix > 0)
        dyStringAppendC(filter, ',');
    dyStringPrintf(filter, "%s|%s", myVariantsItemTypes[ix], myVariantsItemTypeLabels[ix]);
    }
dyStringAppend(filter, "\" subType:Subtype=\"");
boolean first = TRUE;
for (ix = 0; ix < myVariantsNumItemTypes; ix++)
    {
    int subCount, subIx;
    char **subTypes = myVariantsSubTypes(myVariantsItemTypes[ix], &subCount);
    for (subIx = 0; subIx < subCount; subIx++)
        {
        if (!first)
            dyStringAppendC(filter, ',');
        first = FALSE;
        dyStringPrintf(filter, "%s|%s: %s", subTypes[subIx], myVariantsItemTypeLabels[ix],
            subTypes[subIx]);
        }
    }
dyStringAppendC(filter, '"');
ctAddToSettings(ct, FILTER_BY, dyStringCannibalize(&filter));
return ct;
}

void myVariantsAddTracks(struct customTrack **pCtList, struct cart *cart, char *genomeDb)
/* Append the signed-in user's My Annotations tracks for genomeDb, one per
 * project that has annotations there, plus one per share accepted into this
 * cart.  Replaces the ct file the feature used to write and parse back on
 * every request: the registry is the only copy of a project's name and table,
 * so there is nothing a file would add. */
{
if (isEmpty(genomeDb))
    return;
struct customTrack *added = NULL;
char *userName = getUserName();

/* The user's own projects. */
struct myVariantsProject *projects = myVariantsListProjects(userName), *proj;
for (proj = projects; proj != NULL; proj = proj->next)
    {
    int count = myVariantsCountForDb(proj->dbTable, genomeDb);
    if (count == 0)
        continue;
    struct dyString *longLabel = dyStringCreate("My Annotations: %s", proj->label);
    struct customTrack *ct = myVariantsTrackForProject(myVariantsProjectTrackName(proj),
        proj->dbTable, proj->label, dyStringContents(longLabel), genomeDb, count);
    dyStringFree(&longLabel);
    slAddHead(&added, ct);
    }
myVariantsProjectFreeList(&projects);

/* Shares accepted into this cart.  All of the metadata comes from the live
 * share and its project, never from the cart value. */
if (cart != NULL)
    {
    struct hashEl *shareVars = cartFindPrefix(cart, MYVAR_SHARED_CART_PREFIX), *el;
    for (el = shareVars; el != NULL; el = el->next)
        {
        /* The suffix of a cart variable name is whatever the request said it
         * was, so check it before it goes into a buffer. */
        char *token = el->name + strlen(MYVAR_SHARED_CART_PREFIX);
        if (!myVariantsIsShareToken(token))
            continue;
        struct sqlConnection *central = hConnectCentral();
        struct myVariantsShare *share = NULL;
        /* A link that was turned off, or that a signed-in user may not open, is
         * dropped from the cart.  A signed-out visitor keeps it, so the track
         * appears once they sign in. */
        boolean dropFromCart = FALSE;
        if (sqlTableExists(central, MYVARIANTS_SHARE_TABLE))
            {
            share = myVariantsGetShareByToken(central, token);
            dropFromCart = (share == NULL);
            }
        /* The owner already sees the project as their own track. */
        if (share != NULL && isNotEmpty(userName) && sameString(share->ownerUser, userName))
            myVariantsShareFree(&share);
        /* A restricted share draws only for the people the owner added. */
        if (share != NULL && myVariantsShareAccessFor(central, share, userName) == MYVAR_PERM_NONE)
            {
            dropFromCart = isNotEmpty(userName);
            myVariantsShareFree(&share);
            }
        struct myVariantsProject *shared = NULL;
        if (share != NULL && sqlTableExists(central, MYVARIANTS_PROJECT_TABLE))
            shared = myVariantsProjectById(central, share->projectId);
        hDisconnectCentral(&central);
        if (dropFromCart)
            {
            /* cartRemove can free the name el points to. */
            char cartVar[256];
            safef(cartVar, sizeof(cartVar), "%s", el->name);
            cartRemove(cart, cartVar);
            }
        if (shared == NULL)
            {
            myVariantsShareFree(&share);
            continue;
            }
        int count = myVariantsCountForDb(shared->dbTable, genomeDb);
        if (count > 0)
            {
            char *trackName = myVariantsSharedTrackName(share);
            struct dyString *shortLabel = dyStringCreate("%s's %s",
                share->ownerUser, shared->label);
            struct dyString *longLabel = dyStringCreate("Shared annotations: %s (from %s)",
                shared->label, share->ownerUser);
            struct customTrack *ct = myVariantsTrackForProject(trackName, shared->dbTable,
                dyStringContents(shortLabel), dyStringContents(longLabel), genomeDb, count);
            dyStringFree(&shortLabel);
            dyStringFree(&longLabel);
            freeMem(trackName);
            slAddHead(&added, ct);
            }
        myVariantsProjectFreeList(&shared);
        myVariantsShareFree(&share);
        }
    hashElFreeList(&shareVars);
    }

slReverse(&added);
*pCtList = slCat(*pCtList, added);
}

/* Why the last removal was refused, kept until the page can show it. */
static char *removalRefusedMessage = NULL;

char *myVariantsRemovalRefusedMessage()
/* Return the message saying why myVariantsHandleCtRemoval refused to remove a
 * track, or NULL if it did not.  The message is handed over once; the caller
 * frees it.  Custom tracks load with the cart, before a page is started, so
 * the CGI shows this on its page instead of in an early error. */
{
char *message = removalRefusedMessage;
removalRefusedMessage = NULL;
return message;
}

boolean myVariantsHandleCtRemoval(struct customTrack *ct, struct cart *cart,
                                  char *database)
/* Handle "Remove custom track" on a My Annotations track.  For an own track
 * this deletes the project: its share, its registry row and its table.  That
 * needs the write token in the request, so a link from another site cannot do
 * it; without the token the project is left alone, and
 * myVariantsRemovalRefusedMessage says why.  For a shared track it drops the
 * acceptance so the recipient stops seeing it, and leaves the owner's data
 * alone.  Returns TRUE when ct was a My Annotations track and this function
 * handled the cart cleanup, so the caller must skip its own.  The confirmation
 * is the caller's job; by the time we are here the user has agreed. */
{
if (ct == NULL || ct->tdb == NULL || !isMyVariantsType(ct->tdb->type))
    return FALSE;
char *trackName = ct->tdb->track;
if (isEmpty(trackName))
    return FALSE;

if (isMyVariantsSharedTrack(trackName))
    {
    struct myVariantsShare *share = myVariantsResolveSharedTrack(trackName, cart);
    if (share != NULL)
        {
        char cartVar[256];
        safef(cartVar, sizeof(cartVar), MYVAR_SHARED_CART_PREFIX "%s", share->shareToken);
        cartRemove(cart, cartVar);
        myVariantsShareFree(&share);
        }
    cartRemove(cart, trackName);
    return TRUE;
    }

char *userName = getUserName();
struct myVariantsProject *proj = myVariantsFindProject(userName, trackName);
if (proj == NULL)
    return FALSE;
/* Dropping a project's table cannot be undone, so the request has to carry the
 * write token that only this user's own pages have. */
if (!myVariantsWriteTokenOk(userName, cgiOptionalString(MYVARIANTS_TOKEN_VAR)))
    {
    struct dyString *dy = dyStringCreate("The track \"%s\" was not removed, because the "
        "request did not come from one of your own pages.  Use the Remove button on the "
        "track's settings page.", proj->label);
    freeMem(removalRefusedMessage);
    removalRefusedMessage = dyStringCannibalize(&dy);
    myVariantsProjectFreeList(&proj);
    return TRUE;
    }
myVariantsDropProject(proj->id, userName);
myVariantsProjectFreeList(&proj);
cartRemove(cart, trackName);
/* The track name is gone for good, so its own settings go with it.  Other
 * projects keep theirs because nothing here touches them. */
char prefix[256];
safef(prefix, sizeof prefix, "%s.", trackName);
cartRemovePrefix(cart, prefix);
return TRUE;
}

struct slPair *myVariantsGetDbCounts(char *userName)
/* Return a list of assemblies this user has annotations on, each val an item
 * count made with intToPt, summed over all of their projects.  Caller must
 * slPairFreeList the result.  Returns NULL if the user has no annotations. */
{
if (isEmpty(userName))
    return NULL;
struct myVariantsProject *projects = myVariantsListProjects(userName), *proj;
if (projects == NULL)
    return NULL;

struct hash *totals = hashNew(0);
struct slPair *counts = NULL;
struct sqlConnection *conn = hAllocConn(CUSTOM_TRASH);
for (proj = projects; proj != NULL; proj = proj->next)
    {
    if (!sqlTableExists(conn, proj->dbTable))
        continue;
    char query[512];
    sqlSafef(query, sizeof(query),
        "SELECT db, count(*) FROM %s WHERE db IS NOT NULL AND db != ''"
        " GROUP BY db", proj->dbTable);
    struct sqlResult *sr = sqlGetResult(conn, query);
    char **row;
    while ((row = sqlNextRow(sr)) != NULL)
        {
        struct hashEl *hel = hashLookup(totals, row[0]);
        if (hel == NULL)
            {
            struct slPair *pair = slPairNew(row[0], intToPt(sqlSigned(row[1])));
            slAddHead(&counts, pair);
            hashAdd(totals, row[0], pair);
            }
        else
            {
            struct slPair *pair = hel->val;
            pair->val = intToPt(ptToInt(pair->val) + sqlSigned(row[1]));
            }
        }
    sqlFreeResult(&sr);
    }
hFreeConn(&conn);
hashFree(&totals);
myVariantsProjectFreeList(&projects);
slSort(&counts, slPairCmp);
return counts;
}

struct slPair *myVariantsTableDbCounts(char *dbTable)
/* Return the assemblies one project's table has annotations on, each val an
 * item count made with intToPt, sorted by assembly name.  NULL if the table is
 * empty or gone.  Caller must slPairFreeList the result. */
{
if (isEmpty(dbTable))
    return NULL;
struct slPair *counts = NULL;
struct sqlConnection *conn = hAllocConn(CUSTOM_TRASH);
if (sqlTableExists(conn, dbTable))
    {
    char query[512];
    sqlSafef(query, sizeof(query),
        "SELECT db, count(*) FROM %s WHERE db IS NOT NULL AND db != '' GROUP BY db", dbTable);
    struct sqlResult *sr = sqlGetResult(conn, query);
    char **row;
    while ((row = sqlNextRow(sr)) != NULL)
        slAddHead(&counts, slPairNew(row[0], intToPt(sqlSigned(row[1]))));
    sqlFreeResult(&sr);
    }
hFreeConn(&conn);
slSort(&counts, slPairCmp);
return counts;
}

/* Built-in column names from myVariants.as - any column NOT in this list is a
 * user-added custom column.  Filtering by name (rather than index) is robust
 * against column reordering or future schema changes. */
static const char *builtInColumns[] = {
    "bin", "chrom", "chromStart", "chromEnd", "name", "score", "strand",
    "thickStart", "thickEnd", "itemRgb", "blockCount", "blockSizes",
    "chromStarts", "description", "db", "ref", "alt",
    "mouseover", "itemType", "subType", "exonFrames", "id",
};

static boolean isBuiltInColumn(char *name)
{
int i;
for (i = 0;  i < ArraySize(builtInColumns);  i++)
    if (sameString(name, builtInColumns[i]))
        return TRUE;
return FALSE;
}

void myVariantsGetFieldLists(char *dbTable, struct slName **retCustom,
    struct slName **retHidden)
/* Split one project's user-added columns into the visible ones and the hidden
 * ones, with the _hidden_ prefix stripped from the latter.  Both lists come off
 * a single description of the table.  Either return may be NULL if the caller
 * does not want that list.  Caller slFreeLists what it asked for. */
{
if (retCustom != NULL)
    *retCustom = NULL;
if (retHidden != NULL)
    *retHidden = NULL;
if (isEmpty(dbTable))
    return;

/* The table can be gone when the project was deleted in another window.  The
 * query then fails, which reads as no fields.  One query, because this runs for
 * every project on every page. */
struct sqlConnection *conn = hAllocConn(CUSTOM_TRASH);
struct slName *allFields = NULL;
char query[512];
sqlSafef(query, sizeof(query), "SHOW COLUMNS FROM %s", dbTable);
struct sqlResult *sr = sqlGetResultExt(conn, query, NULL, NULL);
if (sr != NULL)
    {
    char **row;
    while ((row = sqlNextRow(sr)) != NULL)
        slNameAddHead(&allFields, row[0]);
    sqlFreeResult(&sr);
    slReverse(&allFields);
    }
hFreeConn(&conn);
if (allFields == NULL)
    return;

struct slName *customFields = NULL, *hiddenFields = NULL, *field;
for (field = allFields; field != NULL; field = field->next)
    {
    if (isBuiltInColumn(field->name))
        continue;
    if (startsWithNoCase("_hidden_", field->name))
        slNameAddHead(&hiddenFields, field->name + strlen("_hidden_"));
    else
        slNameAddHead(&customFields, field->name);
    }
slFreeList(&allFields);
slReverse(&customFields);
slReverse(&hiddenFields);
if (retCustom != NULL)
    *retCustom = customFields;
else
    slFreeList(&customFields);
if (retHidden != NULL)
    *retHidden = hiddenFields;
else
    slFreeList(&hiddenFields);
}

struct slName *myVariantsGetCustomFields(char *dbTable)
/* Return list of user-added custom column names on one project's table.
 * Excludes built-in columns and _hidden_ prefixed columns.  Custom fields are
 * per project, so each project has its own list.
 * Caller must slFreeList the result. Returns NULL if no custom fields or table doesn't exist. */
{
struct slName *customFields = NULL;
myVariantsGetFieldLists(dbTable, &customFields, NULL);
return customFields;
}
