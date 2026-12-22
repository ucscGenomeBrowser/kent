/* quickLift genome annotations on the fly between assemblies using chain files */

/* Copyright (C) 2023 The Regents of the University of California 
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#ifndef QUICKLIFT_H      
#define QUICKLIFT_H      

#define quickLiftCartName     "hubQuickLift"

#define quickLiftChainTableConfVariable      "quickLiftChainName"
#define defaultQuickLiftChainTableName       "quickLiftChain"

struct psl;
struct chain;
struct mafAli;
struct dyString;
struct rmskOut;
struct rmskJoined;

struct quickLiftRegions
// store highlight information
{
struct quickLiftRegions *next;
unsigned type;
char *chrom;
long chromStart;
long chromEnd;
char *bases;
unsigned baseCount;
char *oChrom;
long oChromStart;
long oChromEnd;
char *otherBases;
unsigned otherBaseCount;
char * id;
};

#define QUICKTYPE_INSERT     0
#define QUICKTYPE_DEL      1
#define QUICKTYPE_DOUBLE     2
#define QUICKTYPE_MISMATCH     3

extern char *quickTypeStrings[];

typedef struct slList *(*ItemLoader2)(char **row, int numFields);
/* Load a bed file from an SQL query result. */

struct bigBedInterval *quickLiftGetIntervals(char *instaPortFile, struct bbiFile *bbi,   char *chrom, int start, int end, struct hash **pChainHash);
/* Return intervals from "other" species that will map to the current window.
 * These intervals are NOT YET MAPPED to the current assembly.
 */

struct bed *quickLiftIntervalsToBed(struct bbiFile *bbi, struct hash *chainHash, struct bigBedInterval *bb);
/* Using chains stored in chainHash, port a bigBedInterval from another assembly to a bed
 * on the reference.
 */

struct bed *quickLiftIntervalsToBedClip(struct bbiFile *bbi, struct hash *chainHash, struct bigBedInterval *bb);
/* Like quickLiftIntervalsToBed, but an item too big for the chains we loaded is pulled in
 * to what they cover rather than dropped.  Callers that need the item's true extent (the
 * details page) should use quickLiftIntervalsToBed instead. */

struct bed *quickLiftIntervalsToBedKeepIntron(struct bbiFile *bbi, struct hash *chainHash,
                                              struct bigBedInterval *bb, boolean *retOutside);
/* Like quickLiftIntervalsToBedClip, for a multi-region space:  an item whose only part in
 * the space is between its blocks comes back with no blocks, which draws as an intron
 * line, where the other lifts drop it.  An item with no aligned base anywhere in its range
 * lies outside the space:  it comes back NULL with *retOutside set, and is not a failed
 * lift.  With multiRegionSpaces off it is quickLiftIntervalsToBedClip. */

struct slList *quickLiftSql(struct sqlConnection *conn, char *quickLiftFile, char *table, char *chromName, int winStart, int winEnd,  char *query, char *extraWhere, ItemLoader2 loader, int numFields, struct hash *chainHash);
/* Load a list of items (usually beds) from another database in a region that corresponds to chromName:winStart-winEnd in the reference database.
 * Fill a hash with the chains that were used to map the desired range.  These chains will be used to map the query side items back to the reference. */

struct genePred *quickLiftGenePreds(struct sqlConnection *conn, char *quickLiftFile, char *table, char *chromName, int winStart, int winEnd, char *extraWhere, struct hash *chainHash);
/* Like quickLiftSql, but load genePreds through a genePredReader so the actual set of
 * (extended) genePred columns in the table is honored rather than assuming 15 columns.
 * Fill a hash with the chains that were used to map the desired range. */

unsigned quickLiftGetChainId(struct cart *, char *fromDb, char *toDb);
/* Return the id from the quickLiftChain table for given assemblies. */

char *quickLiftGetChainPath(struct cart *, char *fromDb, char *toDb);
/* Return the path from the quickLiftChain table for given assemblies. */

