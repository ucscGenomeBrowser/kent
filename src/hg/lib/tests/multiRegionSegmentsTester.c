/* multiRegionSegmentsTester - multiRegionSegmentsToBed() reads the region list of the trackDb
 * setting multiRegionField, e.g. the two parts of a fusion gene, from a bigBed field.
 *
 * The list comes from a data file, maybe from a hub, so a bad list must give NULL and no
 * link, never a BED that hgTracks rejects.  Each case prints the input and the BED, or NULL.
 * Uses hg38 chrom sizes (chr2 is 242193529 bases).
 *
 * refs #34083 */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "dystring.h"
#include "multiRegionSpace.h"

static void testOne(char *segments, char *descr)
/* Print the BED for segments, or NULL. */
{
char *bed = multiRegionSegmentsToBed("hg38", segments, descr);
printf("== %s | %s\n%s\n", naForNull(segments), naForNull(descr), bed ? bed : "NULL\n");
freeMem(bed);
}

int main(int argc, char *argv[])
{
/* EML4::ALK: + then -, as the fusion track writes it */
testOne("chr2:41919350-42245687:+:EML4,chr2:28942774-29223528:-:ALK", "EML4::ALK.1.3p");
/* strand and label are optional; without a label, the region is named by its position */
testOne("chr2:100-200", NULL);
testOne("chr2:100-200:-", NULL);
testOne("chr2:100-200:BCR", NULL);
/* a label that looks like a range is still a label */
testOne("chr2:100-200:+:3-4", NULL);
/* white space and '#' in a label would break the BED line */
testOne("chr2:100-200:+:a#b c , chr2:300-400", "two\nlines");
/* a one-base region, and a region to the end of the chromosome */
testOne("chr2:5-5,chr2:242193500-242193529", NULL);
/* rejected:  empty, past the chromosome end, start 0, end before start, unknown sequence,
 * no range, a bad strand followed by a label, digits overflowing 32 bits */
testOne("", NULL);
testOne(" , ", NULL);
testOne("chr2:242193500-242193530", NULL);
testOne("chr2:0-10", NULL);
testOne("chr2:20-10", NULL);
testOne("chrNope:1-10", NULL);
testOne("chr2", NULL);
testOne("chr2:1-10:x:label", NULL);
testOne("chr2:1-99999999999", NULL);
/* one bad region makes the whole list fail */
testOne("chr2:1-10,chrNope:1-10", NULL);
/* more than MULTI_REGION_FIELD_MAX_SEGMENTS regions */
struct dyString *dy = dyStringNew(0);
int i;
for (i = 0; i < MULTI_REGION_FIELD_MAX_SEGMENTS + 1; i++)
    dyStringPrintf(dy, "%schr2:%d-%d", (i > 0 ? "," : ""), i*10+1, i*10+5);
char *bed = multiRegionSegmentsToBed("hg38", dy->string, NULL);
printf("== %d regions\n%s\n", MULTI_REGION_FIELD_MAX_SEGMENTS + 1, bed ? "BED" : "NULL");
return 0;
}
