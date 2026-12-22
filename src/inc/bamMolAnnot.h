/* bamMolAnnot - molecular annotations on BAM reads: intervals along a single molecule, such as
 * the nucleosomes and methylation sensitive patches (MSPs) that fibertools calls on Fiber-seq
 * reads.  Read from the Ma/Aq tags (or MA/AQ, written by fibertools 0.10-0.12) described in
 * https://github.com/fiberseq/Molecular-annotation-spec, or from the older fibertools tags
 * ns/nl (nucleosomes) and as/al/aq (MSPs), and lifted to reference coordinates.
 * Ported from IGV's org.igv.alignment.fiberseq.MolecularAnnotations. */

#ifndef BAMMOLANNOT_H
#define BAMMOLANNOT_H

#include "bamFile.h"

#define BAM_MA_NUC "nuc"    /* nucleosome */
#define BAM_MA_MSP "msp"    /* methylation sensitive patch, a FIRE if qual > 0 */
#define BAM_MA_FIRE "fire"  /* not an interval type: an MSP with qual > 0, for display choices */

struct bamMaInterval
/* One annotation on a read, in reference coordinates. */
    {
    struct bamMaInterval *next;
    int start, end;         /* 0-based, half-open reference interval. */
    int qual;               /* First Aq quality, 0-255: the FIRE quality for an MSP. */
    char *type;             /* Annotation type as written in the tag, e.g. BAM_MA_NUC,
                             * BAM_MA_MSP or "footprint".  Not to be freed separately. */
    };

struct bamMaBlock
/* A gapless aligned block of a read. */
    {
    int tStart;             /* Reference start, 0-based. */
    int qStart;             /* Offset in the stored read sequence, soft clips included. */
    int size;               /* Length. */
    };

boolean bamMaHasTags(const bam1_t *bam);
/* Return TRUE if the read carries molecular annotation tags in either encoding. */

struct bamMaInterval *bamMaFromBam(const bam1_t *bam, int winStart, int winEnd);
/* Return the annotations of a read that overlap [winStart, winEnd): nucleosomes, then MSPs,
 * then the other types in tag order.  NULL if it has none or its tags are malformed or stale
 * (the read changed after it was annotated).  Free with slFreeList. */

struct bamMaInterval *bamMaFromMaString(char *ma, int *aq, int aqCount, int seqLength,
                                        boolean isRc, struct bamMaBlock *blocks, int blockCount);
/* Parse an Ma tag value with its Aq qualities and lift it to the reference.  All annotation
 * types are kept.  fire entries are not listed on their own: their quality goes to the MSP with
 * the same start and length.  seqLength is the length of the stored read sequence, 0 if absent.
 * Returns NULL for a malformed tag or one whose read length disagrees with seqLength. */

struct bamMaInterval *bamMaFromArrays(int *ns, int nsCount, int *nl, int nlCount,
                                      int *as, int asCount, int *al, int alCount,
                                      int *aq, int aqCount, int readLength, boolean isRc,
                                      struct bamMaBlock *blocks, int blockCount);
/* Lift the legacy ns/nl/as/al/aq arrays (0-based starts and lengths) to the reference.
 * Any array may be NULL. */

#endif /* BAMMOLANNOT_H */
