/* quickLiftDropMafsTester - a maf block that two quickLift source ranges return is kept once.
 *
 * A lifted maf track reads its blocks one source range at a time, and a range query returns
 * every block that overlaps the range, so a block that crosses from one range into the next
 * comes back from both.  hgTracks and the hgc details page both call quickLiftDropMafsBefore
 * on what the second range returned.  Without it the details page listed the block twice.
 *
 * The blocks are made here, so there is no database and no file.  readRange stands in for the
 * range query.
 *
 * refs #39040 */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "maf.h"
#include "bbiFile.h"
#include "jksql.h"
#include "cart.h"
#include "trackDb.h"
#include "quickLift.h"

struct span
/* Where the first row of a block starts and ends. */
    {
    int start, end;
    };

static struct span spans[] = { {0, 100}, {150, 260}, {260, 300}, {300, 420}, {420, 500} };

static struct mafAli *readRange(int start, int end)
/* The blocks that overlap start-end, in order, as a range query gives them. */
{
struct mafAli *list = NULL;
int i;
for (i = 0; i < ArraySize(spans); i++)
    {
    if ((spans[i].start >= end) || (spans[i].end <= start))
        continue;
    struct mafAli *maf;
    struct mafComp *mc;
    AllocVar(maf);
    AllocVar(mc);
    mc->src = cloneString("hg38.chr1");
    mc->srcSize = 1000;
    mc->strand = '+';
    mc->start = spans[i].start;
    mc->size = spans[i].end - spans[i].start;
    maf->components = mc;
    slAddHead(&list, maf);
    }
slReverse(&list);
return list;
}

static void show(char *what, struct mafAli *list)
/* Print the blocks in a list. */
{
struct mafAli *maf;
printf("%-44s", what);
if (list == NULL)
    printf(" none");
for (maf = list; maf != NULL; maf = maf->next)
    {
    if (maf->components == NULL)
        printf(" empty");
    else
        printf(" %d-%d", maf->components->start, maf->components->start + maf->components->size);
    }
printf("\n");
}

int main(int argc, char *argv[])
{
show("range 50-200", readRange(50, 200));
show("range 250-350", readRange(250, 350));
show("range 250-350 after 50-200", quickLiftDropMafsBefore(readRange(250, 350), 200));

// a block that starts where the range before ended was not in that range
show("range 270-450", readRange(270, 450));
show("range 270-450 after one ending at 260", quickLiftDropMafsBefore(readRange(270, 450), 260));
show("range 270-450 after one ending at 261", quickLiftDropMafsBefore(readRange(270, 450), 261));

// one block under both ranges, and nothing else under the second
show("range 200-240 after one ending at 180", quickLiftDropMafsBefore(readRange(200, 240), 180));
show("no blocks", quickLiftDropMafsBefore(NULL, 200));

// a block with no rows has no start to compare, and quickLiftMafs drops it later
struct mafAli *list = readRange(250, 350), *empty;
AllocVar(empty);
slAddHead(&list, empty);
show("with an empty block, after 50-200", quickLiftDropMafsBefore(list, 200));
return 0;
}