struct bed *quickLiftBeds(struct bed *bedList, struct hash *chainHash, boolean blocked);
// Map a list of bedd in query coordinates to our current reference

struct quickLiftRange
// One of two things.  From quickLiftSourceRanges and friends, a range in the other assembly
// that some part of the reference window maps back to:  chrom, start and end are in the other
// assembly and sourceStart and strand are unused.  From quickLiftMapToReference and
// quickLiftMapToReferenceIn, a piece of a source range as it lands on the reference:  chrom,
// start and end are on the reference, and from quickLiftMapToReferenceIn only, sourceStart and
// strand say where it came from.
{
struct quickLiftRange *next;
char *chrom;            /* sequence name, in the other assembly or the reference as above */
int start;
int end;
int sourceStart;        /* a piece:  the start of its bases in the other assembly */
char strand;            /* a piece:  '-' when the reference runs the other way, so
                         * sourceStart lands on end-1 rather than start */
};

struct quickLiftRange *quickLiftSourceRanges(char *quickLiftFile, char *chrom, int start, int end,
    struct hash *chainHash);
// The ranges in the other assembly that map into chrom:start-end on the reference.  The
// chains that do the mapping are added to chainHash, which is the form the lift functions
// read.  Use this when the items cannot be had from a query quickLiftSql knows how to make.

struct quickLiftRange *quickLiftMapToReference(struct hash *chainHash, struct hash *blockCache,
                                               char *chrom, int start, int end);
// Map chrom:start-end in the other assembly onto the reference through the chains in
// chainHash, one piece for every aligned block it overlaps, in reference coordinates.
// blockCache is a hash from newHash() that the caller keeps across a run of calls:  it holds
// each chain's blocks in an array, so finding them is a binary search.  Free it with
// quickLiftBlockCacheFree().

struct quickLiftRange *quickLiftMapToReferenceIn(struct hash *chainHash, struct hash *blockCache,
                                                 char *chrom, int start, int end,
                                                 char *refChrom, int refStart, int refEnd);
// Like quickLiftMapToReference, but only the pieces on refChrom that overlap refStart-refEnd,
// not clipped to it, and each piece says where it came from (sourceStart and strand), for
// quickLiftPieceToReference.  Free them with quickLiftRangeListFree().

void quickLiftPieceToReference(struct quickLiftRange *piece, int srcStart, int srcEnd,
                               int *retStart, int *retEnd);
// Where srcStart-srcEnd, which lies inside a piece from quickLiftMapToReferenceIn, lands on
// the reference.  On a '-' piece the reference runs backwards.

void quickLiftBlockCacheFree(struct hash **pBlockCache);
// Free a blockCache from quickLiftMapToReference() or quickLiftMapToReferenceIn().  The chains
// are not freed.

struct quickLiftRange *quickLiftSourceRangesMerged(char *quickLiftFile, char *chrom, int start,
    int end, struct hash *chainHash);
// The ranges from quickLiftSourceRangesExact sorted, with overlapping ones merged, so that
// two ranges never ask for the same rows twice.

void quickLiftRangeListFree(struct quickLiftRange **pList);
// Free a list of quickLiftRanges and their chroms.

struct quickLiftRange *quickLiftSourceRangesExact(char *quickLiftFile, char *chrom, int start,
    int end, struct hash *chainHash);
// Like quickLiftSourceRanges, but only the source bases that map into the window itself,
// with no padding.  Right for anything read by a range query that returns every item
// overlapping the range, such as maf blocks and their summaries.  With quickLiftSplitRanges
// a chain's range is also cut wherever it skips more than QUICKLIFT_SPLIT_GAP source bases.

struct hash *quickLiftChainHash(char *quickLiftFile, char *chrom, int start, int end);
// Load the quickLift chains covering chrom:start-end on the reference and return them in a
// hash keyed on the other assembly's sequence names, which is the shape the lift functions
// want.  Use this when the items were fetched some other way, so quickLiftSql was not the
// thing that collected the chains.

