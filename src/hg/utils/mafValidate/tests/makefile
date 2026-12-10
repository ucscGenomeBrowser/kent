kentSrc = ../../../..
include ../../../../inc/common.mk

mafValidate = ${DESTBINDIR}/mafValidate

all:: test

test:: goodTest badTest threadsTest gzTest pipeTest noHeaderTest versionTest emptyTest \
	sizesTest nulTest ctrlTest fifoTest bad3Test bufferTest longTest maxProblemsTest splitTest longNameTest emptySizesTest hugeNameTest \
	bigMafGoodTest bigMafBadTest bigMafThreadsTest bigMafMaxProblemsTest notBigMafTest \
	allowDuplicatesTest bigMafUncTest bigMafPiecesTest bigMafOrderTest bigMafEmptyTest \
	bigMafDamagedTest bigMafStopTest

# 25 blocks of a real multiz30way file: no output and exit status 0.
goodTest: mkout
	${mafValidate} -threads=4 input/good.maf > output/$@.out
	diff expected/$@.out output/$@.out

# One line or block for each problem.  The exit status must be 1.
badTest: mkout
	if ${mafValidate} input/bad.maf > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# The same file with more threads than blocks, so every block starts a part.  The
# output must be the same as with one thread, including the problems that need the
# block before: the order of blocks and an 'a' line with no blank line before it.
threadsTest: mkout
	if ${mafValidate} -threads=50 input/bad.maf > output/$@.out; then exit 1; fi
	diff expected/badTest.out output/$@.out

# A compressed file is read with one thread, whatever -threads says.
gzTest: mkout
	gzip -c input/bad.maf > output/bad.maf.gz
	if ${mafValidate} -threads=4 output/bad.maf.gz > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# stdin.
pipeTest: mkout
	if cat input/bad.maf | ${mafValidate} stdin > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# A first line that is not a header is still checked as an ordinary line.
noHeaderTest: mkout
	if ${mafValidate} input/noHeader.maf > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

versionTest: mkout
	if ${mafValidate} input/version.maf > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

emptyTest: mkout
	if ${mafValidate} input/empty.maf > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# -sizes with each kind of file: a chrom.sizes file, a 2bit file and a bigBed file.
# Sizes that differ and sequences that are missing are reported on s and e lines;
# canFam3 has no sizes file and is not checked.
sizesTest: mkout
	if ${mafValidate} -threads=3 -sizes=hg38=input/hg38.sizes -sizes=mm10=input/mm10.2bit \
	    -sizes=rn6=input/rn6.bb input/sizes.maf > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# NUL bytes: a line of zeros between blocks, and a NUL inside an s line.  Each is
# reported once, and the rest of that line is not checked.
nulTest: mkout
	printf '##maf version=1\na score=1\ns hg38.chr1 0 2 + 100 AC\n\n\000\000\000\na score=2\ns hg38.chr1 5 2 + 100 A\000C\n\n' \
	    > output/nul.maf
	if ${mafValidate} output/nul.maf > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# CRLF line ends, which are ignored; a header that only starts with ##maf; a score of
# nan; a comment inside a block, which is allowed; control characters in sequence names,
# printed as '?'; a q line checked against its own s line; and an 'a' line with no blank
# line before it.  The same with 50 threads.
ctrlTest: mkout
	printf '##mafia version=1\r\na score=nan\r\n# comment in a block\r\ns hg38.ch\001r1 0 2 + 100 AC\r\ns hg38.ch\001r1 0 2 + 100 AC\r\ns mm10.x\033]0;t\007y 0 3 + 100 ACG\r\nq mm10.x\033]0;t\007y 999\r\na\r\ns hg38.chr2 0 2 + 100 AC\r\n\r\n' \
	    > output/ctrl.maf
	if ${mafValidate} output/ctrl.maf > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out
	if ${mafValidate} -threads=50 output/ctrl.maf > output/$@.50.out; then exit 1; fi
	diff expected/$@.out output/$@.50.out

# A file name that is a pipe, not a regular file, is read as a stream.
fifoTest: mkout
	cat input/good.maf | ${mafValidate} -threads=4 /dev/stdin > output/$@.out
	diff expected/goodTest.out output/$@.out

# Problems bad.maf does not cover: no version in the header, a pass that is not a number,
# an i line with too few fields and one with a bad status, q lines with too few and too
# many fields, s and e lines with too few fields, and an e line with too many.  Also a
# region (r) line, which is not checked, and species names split as lib/maf.c splits
# them: mm10|chr1.x and mm10|chr2 are one species, GCA_000001405.15.chr1 and .chr2 are
# one species, and GCA_000001405.16 is another.  -sizes takes a GCA_ species too.
bad3Test: mkout
	if ${mafValidate} -sizes=GCA_000001405.15=input/gca.sizes input/bad3.maf \
	    > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# A thread that has buffered more than -maxBuffered bytes of problems waits for its
# turn and then prints directly.  The output must not change.
bufferTest: mkout
	if ${mafValidate} -threads=50 -maxBuffered=10 input/bad.maf > output/$@.out; then exit 1; fi
	diff expected/badTest.out output/$@.out

# A 5 MB s line, longer than the first read buffer, from a file and from a pipe.
longTest: mkout
	awk 'BEGIN {t = "ACGTACGTAC"; while (length(t) < 5000000) t = t t; t = substr(t, 1, 5000000); \
	    print "##maf version=1"; print "a score=0"; \
	    print "s hg38.chr1 0 5000000 + 6000000 " t; print "s mm10.chr1 0 4999999 + 6000000 " t; \
	    print ""}' > output/long.maf
	if ${mafValidate} output/long.maf > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out
	if cat output/long.maf | ${mafValidate} stdin > output/$@.pipe.out; then exit 1; fi
	sed 's/^stdin /output\/long.maf /' output/$@.pipe.out | diff expected/$@.out -

