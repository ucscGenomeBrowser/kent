/* blatShare.h - reopen durable BLAT bigPsl results.  Shared by hgBlat (which rebuilds the results
 * table for a shared "?u=&s=" link) and hgc (which rebuilds one base-by-base alignment for a shared
 * alignment link), so both read the durable custom track through the same code and the same
 * server-file security check. */

/* Copyright (C) 2024 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#ifndef BLATSHARE_H
#define BLATSHARE_H

#include "psl.h"

struct cart;
struct trackDb;
struct dnaSeq;
struct customTrack;

boolean blatIsResultTrack(struct trackDb *tdb);
/* Return TRUE if tdb is a BLAT results custom track, tagged blatResult=on by hgc's buildBigPsl. */

struct psl *pslListFromBigPslFile(char *bbFileName, struct dnaSeq **retQuerySeqs);
/* Read every alignment out of a bigPsl bigBed file into a psl list, in query-display order.  The
 * two-char (query,target) strand pslFromBigPsl yields is collapsed to a single char for non-protein
 * queries, to match the classic/fresh result page.  If retQuerySeqs is non-NULL, also return the
 * query sequences stored in the file, one per query name, in the order they were first seen. */

struct psl *pslFromBigPslFileMatch(char *bbFileName, char *chrom, int tStart, char *qName,
                                   char **retSeq, char **retCds);
/* Return the single alignment in a bigPsl bigBed matching chrom:tStart and qName, together with its
 * stored query sequence (retSeq) and CDS (retCds) when those out pointers are non-NULL, or NULL if
 * there is no such alignment.  Caller frees the returned psl (and any returned seq and cds). */

char *blatFindPinnedBigPsl(struct cart *cart);
/* Return a cloned path to the BLAT bigPsl bigBed that hgc's buildBigPsl pinned in the cart
 * (blatLastBigBed), or NULL if there is none or it is not a file the server itself placed under its
 * trash / durable session-data dir.  A shared session (?u=&s=) can carry an arbitrary value here, so
 * this only ever accepts a local file on the isValidBigDataUrl trash/session-data allow-list - never
 * a remote URL or an arbitrary local path. */

char *blatPslSetting(char *pslName);
/* Return the value of the blatPsl track line setting for the search whose .pslx is pslName: the
 * file's base name, cgiEncoded.  The base name, since a search and a reopen of it (blatPslId=)
 * spell the trash path differently. */

struct customTrack *blatFindSearchCt(struct customTrack *ctList, char *pslName);
/* Return the BLAT results track in ctList that hgc built from the search whose .pslx is pslName,
 * or NULL.  The track is returned also when its bigBed file could not be opened (networkErrMsg
 * set, e.g. the trash cleaner removed it while the .pslx is still there), so callers that need a
 * working track must check networkErrMsg. */

char *blatCtPslId(struct trackDb *tdb);
/* Return the id of a BLAT results track that links use to reopen it (blatCtPsl=): the base name of
 * its search's .pslx, without the suffix, from the blatPsl setting.  Unlike the track id, which is
 * made from the track's name, it does not change when the track is renamed.  NULL for a track made
 * before tracks had a blatPsl setting.  Free with freeMem. */

struct customTrack *blatFindCtByPslId(struct customTrack *ctList, char *pslId);
/* Return the BLAT results track in ctList whose blatCtPslId() is pslId, or NULL, also if pslId
 * has characters other than letters, digits and '_'.  Same caveat as blatFindSearchCt: the
 * caller must check that the track's bigBed could be opened. */

#endif /* BLATSHARE_H */