struct psl *quickLiftPsl(struct hash *chainHash, struct hash **pMapPsls, struct psl *psl);
// Map the target side of an alignment from the other assembly onto our current reference.
// The query side (the mRNA, EST or protein the alignment is to) is left alone.  Returns
// NULL if the alignment doesn't map.  pMapPsls points at a hash of mapping alignments the
// caller keeps across a run of items; point it at a NULL hash to start.

struct mafAli *quickLiftDropMafsBefore(struct mafAli *mafList, int prevEnd);
// Free and drop the blocks whose first row starts before prevEnd.  Use this when reading
// blocks for sorted ranges that do not overlap, with prevEnd the end of the range before on
// the same sequence:  a block that crosses from one range into the next is returned by both.

struct mafAli *quickLiftMafs(struct hash *chainHash, struct mafAli *mafList,
    char *sourceDb, char *refDb, char *refChrom, char *refSrc, int refSrcSize);
// Map MAF blocks from the other assembly onto our current reference.  A block is cut at
// every chain block boundary, since a MAF block has to be one contiguous run on its first
// row and the lift does not keep the reference contiguous.  refSrc is the name the browser
// expects on the reference row, "<db>.<chrom>", with no hub prefix.  The bases on that row
// are replaced with refDb's own sequence of refChrom.

boolean quickLiftIsLifted(struct trackDb *tdb);
// TRUE when this track's data comes from another assembly and there is enough to lift it.
// Both halves have to be there:  the chain file that does the lifting and the assembly the
// data came from.  A hub can set either one on its own, and half the pair is no use.

boolean quickLiftIsOwnChainTrack(struct trackDb *tdb);
// TRUE when this is the chain track quickLift builds to show the lift itself.  That stanza
// carries quickLiftUrl and quickLiftDb like any lifted track, but its data is already in
// reference coordinates and must not be lifted a second time.

struct chain *quickLiftChain(struct hash *chainHash, struct hash **pMapPsls,
    struct chain *chain);
// Map a chain's target side from the other assembly onto our current reference.  A chain is
// an alignment between that assembly and some other species, so this composes the two and
// leaves a chain between the reference and that species.  The query side is left alone.
// Returns NULL if the chain doesn't map.  The chain handed in is not modified.

struct psl *quickLiftPsls(struct hash *chainHash, struct psl *pslList);
// Map a list of alignments in the other assembly's coordinates onto our current reference.
// Alignments that don't map are dropped.

struct encodePeak *quickLiftPeaks(struct encodePeak *peakList, struct hash *chainHash);
// Map a list of encodePeaks in query coordinates to our current reference.  These can't go
// through quickLiftBeds:  the thickStart and thickEnd it assigns overlay signalValue and
// pValue in struct encodePeak.

boolean quickLiftEnabled(struct cart *cart);
/* Return TRUE if feature is available */

boolean quickLiftBarChartEnabled(struct cart *cart);
/* Return TRUE if quickLift is allowed to lift bigBarChart tracks.  Off unless hg.conf says
 * browser.quickLiftBarChart=on, and a cart variable of the same name overrides that. */

boolean quickLiftMuteTrianglesEnabled(struct cart *cart);
/* Return TRUE if the difference triangles on a quickLift chain track are drawn in faded
 * colors when there are more of them than fit side by side.  Off unless hg.conf says
 * browser.quickLiftMuteTriangles=on, and a cart variable of the same name overrides that. */

boolean quickLiftGtexEnabled(struct cart *cart);
/* Return TRUE if a quickLifted GTEx gene track is drawn as GTEx, with its bar charts, from
 * genes and gene models read out of the assembly it came from through the chain.  Off, it
 * is drawn as a plain bed.  Off unless hg.conf says browser.quickLiftGtex=on,
 * and a cart variable of the same name overrides that. */