# -maxProblems prints the first N problems in file order and exits 1, with any number
# of threads.
maxProblemsTest: mkout
	head -5 expected/badTest.out > output/$@.expected
	if ${mafValidate} -maxProblems=5 input/bad.maf > output/$@.out; then exit 1; fi
	diff output/$@.expected output/$@.out
	if ${mafValidate} -maxProblems=5 -threads=50 -maxBuffered=10 input/bad.maf \
	    > output/$@.50.out; then exit 1; fi
	diff output/$@.expected output/$@.50.out

# 'a' lines that one thread does not take as 'a' lines (a CR before more text, a NUL)
# must not be where a thread's part starts.  The output must not change with threads.
splitTest: mkout
	if ${mafValidate} input/split.maf > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out
	for t in 3 7 16 64; do \
	    if ${mafValidate} -threads=$$t input/split.maf > output/$@.$$t.out; then exit 1; fi; \
	    diff expected/$@.out output/$@.$$t.out || exit 1; \
	done

# A 3000-character sequence name keeps the line number at the end of its message.  An
# i or q line after an s line with too few fields is reported once, as not following
# an s line.
longNameTest: mkout
	if ${mafValidate} input/longName.maf > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# An empty sizes file is read as listing no sequences.
emptySizesTest: mkout
	if ${mafValidate} -sizes=hg38=input/empty.sizes input/sizes.maf > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# A sequence name over 1,000,000 characters is reported, and its row is skipped.
hugeNameTest: mkout
	awk 'BEGIN {n = "x"; while (length(n) < 1000001) n = n n; n = substr(n, 1, 1000001); \
	    print "##maf version=1"; print "a"; print "s hg38.chr1 0 1 + 9 A"; \
	    print "s mm10." n " 0 1 + 9 A"; print "i mm10." n " C 0 C 0"; print ""}' > output/hugeName.maf
	if ${mafValidate} output/hugeName.maf > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# A bigMaf file made from good.maf with mafToBigMaf and bedToBigBed -itemsPerSlot=2, so
# that it has 13 data blocks.
bigMafGoodTest: mkout
	${mafValidate} input/goodBigMaf.bb > output/$@.out
	diff expected/$@.out output/$@.out

# The same with problems put into its items: a size that is wrong, an item end that is
# not the end of its first s line, a sequence size that is not the chrom size, an item
# with no ';' at the end (not a problem), an item with two 'a' lines, an item with a blank
# line in it, and a bad character.  Line numbers are those of the bigMafToMaf output.
bigMafBadTest: mkout
	if ${mafValidate} input/badBigMaf.bb > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# More threads than data blocks, and a small buffer: the same output.
bigMafThreadsTest: mkout
	if ${mafValidate} -threads=50 -maxBuffered=10 input/badBigMaf.bb > output/$@.out; then exit 1; fi
	diff expected/bigMafBadTest.out output/$@.out

bigMafMaxProblemsTest: mkout
	if ${mafValidate} -threads=7 -maxProblems=5 input/badBigMaf.bb > output/$@.out; then exit 1; fi
	head -5 expected/bigMafBadTest.out | diff - output/$@.out

# A bigBed file that is not a bigMaf file stops with a message.
notBigMafTest: mkout
	if ${mafValidate} input/rn6.bb > output/$@.out 2>&1; then exit 1; fi
	diff expected/$@.out output/$@.out

# With -allowDuplicates the rows that repeat a species are not reported.
allowDuplicatesTest: mkout
	if ${mafValidate} -allowDuplicates input/bad.maf > output/$@.out; then exit 1; fi
	grep -v "second row" expected/badTest.out | diff - output/$@.out

# The same items in a bigMaf file that is not compressed.
bigMafUncTest: mkout
	if ${mafValidate} -threads=3 input/badBigMafUnc.bb > output/$@.out; then exit 1; fi
	sed 's/badBigMafUnc/badBigMaf/' output/$@.out | diff expected/bigMafBadTest.out -

# Data blocks read 16 bytes at a time: every compressed block is read in pieces, items
# are split across pieces, and the buffer for items grows.
bigMafPiecesTest: mkout
	if ${mafValidate} -threads=3 -bigMafRead=16 input/badBigMaf.bb > output/$@.out; then exit 1; fi
	diff expected/bigMafBadTest.out output/$@.out

# chr22 items come before chr21 items in the file.  bigMafToMaf writes chr21 first, in
# name order, and the line numbers follow it.
bigMafOrderTest: mkout
	if ${mafValidate} -threads=4 input/orderBigMaf.bb > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# A bigMaf file with no items has no problems.
bigMafEmptyTest: mkout
	${mafValidate} input/emptyBigMaf.bb > output/$@.out
	diff expected/$@.out output/$@.out

# Damaged files stop with a message: a gap in the chrom ids, and a data block that does
# not fit in the file.
bigMafDamagedTest: mkout
	if ${mafValidate} input/chromIdGapBigMaf.bb > output/$@.out 2>&1; then exit 1; fi
	if ${mafValidate} input/blockSizeBigMaf.bb >> output/$@.out 2>&1; then exit 1; fi
	diff expected/$@.out output/$@.out

# The summary says the run stopped at the limit whatever the number of threads.
bigMafStopTest: mkout
	if ${mafValidate} -maxProblems=33 input/badBigMaf.bb > /dev/null 2> output/$@.out; then exit 1; fi
	if ${mafValidate} -threads=5 -maxProblems=33 input/badBigMaf.bb > /dev/null 2>> output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

mkout:
	@mkdir -p output

clean::
	rm -rf output
