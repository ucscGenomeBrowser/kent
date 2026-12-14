/* chromSizes - read sequence sizes from a chrom.sizes, 2bit or bigBed file. */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#ifndef CHROMSIZES_H
#define CHROMSIZES_H

struct hash *chromSizesRead(char *fileName);
/* Read sequence sizes into a hash keyed by sequence name, whose values are long long *.
 * The file may be a 2bit file, a bigBed file, or a chrom.sizes text file (possibly gzipped)
 * with a name and a size on each line; further columns, blank lines and # comments are
 * ignored.  It may be a local file or a URL.  A bigBed lists only the sequences that have
 * items.  Aborts on a size that is not a number, or on a name listed twice with two
 * different sizes.  Free with hashFree. */

long long chromSizesFind(struct hash *sizes, char *name);
/* Return the size of name from a chromSizesRead hash, or -1 if it is not there. */

#endif /* CHROMSIZES_H */