boolean quickLiftPieceLabelEnabled(struct cart *cart);
/* Return TRUE if the mouseover of a quickLifted item that is drawn in more than one piece
 * says which piece it is.  FALSE when quickLiftMultiChain is off.  hg.conf
 * browser.quickLiftPieceLabel, overridden by a cart variable of that name.  refs #38816 */

struct quickLiftPieces *quickLiftPiecesNew();
/* A new, empty record of source items and their lifted copies. */

void quickLiftPiecesFree(struct quickLiftPieces **pPieces);
/* Free a record from quickLiftPiecesNew(). */

void quickLiftPieceSource(struct quickLiftPieces *pieces, void *item, char *name, char *chrom,
                          int start, int end);
/* Before the lift:  item is a copy of the source item called name at chrom:start-end.  Copies
 * read for different chains are separate items with the same name and source position. */

void quickLiftPieceLanded(struct quickLiftPieces *pieces, void *item, char *chrom, int start);
/* After the lift:  item, given to quickLiftPieceSource() before, landed at chrom:start and
 * is drawn.  Only the copies that land are counted. */

boolean quickLiftPieceNumber(struct quickLiftPieces *pieces, void *item, int *retNumber,
                             int *retCount);
/* Once every copy has landed:  if item is one of two or more copies of its source item that
 * landed, return TRUE with which one it is, counted along the reference from 1, and how many
 * there are.  Only copies read for this window are known, so the count is of the pieces
 * here, not of every piece the item has. */

boolean quickLiftIsLiftedGtex(struct cart *cart, struct trackDb *tdb);
/* Return TRUE if tdb is a quickLifted GTEx gene track to draw and click as GTEx:  it is
 * lifted, its name past the hub prefix starts with gtexGene, and browser.quickLiftGtex is on. */

boolean quickLiftMafSummaryEnabled(struct cart *cart);
/* Return TRUE if a quickLifted maf track reads its summary table above the summary window
 * size, lifted from the assembly it came from, and reads its blocks with no padding around
 * the window.  Off unless hg.conf says browser.quickLiftMafSummary=on, and a cart variable
 * of the same name overrides that. */

boolean quickLiftWigTableOk(char *liftDb, char *table);
// TRUE if table in liftDb may be read as a lifted wig:  liftDb is an assembly this server has
// in its own database, and table is a wiggle table in it.

boolean quickLiftWigEnabled(struct cart *cart);
/* Return TRUE if quickLift is allowed to lift wig tracks, the kind kept in a table and a
 * .wib file.  Off unless hg.conf says browser.quickLiftWig=on, and a cart variable of the
 * same name overrides that. */

boolean quickLiftRmskEnabled(struct cart *cart);
/* Return TRUE if quickLift is allowed to lift rmsk (RepeatMasker) tracks.  Off unless hg.conf
 * says browser.quickLiftRmsk=on, and a cart variable of the same name overrides that. */

struct rmskOut *quickLiftSqlLoadRmsk(struct trackDb *tdb, char *trackTable, char *chrom,
    int start, int end, struct hash *chainHash);
/* Read the rows of a quickLifted rmsk track from the assembly it came from, over the source
 * ranges that map into chrom:start-end on the reference.  The rows are NOT lifted:  lift each
 * one with quickLiftRmskOut() through quickLiftChainHashForRange(chainHash, row, ...).  chainHash,
 * from newHash(), is filled with the chains that do the lifting. */

boolean quickLiftRmskOut(struct hash *chainHash, struct rmskOut *ro);
/* Lift an rmsk row read from the assembly it came from onto the reference, in place:
 * genoName, genoStart, genoEnd and strand.  repStart, repEnd and repLeft are left in the
 * convention of the source strand, so save ro->strand first if they are to be read.  Returns
 * FALSE, with the row unchanged, if it does not map. */

boolean quickLiftIsLiftedRmskJoined(struct cart *cart, struct trackDb *tdb);
/* Return TRUE if tdb is a quickLifted RepeatMasker Viz. track (rmskJoined) to draw and click
 * as one:  it is lifted, its name past the hub prefix starts with rmskJoined, and
 * browser.quickLiftRmsk is on. */

