kentSrc = ../../../..
include ../../../../inc/common.mk

chainValidate = ${DESTBINDIR}/chainValidate

all:: test

test:: goodTest badTest joinableTest sizesTest sizesAnyTest sizesStdinTest bad2Test sizes2Test bad3Test sizes3Test \
	pipeTest bigGoodTest bigBadTest bigArgTest bigMinusTest bigMinusBadTest \
	bigSizeTest

# A clean file: no output and exit status 0.
goodTest: mkout
	${chainValidate} input/good.chain > output/$@.out
	diff expected/$@.out output/$@.out

# One chain for each problem, including chains that could be joined on each strand,
# reported with -joinable.  The exit status must be 1.
badTest: mkout
	if ${chainValidate} -joinable input/bad.chain > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# The same file without -joinable: the chains that could be joined are not reported.
joinableTest: mkout
	if ${chainValidate} input/bad.chain > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# Sizes that differ from a chrom.sizes file, and a sequence missing from one.
sizesTest: mkout
	if ${chainValidate} -tSizes=input/t.sizes -qSizes=input/q.sizes input/good.chain \
	    > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# The same sizes as a 2bit file (target) and a bigBed file (query).
sizesAnyTest: mkout
	if ${chainValidate} -tSizes=input/t.2bit -qSizes=input/q.bb input/good.chain \
	    > output/$@.out; then exit 1; fi
	diff expected/sizesTest.out output/$@.out

# The target sizes read from stdin.
sizesStdinTest: mkout
	if ${chainValidate} -tSizes=stdin -qSizes=input/q.sizes input/good.chain \
	    < input/t.sizes > output/$@.out; then exit 1; fi
	diff expected/sizesTest.out output/$@.out

# Problems bad.chain does not cover: a line before the first header, a non-numeric
# chain ID, a bad query strand, a query end past the sequence, too many header fields,
# and a block line that is not a number.
bad2Test: mkout
	if ${chainValidate} input/bad2.chain > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# A target sequence that is missing from the sizes file.
sizes2Test: mkout
	if ${chainValidate} -tSizes=input/q.sizes input/good.chain > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# A score that is not a number, a header with 20 fields, a last block line with two fields
# (reported once), and numbers above 2147483647 (sizes, a gap, a chain ID), which other
# chain readers cannot hold.
bad3Test: mkout
	if ${chainValidate} input/bad3.chain > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# A sizes file with a sequence longer than 2147483647 bases.
sizes3Test: mkout
	if ${chainValidate} -tSizes=input/big.sizes input/good.chain > output/$@.out; then exit 1; fi
	diff expected/$@.out output/$@.out

# A chain file read from a pipe must give the same problems as the file itself.
pipeTest: mkout
	if cat input/bad.chain | ${chainValidate} -joinable /dev/stdin > output/$@.out; \
	    then exit 1; fi
	sed 's|/dev/stdin|input/bad.chain|' output/$@.out | diff expected/badTest.out -

# The bigChain test files are made from the .txt files next to them:
#   bedToBigBed -type=bed6+6 -as=bigChain.as -tab x.bigChain.txt bigChain.sizes x.bigChain.bb
#   bedToBigBed -type=bed4+1 -as=bigLink.as -tab x.bigLink.txt bigChain.sizes x.bigLink.bb
# good.* is good.chain run through hgLoadChain -noBin -test, as the bigChain docs say.
# minus.* is minus.chain done the same way.  minusBad.bigLink.txt is minus.bigLink.txt
# with the query start of the last link moved from 175 to 178.  size.bigLink.bb is built
# with bigLinkLong.sizes, where chrA is 2000.  bed12.bb and bed5.bb are plain bigBeds:
#   bedToBigBed -type=bed12 bed12.txt bigChain.sizes bed12.bb (and the same for bed5)

# A clean bigChain and link file: no output and exit status 0.
bigGoodTest: mkout
	${chainValidate} input/good.bigChain.bb input/good.bigLink.bb > output/$@.out
	diff expected/$@.out output/$@.out

# Problems only a bigChain can have: a chain with no links, a first link that is not at
# the chain start, links with no chain, links on a chromosome with no chains, two chains
# on one chromosome with the same ID, and a target size that differs from the file's
# chromosome list.  Also overlapping links, a block sum mismatch, a duplicate ID on
# another chromosome and two chains that could be one (with -joinable).
bigBadTest: mkout
	if ${chainValidate} -joinable input/bad.bigChain.bb input/bad.bigLink.bb > output/$@.out; \
	    then exit 1; fi
	diff expected/$@.out output/$@.out

# The files in the wrong order, a bigChain given without its link file, and bigBeds of
# other types with the same number of fields (bed12, bed5) must fail.
bigArgTest: mkout
	if ${chainValidate} input/good.bigLink.bb input/good.bigChain.bb 2> /dev/null; \
	    then exit 1; fi
	if ${chainValidate} input/good.bigChain.bb 2> /dev/null; then exit 1; fi
	if ${chainValidate} input/bed12.bb input/good.bigLink.bb 2> output/$@.err; then exit 1; fi
	grep -q 'is a bed12 file, a bigChain file is bed6+6' output/$@.err
	if ${chainValidate} input/good.bigChain.bb input/bed5.bb 2> output/$@.err; then exit 1; fi
	grep -q 'is a bed5 file, a bigLink file is bed4+1' output/$@.err

# A minus-strand chain with several links: clean.
bigMinusTest: mkout
	${chainValidate} input/minus.bigChain.bb input/minus.bigLink.bb > output/$@.out
	diff expected/$@.out output/$@.out

# The same chain with a link at the wrong query start.
bigMinusBadTest: mkout
	if ${chainValidate} input/minus.bigChain.bb input/minusBad.bigLink.bb > output/$@.out; \
	    then exit 1; fi
	diff expected/$@.out output/$@.out

# A link file whose chromosome is longer than in the bigChain file: the size difference is
# reported, and a link past the bigChain's end of the chromosome is still read.
bigSizeTest: mkout
	if ${chainValidate} input/size.bigChain.bb input/size.bigLink.bb > output/$@.out; \
	    then exit 1; fi
	diff expected/$@.out output/$@.out

mkout:
	@mkdir -p output

clean::
	rm -rf output
