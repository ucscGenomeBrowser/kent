/* multiRegionSegmentsTester - the region list of the trackDb setting multiRegionField, e.g. the
 * two parts of a fusion gene, read from a bigBed field by hgc:  multiRegionSegmentsParse(),
 * multiRegionSegmentsFlank(), multiRegionSegmentsToBed() and multiRegionSegmentsToHighlight().
 *
 * The list comes from a data file, maybe from a hub, so a bad list must give NULL and no
 * link, never a BED that hgTracks rejects.  Each case prints the input and the BED, or NULL.
 * The flank is added on the side a segment is drawn first or last, which for a '-' segment
 * is the other side of the chromosome.  Uses hg38 chrom sizes (chr2 is 242193529 bases).
 *
 * refs #34083 */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "dystring.h"
#include "multiRegionSpace.h"

static void testOne(char *segments, char *descr, int flank)
/* Print the BED for segments with flank added, the highlight and the bases added, or NULL. */
{
printf("== %s | %s | flank %d\n", naForNull(segments), naForNull(descr), flank);
struct multiRegionSegment *segs = multiRegionSegmentsParse("hg38", segments);
if (segs == NULL)
    {
    printf("NULL\n\n");
    return;
    }
char *highlight = multiRegionSegmentsToHighlight("hg38", segs, "aaffff");
int before, after;
multiRegionSegmentsFlank("hg38", segs, flank, &before, &after);
char *bed = multiRegionSegmentsToBed("hg38", segs, descr);
printf("%shighlight %s\nadded before %d, after %d, size %lld\n\n", bed, highlight, before, after,
       multiRegionSegmentsSize(segs));
freeMem(bed);
freeMem(highlight);
multiRegionSegmentFreeList(&segs);
}

int main(int argc, char *argv[])
{
/* EML4::ALK: + then -, as the fusion track writes it.  The flank goes left of EML4 and,
 * as ALK is drawn reversed, right of ALK. */
testOne("chr2:42169350-42245687:+:EML4,chr2:29192774-29223528:-:ALK", "EML4::ALK.1.3p", 250000);
testOne("chr2:42169350-42245687:+:EML4,chr2:29192774-29223528:-:ALK", NULL, 0);
/* one '-' segment gets both flanks, swapped */
testOne("chr2:1000-2000:-:A", NULL, 100);
/* the flank is clipped at both chromosome ends */
testOne("chr2:5-5,chr2:242193500-242193529", NULL, 100);
/* strand and label are optional; without a label, the region is named by its position */
testOne("chr2:100-200", NULL, 0);
testOne("chr2:100-200:-", NULL, 0);
testOne("chr2:100-200:BCR", NULL, 0);
/* a label that looks like a range is still a label */
testOne("chr2:100-200:+:3-4", NULL, 0);
/* white space and '#' in a label would break the BED line */
testOne("chr2:100-200:+:a#b c , chr2:300-400", "two\nlines", 0);
/* rejected:  empty, past the chromosome end, start 0, end before start, unknown sequence,
 * no range, a bad strand followed by a label, digits overflowing 32 bits */
testOne("", NULL, 0);
testOne(" , ", NULL, 0);
testOne("chr2:242193500-242193530", NULL, 0);
testOne("chr2:0-10", NULL, 0);
testOne("chr2:20-10", NULL, 0);
testOne("chrNope:1-10", NULL, 0);
testOne("chr2", NULL, 0);
testOne("chr2:1-10:x:label", NULL, 0);
testOne("chr2:1-99999999999", NULL, 0);
/* one bad region makes the whole list fail */
testOne("chr2:1-10,chrNope:1-10", NULL, 0);
/* more than MULTI_REGION_FIELD_MAX_SEGMENTS regions */
struct dyString *dy = dyStringNew(0);
int i;
for (i = 0; i < MULTI_REGION_FIELD_MAX_SEGMENTS + 1; i++)
    dyStringPrintf(dy, "%schr2:%d-%d", (i > 0 ? "," : ""), i*10+1, i*10+5);
struct multiRegionSegment *segs = multiRegionSegmentsParse("hg38", dy->string);
printf("== %d regions\n%s\n", MULTI_REGION_FIELD_MAX_SEGMENTS + 1, segs ? "parsed" : "NULL");
return 0;
}