struct rmskJoined *quickLiftSqlLoadRmskJoined(struct trackDb *tdb, char *trackTable,
    char *chrom, int start, int end, struct hash *chainHash);
/* Read the rows of a quickLifted rmskJoined track from the assembly it came from, over the
 * source ranges that map into chrom:start-end on the reference.  The rows are NOT lifted:
 * lift each one with quickLiftJoinedRepeat() through quickLiftChainHashForRange(chainHash, row, ...).
 * chainHash, from newHash(), is filled with the chains that do the lifting. */

boolean quickLiftJoinedRepeat(struct hash *chainHash, char **pChrom, unsigned *pChromStart,
    unsigned *pChromEnd, char *strand, unsigned *pAlignStart, unsigned *pAlignEnd,
    int *pBlockCount, int *blockSizes, int *blockRelStarts);
/* Lift a joined RepeatMasker item (an rmskJoined row or a bigRmsk record) onto the reference,
 * in place.  Each aligned block (blockRelStarts not -1) is lifted on its own;  the unaligned
 * blocks hold consensus lengths, not genome positions, and are kept.  An aligned block that
 * does not map, or maps to another sequence or strand than the first one that does, becomes
 * part of the unaligned run beside it, so the blocks may get fewer.  On a '-' chain the
 * blocks are reversed and the strand flipped.  If no aligned block maps, the item's extent is
 * lifted instead, and what lands becomes a single unaligned block, with chromStart-chromEnd
 * and alignStart-alignEnd both set to it.  *pChrom is freed and replaced with a copy of the
 * reference chrom.  Returns FALSE, with the blocks partly rewritten, if there are no blocks,
 * nothing of the item maps, or the aligned blocks land out of order:  drop the item then. */

boolean quickLiftAlignmentsEnabled(struct cart *cart);
/* Return TRUE if quickLift is allowed to lift alignment tracks: psl, bigPsl, chain,
 * bigChain, maf, bigMaf and wigMaf.  Off unless hg.conf says
 * browser.quickLiftAlignments=on, and a cart variable of the same name overrides that. */

struct quickLiftRegions *quickLiftGetRegions(char *ourDb, char *liftDb, char *quickLiftFile, char *chrom, int seqStart, int seqEnd);
/* Figure out the highlight regions and cache them. */

char *quickLiftChainTable();
/* Return the name of the quickLiftChain table. */

void quickLiftResolveTable(struct trackDb *tdb, char *trackTable, char **retTable, char **retLiftDb);
/* Resolve the table name and liftDb for a quickLift track.  For custom tracks,
 * sets *retLiftDb to CUSTOM_TRASH and *retTable to the dbTableName setting;
 * otherwise sets *retTable to trackTable. Caller should have already set
 * *retLiftDb to trackDbSetting(tdb, "quickLiftDb"). */

struct bed *quickLiftSqlLoadBeds(struct trackDb *tdb, char *trackTable, char *liftDb,
    char *chrom, int start, int end, char *extraWhere,
    ItemLoader2 loader, int numFields, boolean blocked);
/* Load items from another assembly via quickLift SQL, map them back to the reference,
 * and return the lifted beds that overlap chrom:start-end.  Handles custom track table
 * resolution internally.  Caller provides liftDb from trackDbSetting(tdb, "quickLiftDb"). */

struct bed *quickLiftSqlLoadBedsInSpace(struct trackDb *tdb, char *trackTable, char *liftDb,
    char *chrom, int start, int end, char *extraWhere, ItemLoader2 loader, int numFields);
/* Like quickLiftSqlLoadBeds, for a multi-region space.  An item is lifted the way
 * quickLiftIntervalsToBedKeepIntron() lifts a bigBed item:  one that runs out of a region
 * is clipped to the region, and one whose only part in view is between its blocks is kept
 * with no blocks.  A bed with fewer than 12 fields comes back with one block.  refs #37788 */

