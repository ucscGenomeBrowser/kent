kentSrc = ../../..
include ../../../inc/common.mk

# featureBits checks that every BED and bigBed item fits on its chromosome,
# and stops with "Coordinate out of allowed range" instead of writing past the
# end of its bit array.  refs #38780
#
# Each case runs featureBits on a 1000-base chrT (-chromSize, so no database is
# needed) and records the last line of output and the exit status.  An error
# line is cut at ": item", because the item's coordinates are not the point:
# the #38773 code clamps a huge end to INT_MAX before the check, so the same
# overflow item prints a different end there.  The in-range
# cases are the positive check: they must still count bases.  overflow.bed has a
# block start plus a block size that wraps a 32-bit int; with 32-bit arithmetic
# the check passes and featureBits crashes.
#
# To test another binary:  make test featureBits=/path/to/featureBits

featureBits = ${DESTBINDIR}/featureBits
bedToBigBed = ${DESTBINDIR}/bedToBigBed
FB = ${featureBits} test -countGaps -chromSize=input/chrom.sizes

all:

test: rangeTest messageTest

# Each case is its own target, so make -j runs the cases in parallel, and every file a case
# writes is named after its test and its case, so no two cases share a file.  The test
# concatenates the per-case files in the order of its case list.  One case can be run alone,
# e.g.  make output/rangeTest.onePast

RANGE_CASES = inRange inRangeBlocks inRangeBlocksCount onePast allPast blockPast \
              blockPastCount negBlockCount overflow overflowCount \
              bbInRange bbInRangeCount bbPastEnd
range_inRange = input/inRange.bed
range_inRangeBlocks = input/inRangeBlocks.bed
range_inRangeBlocksCount = input/inRangeBlocks.bed -countBlocks
range_onePast = input/onePast.bed
range_allPast = input/allPast.bed
range_blockPast = input/blockPast.bed
range_blockPastCount = input/blockPast.bed -countBlocks
range_negBlockCount = input/negBlock.bed -countBlocks
range_overflow = input/overflow.bed
range_overflowCount = input/overflow.bed -countBlocks
range_bbInRange = output/inRange.bb
range_bbInRangeCount = output/inRange.bb -countBlocks
range_bbPastEnd = output/pastEnd.bb

rangeTest: output/inRange.bb output/pastEnd.bb
	${MAKE} -s $(RANGE_CASES:%=output/rangeTest.%)
	cat $(RANGE_CASES:%=output/rangeTest.%) > output/$@
	diff -u expected/$@ output/$@

output/rangeTest.%: FORCE | output
	${FB} $(range_$*) > $@.out 2>&1 ; echo "exit $$?" > $@.exit
	( echo "## $(range_$*)" ; tail -1 $@.out | sed "s/: item .*//" ; cat $@.exit ) > $@

# The full error line: the item's real coordinates (not clamped to INT_MAX) and its line
# number.  An empty BED file counts nothing and is not an error.
MESSAGE_CASES = overflowCount allPast empty
message_overflowCount = input/overflow.bed -countBlocks
message_allPast = input/allPast.bed
message_empty = input/empty.bed

messageTest:
	${MAKE} -s $(MESSAGE_CASES:%=output/messageTest.%)
	cat $(MESSAGE_CASES:%=output/messageTest.%) > output/$@
	diff -u expected/$@ output/$@

output/messageTest.%: FORCE | output
	${FB} $(message_$*) > $@.out 2>&1 ; echo "exit $$?" > $@.exit
	( echo "## $(message_$*)" ; tail -1 $@.out ; cat $@.exit ) > $@

output/inRange.bb: input/inRangeBlocks.bed input/bigBed.sizes | output
	${bedToBigBed} -verbose=0 input/inRangeBlocks.bed input/bigBed.sizes $@

output/pastEnd.bb: input/bigBedPastEnd.bed input/bigBed.sizes | output
	${bedToBigBed} -verbose=0 input/bigBedPastEnd.bed input/bigBed.sizes $@

output:
	${MKDIR} output

FORCE:

clean::
	rm -rf output