struct slList *quickLiftSqlLoadItems(struct trackDb *tdb, char *trackTable,
    char *chrom, int start, int end, char *extraWhere,
    struct slList *(*loader)(char **row),
    void (*adjust)(void *item, boolean flipped, int clippedStart), boolean keepSize);
/* Load items of any type whose struct begins like a struct bed3 (next, chrom, chromStart,
 * chromEnd) from the track's quickLiftDb, and lift those three fields in place to the
 * reference.  The rest of each item is left as loaded, so a track with its own loader
 * and drawing keeps both.  Items that do not lift, or lift outside chrom:start-end, are
 * dropped.  The list is not sorted.
 * An item is normally clipped to what lifts.  With keepSize it is instead placed whole
 * through the first aligned block it has in the window, so that positions counted from
 * its chromStart (blocks, an aligned part) stay right where it runs past a region's edge;
 * only a start before 0 is clipped, by clippedStart bases.
 * If adjust is not NULL it is called on each lifted item, with flipped TRUE when the lift
 * turned the item around, as one placed in reverse in a multi-region space is. */

boolean quickLiftLiftPos(char *sourceDb, char *destDb,
    char *chrom, int start, int end,
    char **retChrom, int *retStart, int *retEnd);
/* Map a position from source (sourceDb) coords to destination (destDb) coords
 * using the liftOver chain for sourceDb -> destDb.  Used to remap hgFind
 * results from quickLifted bigBed tracks back to the destination assembly. */

boolean quickLiftHubRemoveTrack(struct cart *cart, char *sourceDb, char *trackName);
/* Remove a track stanza from the quickLift hub file for sourceDb.  Returns
 * TRUE if a stanza matching trackName was found and removed. */

boolean quickLiftMultiChainEnabled();
/* Lift an item through every chain it overlaps, rather than only the best one.  hg.conf
 * quickLiftMultiChain, off by default. */
/* Where multiRegionSpaces is on, the default is on. */

/* With quickLiftSplitRanges the exact source ranges are cut wherever the chain skips more
 * than this many source bases.  A gap smaller than this is cheaper to read across than to
 * ask for twice. */
#define QUICKLIFT_SPLIT_GAP 10000

/* The most bases of an insertion or deletion that the Alignment Differences mouseover and
 * details page list.  A longer one shows only its length. */
#define QUICKLIFT_SHOW_BASES 100

boolean quickLiftSplitRangesEnabled();
/* Cut each chain's source range at large gaps, merge the ranges where they overlap, and
 * read an item only once when it crosses from one range into the next.  hg.conf
 * quickLiftSplitRanges, off by default. */
/* Where multiRegionSpaces is on, the default is on. */

struct quickLiftQueryRange
/* A source range to read items from, and the chain it is read for (0 when the ranges of
 * all the chains were merged). */
    {
    struct quickLiftQueryRange *next;
    char *chrom;
    int start, end;
    int chainId;
    };

void quickLiftChainSourceRuns(struct chain *chain, int tStart, int tEnd,
                              struct quickLiftRange **pRangeList);
/* The source ranges of chain that map into tStart..tEnd, in plus-strand source
 * coordinates, cut wherever the chain skips more than QUICKLIFT_SPLIT_GAP source bases.
 * Each piece is added to *pRangeList.  chain is as loaded, the reference on the target
 * side.  Exported, like the three below, for quickLiftTester. */

struct quickLiftQueryRange *quickLiftQueryRanges(struct chain *chainList, int tStart, int tEnd,
                                                 boolean perChain, boolean split);
/* The source ranges that map into tStart..tEnd.  With split they are cut at large gaps in
 * each chain, sorted, and merged where they overlap:  with perChain each chain keeps its
 * own ranges, and otherwise the ranges of all the chains are merged.  Without split there
 * is one range per chain, in chain order.  Free with quickLiftQueryRangeFreeList(). */

void quickLiftQueryRangeFreeList(struct quickLiftQueryRange **pList);
/* Free a list of quickLiftQueryRanges. */

char *quickLiftRangeWhere(struct dyString *dy, char *startField, int prevEnd, char *extraWhere);
/* The extraWhere for reading a range that follows one ending at prevEnd on the same
 * sequence:  extraWhere plus "startField >= prevEnd", built in dy.  Returns extraWhere
 * itself when startField is NULL. */

struct hash *quickLiftChainHashForItem(struct hash *chainHash, void *item);
/* The chain hash to lift item through:  with quickLiftMultiChain, a hash of just the chain
 * it was loaded for, when it was loaded that way, and otherwise chainHash itself.  item must be the pointer the
 * loader returned, asked about before anything frees it;  a copy falls back to chainHash.
 * The one-chain hash is reused for the next item, so lift through it before asking again. */

struct hash *quickLiftChainHashForRange(struct hash *chainHash, void *item, char *chrom,
                                        int start, int end);
/* The chain hash to lift an item over chrom:start-end through:  one chain, which with
 * quickLiftMultiChain is the one item was loaded for, and otherwise the chain in chainHash
 * with the most aligned bases in the range, as remapBlockedBed() picks it.  item may be NULL.
 * Returns NULL if no chain covers the range.  The hash is reused for the next item, so lift
 * through it before asking again. */

char *quickLiftRemapRange(struct hash *chainHash, void *item, char *chrom, int start, int end,
                          char strand, char **retChrom, int *retStart, int *retEnd,
                          char *retStrand);
/* Lift chrom:start-end through one chain:  with quickLiftMultiChain the one item was loaded
 * for, and otherwise the chain in chainHash with the most aligned bases in the range.  item
 * may be NULL.  Return NULL on success, or why the range did not lift. */

void quickLiftCalcGenePreds(struct genePred *gpList, struct hash *chainHash,
                            double minMatch, double minBlocks, bool fudgeThick,
                            boolean multiple, bool preserveInput);
/* calcLiftOverGenePreds() for genePreds read by quickLiftGenePreds():  each one is lifted
 * through the chain it was read for when that is known, and through chainHash otherwise.
 * As there, a genePred that does not lift comes back with a NULL chrom. */

boolean quickLiftSnappedSpan(struct hash *chainHash, void *item, char *chrom, int start,
                             int end, char strand, char **retChrom, int *retStart, int *retEnd,
                             char *retStrand);
/* In a multi-region space:  pull chrom:start-end in to its first and last aligned base on
 * the chain item lifts through, and lift that span.  For an item that runs out of a region,
 * this is how far its line reaches in the space.  Return FALSE if no part of the range is
 * aligned, or multiRegionSpaces or quickLiftMultiChain is off. */

boolean quickLiftIntronOnlyGenePred(struct hash *chainHash, struct genePred *gp);
/* Before quickLiftCalcGenePreds() in a multi-region space:  if no exon of gp has an aligned
 * base but part of the span between its exons does, lift that part by itself and leave gp
 * with no exons, which draws as an intron line.  Return TRUE if gp was lifted here:  it is
 * then in the space's coordinates and must not go through quickLiftCalcGenePreds().
 * Always FALSE when multiRegionSpaces or quickLiftMultiChain is off. */

int *quickLiftClipGenePredToBlocks(struct hash *chainHash, struct genePred *gp);
/* Before quickLiftCalcGenePreds() in a multi-region space:  pull each exon's ends in to the
 * nearest aligned base of the chain gp lifts through, and drop the exons with nothing aligned.
 * A region can end inside an exon, and liftOver places only an exon whose two ends are both
 * aligned.  Not for a caller that needs a gene's true extent, such as a details page.
 * Return, for each exon kept, how many coding bases of the whole gene lie 5' of its first
 * coding base (-1 for an exon with none), so that codons can keep their numbers;  NULL if
 * nothing was clipped, or multiRegionSpaces is off. */

#endif
