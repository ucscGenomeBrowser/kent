#!/usr/bin/env python3
"""Build EVA SNP tracks (native + GenArk contributed) for any EVA release.

One discovery step routes each EVA assembly of the release to one of three
buckets: native (active UCSC db), contrib (GenArk hub only), or skip. A single
per-assembly pipeline then emits the bigBed.

Native dbs get one versioned subtrack per release (evaSnpN) in the
evaSnpContainer composite, via /gbdb/<db>/bbi/evaSnpN.bb.

GenArk hubs get one unversioned track, evaSnp, in <buildDir>/contrib/evaSnp/.
Its evaSnp.bb, description.html and version.txt are symlinks into the newest
release directory that exists for that hub
(/hive/data/outside/evaN/contributedTracks/<acc>/), so a new release only
re-points the links. The stanza's dataVersion reads version.txt.

Usage:
    ./evaSnp.py --release N classify
    ./evaSnp.py --release N build all [-j N]
    ./evaSnp.py --release N build <db_or_accession>
    ./evaSnp.py --release N report
    ./evaSnp.py --release N hub
    ./evaSnp.py --release N pages
    ./evaSnp.py --release N deploy native
    ./evaSnp.py --release N deploy contrib [--dry-run]
    ./evaSnp.py --release N check
    ./evaSnp.py --release N visibility [--write]
    ./evaSnp.py --release N retire-contrib evaSnpR [--dry-run]

See ~/kent/src/hg/makeDb/doc/evaSnpN.txt for each release's recipe. Release 9
was built with evaSnp9.py, which is kept unchanged.
"""

import argparse
import bisect
import collections
import concurrent.futures
import contextlib
import datetime
import fcntl
import getpass
import glob
import grp
import gzip
import html
import json
import logging
import os
import random
import re
import shutil
import signal
import subprocess
import sys
import time

# --- Release-specific settings, filled in by setRelease() from --release ---

VERSION = None          # release number as a string, e.g. "10"
TRACK_NAME = None       # versioned name: native subtrack and bigBed file name
EVA_FTP_BASE = None
OUTPUT_BASE = None      # /hive/data/outside/evaN
CONTRIB_DIR = None      # /hive/data/outside/evaN/contributedTracks
SKIP_KEYS = None
STANDALONE_TRACKDB_TEMPLATE = None

# --- Cross-release constants ---

# GenArk carries one unversioned track. Release 8 was the first GenArk release.
GENARK_TRACK = "evaSnp"
FIRST_CONTRIB_RELEASE = 8
GENARK_GBDB_BASE = "/gbdb/genark"
GENARK_BUILD_DIRS = ("/hive/data/genomes/asmHubs/genbankBuild",
                     "/hive/data/genomes/asmHubs/refseqBuild")
GENARK_GROUP = "genecats"   # group of Hiram's build dirs; new dirs/links get it
ACC_RE = re.compile(r"^GC[AF]_\d{9}\.\d+$")
SEQ_ACC_RE = re.compile(r"^[A-Z]{1,6}_?\d+\.\d+$")    # LR605957.1, NC_006853.1

# GenArk hubs whose data up to a given release must not be deployed:
# {acc: (last excluded release, reason)}. A newer release deploys normally.
CONTRIB_EXCLUDE = {
    "GCA_000002985.3": (8, "C. elegans copy of ce11: its v8 build was never "
                           "linked on GenArk, so it never had a public EVA "
                           "track (#38882)"),
}


def contribExcluded(acc, release):
    """The reason `acc` must not get this release, or None."""
    lastRelease, reason = CONTRIB_EXCLUDE.get(acc, (0, None))
    return reason if int(release) <= lastRelease else None

GENARK_API_URL = "https://api.genome.ucsc.edu/list/genarkGenomes"
GENARK_HUB_BASE = "/hive/data/genomes/asmHubs"
GBDB_BASE = "/gbdb"

BGZIP = "/cluster/bin/tabix-0.2.6/bgzip"
# htslib's tabix, not 0.2.6: only it can write a CSI index, and where 0.2.6
# wrote a TBI index with nothing past TBI_MAX_POS without a word (barley lost
# a sixth of its variants to that), htslib stops with an error.
TABIX = "/cluster/bin/x86_64/tabix"
# The largest position a TBI index can hold; longer sequences need CSI.
TBI_MAX_POS = 1 << 29
EVASNP_AS = os.path.expanduser("~/kent/src/hg/lib/evaSnp.as")
HGDB_CONF = "/usr/local/apache/cgi-bin/hg.conf"
VAI_PL = "/cluster/bin/scripts/vai.pl"
# An hgVai binary for vai.pl to run instead of its default
# (/usr/local/apache/cgi-bin/hgVai), e.g. a build with a fix not yet installed.
HGVAI_BIN = os.environ.get("EVASNP_HGVAI", "")
# vai.pl looks for all.joiner next to the hgVai binary, and hgVai needs it for
# the ncbiRefSeq tables of a native db. Name it, so another binary still works.
ALL_JOINER = "/usr/local/apache/cgi-bin/all.joiner"
# EBI's server refuses some connections at busy times, so every request to it
# retries. --fail turns an HTTP error page into a failed command.
CURL = ("curl -sS --fail --retry 6 --retry-delay 10 --retry-connrefused "
        "--retry-all-errors")

HGVAI_CHUNK_SIZE = 5_000_000
# A run that fails is retried in pieces of these sizes, one size at a time,
# so a gene model hgVai can't handle is narrowed down to a few kb. What still
# fails is lost, and a lost region fails the build: in Release 10 a missing
# all.joiner lost 0.7% of danRer10's variants, under every annotation check.
# A build stops splitting after HGVAI_MAX_SPLITS failed runs.
HGVAI_RETRY_SIZES = (500_000, 50_000, 5_000)
HGVAI_MAX_SPLITS = 500
# Sequences shorter than HGVAI_CHUNK_SIZE are annotated together, one hgVai
# run per batch of up to this many variants (or HGVAI_BATCH_MAX_SEQS
# sequences). v9 started one hgVai per scaffold: 115,810 runs and 10 hours for
# GCF_000233375.1.
HGVAI_BATCH_VARIANTS = 200_000
HGVAI_BATCH_MAX_SEQS = 5_000
# A build whose variants got a consequence below MIN_ANNOTATED_PCT fails; below
# WARN_ANNOTATED_PCT it is flagged. In v9, 7 of 155 builds shipped with 0%
# annotation and 19 more under 90%, all reported as success.
MIN_ANNOTATED_PCT = 90.0
WARN_ANNOTATED_PCT = 99.0
# REF allele check: SNVs are sampled from the whole VCF, REF_SAMPLE_PER_CHROM
# from each chrom, and every chrom's sample is checked. Checking only the
# largest chroms missed small ones mapped to a different sequence: cattle's MT
# (EVA's CM008198.1 on the RefSeq MT NC_006853.1, 58% wrong) and marmoset's Y
# (CM021938.1 on CM021938.2, 74% wrong).
REF_SAMPLE_PER_CHROM = 20
REF_VALIDATION_MIN_RATE = 95.0
# Any chrom holding at least REF_CHROM_MIN_SHARE of the sampled SNVs must match
# at least REF_CHROM_MIN_RATE on its own. A mis-mapped chrom can hide inside a
# good overall rate (cucumber's chromosomes 1-3 went to the mitochondria).
REF_CHROM_MIN_SHARE = 0.02
REF_CHROM_MIN_RATE = 80.0
# A smaller chrom is not judged that way, but one whose sample (at least
# REF_DROP_MIN_SAMPLES SNVs) matches below REF_CHROM_MIN_RATE is most likely
# mapped to a different sequence: S. pombe's MT, EVA's X54421.1, went to the
# newer RefSeq MT of GCF_000002945.2 by name. Such chroms are removed, as long
# as together they hold at most REF_DROP_MAX_SHARE of the SNVs, and the chroms
# left in the sample hold at least REF_DROP_MIN_KEPT_SHARE: on a scaffold-level
# assembly every sampled chrom is "small" (GCA_000223505.1: the 20 largest of
# 22,308 hold 1.4%), and dropping the failures would pass a wrong build.
REF_DROP_MIN_SAMPLES = 10
REF_DROP_MAX_SHARE = 0.05
REF_DROP_MIN_KEPT_SHARE = 0.5
# EVA data placed on another version of its assembly (versionMismatch) has to
# pass stricter checks: a higher REF rate, and most variants must map.
CROSS_VERSION_MIN_REF_RATE = 99.0
CROSS_VERSION_MIN_MAPPED_PCT = 90.0
# A newer version of an assembly can move or flip segments without changing any
# chrom length; EVA's data on the older version then passes the REF check,
# because only the variants in those segments are wrong. Deer mouse
# HU_Pman_2.1.3 (GCF_003704035.1) did that in 435 regions (8 Mb) of
# HU_Pman_2.1, the assembly of EVA's data, with 0.3% of the variants there.
# For these targets the two versions are compared base by base (EVA's assembly
# from the NCBI mirror), and the variants in regions that differ are removed.
SEQUENCE_DIFF_TARGETS = {"GCF_003704035.1"}
SEQUENCE_DIFF_MERGE = 100   # differing bases this close make one region
NCBI_GENOMES_DIR = "/hive/data/outside/ncbi/genomes"
# For an exact match: a lower share of variants mapping to the assembly means
# the chrom names did not bridge. Every v9 build mapped at least 99.4%.
MIN_VARIANTS_MAPPED_PCT = 95.0
# More than this fraction of rows past the end of their chrom means the chrom
# mapping is wrong; the build fails instead of quietly dropping them.
PAST_END_MAX_FRACTION = 0.01
VERSION_MISMATCH_BUILD_THRESHOLD = 10.0    # below this -> skip
VERSION_MISMATCH_REPORT_THRESHOLD = 40.0   # >this unmapped at build -> flag in summary

# NCBI's assembly summaries, mirrored on hgwdev. All four are read: the
# current GenBank summary has no row for a replaced or suppressed GCA, so its
# RefSeq pairing is only in the historical files.
NCBI_REPORTS_DIR = "/hive/data/outside/ncbi/genomes/reports"
NCBI_SUMMARIES = ("assembly_summary_genbank.txt",
                  "assembly_summary_genbank_historical.txt",
                  "assembly_summary_refseq.txt",
                  "assembly_summary_refseq_historical.txt")

# A native db counts as an assembly in hgFixed.asmEquivalent when at least
# this fraction of the db's sequences are identical to the assembly's.
ASM_EQUIV_MIN_FRACTION = 0.95
# Active native dbs whose description page names no accession and that
# hgFixed.asmEquivalent does not cover (checked 2026-12-03).
NATIVE_EXTRA_ACCESSIONS = {
    "rheMac2": {"GCA_000002255.2"},   # Mmul_051212
    "ponAbe2": {"GCA_000001545.3"},   # P_pygmaeus_2.0.2
}
# A new build with item count below this fraction of the previous release's
# item count is treated as suspect and rejected. This catches cases where a
# native-db build silently picks a sparsely-populated EVA file when a richer
# one exists (e.g. mm10 picking GCA_000001635.4 / 20K vars instead of .6 /
# 165M vars). Only applies when the previous release built >1000 items
# for the same key, so missing/tiny prior releases don't false-fail.
PRIOR_RELEASE_MIN_RATIO = 0.5

GENE_TRACK_PRIORITY = [
    "ncbiRefSeq", "ncbiRefSeqCurated", "ensGene", "ncbiGene",
    "Tiberius", "xenoRefGene", "augustus",
]
# Tiberius: ab initio gene models from the GenArk "tiberius" contrib
# collection. Its model was trained on mammals, so it is used on mammal hubs
# only (hgcentraltest.assemblyList clade, which legacy hubs keep too).
TIBERIUS_BB = "contrib/tiberius/tiberius.bigGenePred.bb"
TIBERIUS_CLADES = {"mammals", "primates"}
# A gene track with fewer transcripts than this share of the largest one on
# the assembly is passed over. Where NCBI's annotation is mostly predicted
# models, the curated subset can be just the mitochondrial genes, and some
# hubs have an empty or nearly empty track. xenoRefGene does not count as the
# largest: its cross-species alignments are many times redundant.
GENE_TRACK_MIN_SHARE = 0.1

# Assemblies to skip outright, per release. Either the EVA data is for a
# different assembly version than what UCSC hosts (so ref alleles don't match),
# or the chrom-naming conventions don't bridge cleanly. The build would
# otherwise fail at the chrom-coverage or REF-validation gate, so this just
# moves them to the skip bucket up front for cleaner reporting.
SKIP_KEYS_BY_RELEASE = {
    "9": {
        # Native — confirmed in first v9 build pass
        "micMur1": "EVA-9 GCA_000165445.3 chrom names don't bridge to /gbdb micMur1 (GCA_000165445.1); 0% chroms map",
        "melGal1": "EVA-9 GCA_000146605.3 REF alleles match /gbdb melGal1 only 22%, well below 95% threshold",
        "melGal5": "EVA-9 GCA_000146605.3 REF alleles match /gbdb melGal5 only 19.4%, well below 95% threshold",
        # Contrib — confirmed in first v9 build pass; all chrom-naming or REF mismatches
        "GCA_002915635.3": "Axolotl: 0% chroms map (chrom-naming mismatch)",
        "GCF_000002335.3": "Red flour beetle: 0% chroms map (chrom-naming mismatch)",
        "GCF_000002775.4": "Black cottonwood: 0% chroms map (chrom-naming mismatch)",
        "GCF_000188115.4": "Tomato: 0% chroms map (chrom-naming mismatch)",
        "GCF_000372685.2": "Mexican tetra: 0% chroms map (chrom-naming mismatch)",
        "GCF_000309985.2": "Brassica rapa: REF alleles match <95% (version mismatch)",
        "GCF_000686985.2": "Brassica napus: REF alleles match <95% (version mismatch)",
        "GCF_000803125.2": "Dromedary camel: REF alleles match <95% (version mismatch)",
        "GCF_002162155.1": "REF alleles match <95% (version mismatch); flagged in v9 audit",
    },
    # Release 10 starts empty: the chrom-coverage and REF gates decide, and
    # confirmed failures are added back here as exact keys.
    "10": {},
}

# SO term -> v9 canonical varClass label. Six values; anything outside this map
# (e.g., SO:0001019 copy_number_variation, SO:0000705 tandem_repeat) falls back
# to sequence_alteration so it still passes the trackDb filterValues.varClass.
SO_TO_CLASS = {
    "SO:0001483": "SNV",
    "SO:0000159": "deletion",
    "SO:0000667": "insertion",
    "SO:0002007": "MNV",
    "SO:1000032": "indel",
    "SO:0001059": "sequence_alteration",
}
SO_FALLBACK_CLASS = "sequence_alteration"

CONSEQUENCE_RANK = {
    "transcript_ablation": 1, "splice_acceptor_variant": 2, "splice_donor_variant": 3,
    "stop_gained": 4, "frameshift_variant": 5, "stop_lost": 6, "start_lost": 7,
    "transcript_amplification": 8, "inframe_insertion": 9, "inframe_deletion": 10,
    "missense_variant": 11, "protein_altering_variant": 12, "splice_region_variant": 13,
    "incomplete_terminal_codon_variant": 14, "start_retained_variant": 15,
    "stop_retained_variant": 16, "synonymous_variant": 17, "coding_sequence_variant": 18,
    "mature_miRNA_variant": 19, "5_prime_UTR_variant": 20, "3_prime_UTR_variant": 21,
    "non_coding_transcript_exon_variant": 22, "intron_variant": 23,
    "NMD_transcript_variant": 24, "non_coding_transcript_variant": 25,
    "upstream_gene_variant": 26, "downstream_gene_variant": 27,
    "TFBS_ablation": 28, "TFBS_amplification": 29, "TF_binding_site_variant": 30,
    "regulatory_region_ablation": 31, "regulatory_region_amplification": 32,
    "feature_elongation": 33, "regulatory_region_variant": 34,
    "feature_truncation": 35, "intergenic_variant": 36,
    # Terms kent's gpFx (soTerm.c) emits that are not in VEP's list. Without
    # them a start-codon change ranked below another transcript's intron term.
    "exon_loss_variant": 1, "splice_site_variant": 3,
    "initiator_codon_variant": 7, "terminator_codon_variant": 16,
    "complex_transcript_variant": 12, "nc_transcript_variant": 25,
    "genic_upstream_transcript_variant": 26, "upstream_transcript_variant": 26,
    "genic_downstream_transcript_variant": 27,
    "downstream_transcript_variant": 27, "feature_variant": 33,
    "no_sequence_alteration": 37,
}

# 4-color scheme matching native evaSnp tracks
CONSEQUENCE_COLORS = {
    # Red — protein-altering and splice
    "exon_loss_variant": "255,0,0", "frameshift_variant": "255,0,0",
    "inframe_deletion": "255,0,0", "inframe_insertion": "255,0,0",
    "initiator_codon_variant": "255,0,0", "missense_variant": "255,0,0",
    "splice_acceptor_variant": "255,0,0", "splice_donor_variant": "255,0,0",
    "splice_region_variant": "255,0,0", "stop_gained": "255,0,0",
    "stop_lost": "255,0,0", "start_lost": "255,0,0",
    "coding_sequence_variant": "255,0,0", "transcript_ablation": "255,0,0",
    "protein_altering_variant": "255,0,0", "splice_site_variant": "255,0,0",
    "terminator_codon_variant": "255,0,0",
    "incomplete_terminal_codon_variant": "255,0,0",
    # Green — synonymous
    "synonymous_variant": "0,128,0", "stop_retained_variant": "0,128,0",
    "start_retained_variant": "0,128,0",
    # Blue — non-coding transcript / UTR
    "5_prime_UTR_variant": "0,0,255", "3_prime_UTR_variant": "0,0,255",
    "complex_transcript_variant": "0,0,255",
    "non_coding_transcript_exon_variant": "0,0,255",
    # Black — intergenic / intronic
    "upstream_gene_variant": "0,0,0", "downstream_gene_variant": "0,0,0",
    "intron_variant": "0,0,0", "intergenic_variant": "0,0,0",
    "NMD_transcript_variant": "0,0,0", "no_sequence_alteration": "0,0,0",
    "non_coding_transcript_variant": "0,0,0", "nc_transcript_variant": "0,0,0",
    "upstream_transcript_variant": "0,0,0",
    "genic_upstream_transcript_variant": "0,0,0",
    "downstream_transcript_variant": "0,0,0",
    "genic_downstream_transcript_variant": "0,0,0", "feature_variant": "0,0,0",
}
DEFAULT_COLOR = "0,0,0"

VEP_SKIP_PREFIXES = ("Content", "Error", "needMem", "vpExpand", "Location",
                     "Uploaded", "\n", "#")
# parseVep keeps this many recent rsIDs that had a single variant, to find
# the other variants of an rsID whose VEP lines another rsID splits (VCF
# order is by position, so they are close).
VEP_RECENT_RSIDS = 10_000

# Shared filterValues / filterLabel block used by both trackDb variants.
_TRACKDB_FILTER_BLOCK = """\
filterValues.varClass SNV|SNV,deletion|Deletion,insertion|Insertion,indel|Indel,MNV|MNV,sequence_alteration|Sequence alteration
filterLabel.varClass Variant class from EVA SO term
filterLabel.ucscClass Functional effect per UCSC Variant Annotation
filterValues.ucscClass downstream_gene_variant|Downstream gene variant,upstream_gene_variant|Upstream gene variant,intron_variant|Intron variant,NMD_transcript_variant|Nonsense-mediated mRNA decay (NMD) variant,5_prime_UTR_variant|5 prime UTR variant,3_prime_UTR_variant|3 prime UTR variant,missense_variant|Missense variant,synonymous_variant|Synonymous variant,non_coding_transcript_exon_variant|Non-coding transcript exon variant,no_sequence_alteration|No sequence alteration,splice_region_variant|Splice region variant,frameshift_variant|Frameshift variant,stop_gained|Stop gained,splice_acceptor_variant|Splice acceptor variant,inframe_deletion|Inframe deletion,inframe_insertion|Inframe insertion,splice_donor_variant|Splice donor variant,coding_sequence_variant|Coding sequence variant,initiator_codon_variant|Initiator codon variant,stop_lost|Stop lost,stop_retained_variant|Stop retained variant,exon_loss_variant|Exon loss variant,transcript_ablation|Transcript ablation,complex_transcript_variant|Complex transcript variant,incomplete_terminal_codon_variant|Incomplete terminal codon variant,intergenic_variant|Intergenic variant
filterType.ucscClass multipleListOnlyOr
filterValues.itemRgb 255,,0,,0|Protein-altering and splice variants,0,,128,,0|Synonymous variants,0,,0,,255|Non-coding transcripts or UTR variants,0,,0,,0|Intergenic and intronic variants
filterLabel.itemRgb General variant types by color grouping
maxWindowCoverage 250000
maxItems 1000000
"""

_MOUSEOVER = ("mouseOver <b>Ref/Alt allele(s)</b>: $ref>$alt<br> <b>Consequence</b>: "
              "$ucscClass<br> <b>AA change</b>: $aaChange\n")


def setRelease(release):
    """Point every release-specific setting at EVA release `release`."""
    global VERSION, TRACK_NAME, EVA_FTP_BASE, OUTPUT_BASE, CONTRIB_DIR
    global SKIP_KEYS, STANDALONE_TRACKDB_TEMPLATE
    VERSION = str(int(release))
    TRACK_NAME = f"evaSnp{VERSION}"
    EVA_FTP_BASE = (f"https://ftp.ebi.ac.uk/pub/databases/eva/rs_releases/"
                    f"release_{VERSION}/by_assembly/")
    OUTPUT_BASE = f"/hive/data/outside/eva{VERSION}"
    CONTRIB_DIR = contribReleaseRoot(VERSION)
    SKIP_KEYS = SKIP_KEYS_BY_RELEASE.get(VERSION, {})
    # Per-assembly trackDb.txt for the standalone QA hub. Paths are relative to
    # the per-assembly directory under contributedTracks/<acc>/.
    STANDALONE_TRACKDB_TEMPLATE = (
        f"track {TRACK_NAME}\n"
        f"shortLabel EVA SNP Release {VERSION}\n"
        f"longLabel Short Genetic Variants from European Variation Archive "
        f"Release {VERSION}\n"
        f"type bigBed 9 +\n"
        f"visibility dense\n"
        f"itemRgb on\n"
        f"bigDataUrl {TRACK_NAME}.bb\n"
        f"url https://www.ebi.ac.uk/eva/?variant&accessionID=$$\n"
        f"searchIndex name\n"
        f"{_MOUSEOVER}"
        f"{_TRACKDB_FILTER_BLOCK}"
        f"html description\n"
    )


def contribReleaseRoot(release):
    """Directory holding one subdirectory per GenArk accession for a release.
    The same layout for every release since 8."""
    return f"/hive/data/outside/eva{release}/contributedTracks"


def contribReleaseDir(release, acc):
    return os.path.join(contribReleaseRoot(release), acc)


def contribReleaseBb(release, acc):
    return os.path.join(contribReleaseDir(release, acc), f"evaSnp{release}.bb")


def versionText(release):
    """Contents of version.txt, shown as the track's Version on GenArk."""
    return f"EVA Release {release}\n"


def genarkPath(acc):
    """GCA_000002325.2 -> GCA/000/002/325/GCA_000002325.2, the layout under
    /gbdb/genark and /hive/data/genomes/asmHubs."""
    return f"{acc[0:3]}/{acc[4:7]}/{acc[7:10]}/{acc[10:13]}/{acc}"


def pickGeneTrack(counts):
    """The gene track to annotate with. `counts` maps each usable track, in
    priority order, to its transcript count (None when unknown). The first
    track with at least GENE_TRACK_MIN_SHARE of the largest count wins; if
    none has, the first one with any transcripts."""
    known = [n for t, n in counts.items() if n is not None and t != "xenoRefGene"]
    floor = GENE_TRACK_MIN_SHARE * max(known) if known else 0
    for t, n in counts.items():
        if n is None or (n > 0 and n >= floor):
            return t
    return next((t for t, n in counts.items() if n), None)


def renderGenArkTrackDb(acc):
    """The evaSnp stanza for one GenArk hub. The only per-hub line is
    dataVersion: hub tracks may read a version file only by an absolute /gbdb
    path (hui.c checkDataVersion), and $D cannot build the split-up GenArk
    path. It names the hub's own version.txt, so it never changes between
    releases."""
    contrib = f"contrib/{GENARK_TRACK}"
    return (
        f"track {GENARK_TRACK}\n"
        f"shortLabel EVA SNP\n"
        f"longLabel Short Genetic Variants from European Variation Archive\n"
        f"type bigBed 9 +\n"
        f"visibility dense\n"
        f"group varRep\n"
        f"itemRgb on\n"
        f"bigDataUrl {contrib}/{GENARK_TRACK}.bb\n"
        f"dataVersion {GENARK_GBDB_BASE}/{genarkPath(acc)}/{contrib}/version.txt\n"
        f"url https://www.ebi.ac.uk/eva/?variant&accessionID=$$\n"
        f"searchIndex name\n"
        f"{_MOUSEOVER}"
        f"{_TRACKDB_FILTER_BLOCK}"
        f"html {contrib}/description\n"
    )


log = logging.getLogger("evaSnp")


class CandidateRejected(RuntimeError):
    """This EVA candidate does not fit the target: REF check, chrom or
    variant coverage, or an item count far below the previous release.
    processOne moves on to the next candidate."""


class RefValidationError(CandidateRejected):
    """Raised by checkRefSample when the sampled REF alleles do not match."""


# --- Subprocess wrapper ---

def runCmd(cmd, timeout=600, allowedExitCodes=None, env=None):
    """Run a shell command with bash -o pipefail, so a failure anywhere in a
    pipeline fails the command. Raises RuntimeError on an unexpected exit
    code, and on a timeout, after killing the whole process group (a plain
    subprocess timeout kills only the shell and leaves zcat/sort running).
    """
    if allowedExitCodes is None:
        allowedExitCodes = {0}
    env = dict(env if env is not None else os.environ)
    env.setdefault("TMPDIR", buildTmpDir())
    log.debug("CMD: %s", cmd)
    proc = subprocess.Popen(
        ["bash", "-o", "pipefail", "-c", cmd], stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, text=True, env=env, start_new_session=True,
    )
    try:
        stdout, stderr = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        os.killpg(proc.pid, signal.SIGKILL)
        proc.communicate()
        raise RuntimeError(f"Command timed out after {timeout}s: {cmd}")
    if proc.returncode not in allowedExitCodes:
        raise RuntimeError(
            f"Command failed (exit {proc.returncode}): {cmd}\n"
            f"STDERR: {stderr[:2000]}"
        )
    return stdout, stderr, proc.returncode


def buildTmpDir():
    """Temp dir for sort and the other tools. On hgwdev /tmp is on the 100 GB
    root filesystem; a few 30 GB sorts would fill it for everyone."""
    path = f"/data/tmp/evaSnp-{getpass.getuser()}"
    os.makedirs(path, exist_ok=True)
    return path


@contextlib.contextmanager
def fileLock(path, wait=True):
    """Hold an exclusive flock on `path` for the with-block. With wait=False,
    raise RuntimeError at once if someone else holds it."""
    with open(path, "a") as fh:
        try:
            fcntl.flock(fh, fcntl.LOCK_EX | (0 if wait else fcntl.LOCK_NB))
        except BlockingIOError:
            raise RuntimeError(f"{path} is locked by another evaSnp.py run")
        try:
            yield
        finally:
            fcntl.flock(fh, fcntl.LOCK_UN)


_EBI_HTTP_ONLY = False


def curlGet(url, extra="", timeout=600):
    """Fetch a URL with CURL's retries. EBI's HTTPS port sometimes refuses
    every connection for minutes while plain HTTP works (Dec 2026), so an
    ftp.ebi.ac.uk HTTPS failure is retried over HTTP. EVA downloads are
    md5-checked either way. Returns runCmd's (stdout, stderr, rc)."""
    global _EBI_HTTP_ONLY
    ebiHttps = url.startswith("https://ftp.ebi.ac.uk/")
    httpUrl = "http://" + url[len("https://"):] if ebiHttps else url
    if ebiHttps and _EBI_HTTP_ONLY:
        return runCmd(f"{CURL} {extra} {sh(httpUrl)}", timeout=timeout)
    try:
        return runCmd(f"{CURL} {extra} {sh(url)}", timeout=timeout)
    except RuntimeError:
        if not ebiHttps:
            raise
        # Each HTTPS attempt costs a minute of retries, so once it fails this
        # process goes straight to HTTP.
        _EBI_HTTP_ONLY = True
        log.warning("  HTTPS failed for %s; using HTTP for EBI from now on", url)
        return runCmd(f"{CURL} {extra} {sh(httpUrl)}", timeout=timeout)


def hgsqlRows(db, query):
    """Run `hgsql -N` (no header) and return one list-of-strings per row."""
    stdout, _, _ = runCmd(f"hgsql -N -e {sh(query)} {db}", timeout=120)
    rows = []
    for line in stdout.splitlines():
        rows.append(line.split("\t"))
    return rows


def sh(s):
    """Quote a string for safe shell interpolation."""
    return "'" + s.replace("'", "'\\''") + "'"


# --- GenArk hub paths ---

def getGenArkHubPath(accession):
    """Filesystem path for a GenArk assembly hub.

    Returns the canonical short path (no buildType, no suffix), which is a
    symlink to the actual build dir and is where hub files are read from at
    runtime. mkLinks.sh injects symlinks into the build dir separately
    (refseqBuild/genbankBuild with the suffixed dir name), via its own glob.
    """
    prefix = accession[:3]
    digits = accession.split("_")[1].split(".")[0].zfill(9)
    d1, d2, d3 = digits[0:3], digits[3:6], digits[6:9]
    return os.path.join(GENARK_HUB_BASE, prefix, d1, d2, d3, accession)


# --- AssemblyTarget: kind-agnostic per-assembly inputs ---

class AssemblyTarget:
    """Per-assembly inputs resolved once. Pipeline stages read from this.

    kind          'native' or 'contrib'
    evaGca        EVA-side accession (e.g. GCA_000146045.2)
    key           native db (e.g. sacCer3) or GenArk accession (e.g. GCF_xxx)
    hgVaiDb       db argument for vai.pl (native db or accession)
    workDir       per-assembly build directory
    versionMismatch  True if EVA and assembly versions differ
    """
    def __init__(self, kind, evaGca, key, versionMismatch=False, genarkAcc=None):
        if kind not in ("native", "contrib"):
            raise ValueError(f"bad kind: {kind}")
        self.kind = kind
        self.evaGca = evaGca
        self.key = key
        self.hgVaiDb = key
        self.versionMismatch = versionMismatch
        self.ambiguousAliases = set()   # set by loadChromMap()
        self.genarkAcc = genarkAcc  # for native, the GCA/GCF that matched; for contrib, same as key

        if kind == "native":
            self.workDir = os.path.join(OUTPUT_BASE, key)
            self.twoBit = os.path.join(GBDB_BASE, key, f"{key}.2bit")
            self._hub = None
        else:
            self.workDir = os.path.join(CONTRIB_DIR, key)
            self._hub = getGenArkHubPath(key)
            self.twoBit = os.path.join(self._hub, f"{key}.2bit")

    def __repr__(self):
        return f"<AssemblyTarget {self.kind} {self.key} <- {self.evaGca}>"

    def loadChromMap(self):
        """EVA-style name -> primary chrom name.

        Also sets self.ambiguousAliases: aliases that name more than one
        sequence of this assembly. Cucumber's chromAlias gives "1", "2" and
        "3" both to nuclear chromosomes and to its three mitochondrial
        sequences, and EVA uses 1-7 for the nuclear ones. Such an alias is
        left out of the map; the VCF's ##contig accession can still map it
        (enrichChromMapFromVcfContigs).
        """
        if self.kind == "native":
            pairs, primaries = self._nativeAliasPairs()
        else:
            pairs, primaries = self._contribAliasPairs()
        targets = collections.defaultdict(set)
        for alias, chrom in pairs:
            targets[alias].add(chrom)
        chromMap = {alias: next(iter(chroms))
                    for alias, chroms in targets.items() if len(chroms) == 1}
        self.ambiguousAliases = {alias for alias, chroms in targets.items()
                                 if len(chroms) > 1 and alias not in primaries}
        # A primary sequence name always means itself.
        for chrom in primaries:
            chromMap[chrom] = chrom
        if self.ambiguousAliases:
            log.warning("  %d chromAlias names point to more than one sequence "
                        "and are not used unless the VCF's ##contig accession "
                        "settles them: %s", len(self.ambiguousAliases),
                        ", ".join(sorted(self.ambiguousAliases)[:10]))
        if not chromMap:
            raise RuntimeError(f"empty chromAlias/chromInfo for {self.key}")
        return chromMap

    def _nativeAliasPairs(self):
        """(alias, chrom) pairs from the native chromAlias table, plus a
        "chr"-less name for every chrom so that legacy dbs whose chromAlias
        lacks bare names (bosTau7 has only RefSeq names) still resolve EVA's
        "1"/"2"/"X"/"MT". Some old dbs (rheMac2) have no chromAlias table;
        they get the "chr"-less names only. Returns (pairs, set of primary
        chrom names)."""
        pairs = []
        if hgsqlRows(self.key, "show tables like 'chromAlias'"):
            for r in hgsqlRows(self.key, "select alias, chrom from chromAlias"):
                if len(r) >= 2 and r[0] and r[1]:
                    pairs.append((r[0], r[1]))
        primaries = set()
        for r in hgsqlRows(self.key, "select chrom from chromInfo"):
            if r and r[0]:
                primaries.add(r[0])
                if r[0].startswith("chr"):
                    pairs.append((r[0][3:], r[0]))
        return pairs, primaries

    def _contribAliasPairs(self):
        """(alias, chrom) pairs from the GenArk hub's chromAlias.txt.
        Returns (pairs, set of primary sequence names)."""
        aliasFile = os.path.join(self._hub, f"{self.key}.chromAlias.txt")
        if not os.path.exists(aliasFile):
            raise RuntimeError(f"chromAlias.txt not found: {aliasFile}")
        pairs = []
        primaries = set()
        with open(aliasFile) as f:
            for line in f:
                if line.startswith("#"):
                    continue
                fields = line.rstrip("\n").split("\t")
                if len(fields) < 2:
                    continue
                primaries.add(fields[0])
                for col in fields[1:]:
                    if col:
                        pairs.append((col, fields[0]))
        return pairs, primaries

    def loadChromSizes(self):
        sizes = {}
        if self.kind == "native":
            for r in hgsqlRows(self.key, "select chrom, size from chromInfo"):
                if len(r) >= 2:
                    sizes[r[0]] = int(r[1])
        else:
            sizesFile = os.path.join(self._hub, f"{self.key}.chrom.sizes.txt")
            if not os.path.exists(sizesFile):
                raise RuntimeError(f"chrom.sizes not found: {sizesFile}")
            with open(sizesFile) as f:
                for line in f:
                    fields = line.rstrip("\n").split("\t")
                    if len(fields) >= 2:
                        sizes[fields[0]] = int(fields[1])
        if not sizes:
            raise RuntimeError(f"empty chrom.sizes for {self.key}")
        return sizes

    def getGeneTrack(self):
        if self.kind == "native":
            # hgVai finds the gene track through trackDb, so a table without
            # a trackDb row is no use. wuhCor1 has an ncbiGene table, but its
            # track is the bigGenePred ncbiGeneBGP.
            tables = {r[0] for r in hgsqlRows(self.key, "show tables") if r}
            trackTypes = {r[0]: r[1] for r in hgsqlRows(
                self.key, "select tableName, type from trackDb") if len(r) > 1}
            # refGene and sgdGene: legacy native fallbacks not in the GenArk
            # priority list
            counts = {}
            for t in GENE_TRACK_PRIORITY + ["refGene", "sgdGene"]:
                if t in tables and t in trackTypes:
                    rows = hgsqlRows(self.key, f"select count(*) from {t}")
                    counts[t] = int(rows[0][0]) if rows and rows[0] else None
                elif trackTypes.get(t + "BGP", "").startswith("bigGenePred"):
                    counts[t + "BGP"] = None
            return pickGeneTrack(counts)
        # contrib: scan bbi/. hgVai can only use a bigGenePred gene track;
        # some hubs have a bigBed 12 one (ensGene on GCA_900108605.1), and
        # hgVai crashes on it.
        bbiPath = os.path.join(self._hub, "bbi")
        if not os.path.isdir(bbiPath):
            return None
        trackTypes, track = {}, None
        tdbPath = os.path.join(self._hub, "trackDb.txt")
        if os.path.exists(tdbPath):
            with open(tdbPath) as f:
                for line in f:
                    words = line.split(None, 1)
                    if len(words) < 2:
                        continue
                    if words[0] == "track":
                        track = words[1].strip()
                    elif words[0] == "type" and track:
                        trackTypes[track] = words[1].strip()
        counts = {}
        for t in GENE_TRACK_PRIORITY:
            if t == "Tiberius":
                bb = os.path.join(self._hub, TIBERIUS_BB)
                if os.path.exists(bb) and self.clade() in TIBERIUS_CLADES:
                    counts[t] = _bigBedItemCount(bb)
                continue
            found = sorted(glob.glob(os.path.join(bbiPath, f"*.{t}.bb")))
            if found and trackTypes.get(t) == "bigGenePred":
                counts[t] = _bigBedItemCount(found[0])
        return pickGeneTrack(counts)

    def clade(self):
        """The GenArk hub's clade (mammals, primates, birds, ...), or None."""
        rows = hgsqlRows("hgcentraltest", "select clade from assemblyList "
                         f"where name = '{self.key}'")
        return rows[0][0] if rows and rows[0] else None

    def geneBigBed(self, geneTrack):
        """The gene track's bigBed on a GenArk hub; None for a native db."""
        if self.kind == "native":
            return None
        if geneTrack == "Tiberius":
            return os.path.join(self._hub, TIBERIUS_BB)
        found = sorted(glob.glob(os.path.join(self._hub, "bbi",
                                              f"*.{geneTrack}.bb")))
        return found[0] if found else None


# --- Discovery: three buckets ---

def fetchEvaAssemblies():
    url = EVA_FTP_BASE
    log.info("Fetching EVA release %s assembly list...", VERSION)
    stdout, _, _ = curlGet(url)
    accessions = set()
    for m in re.finditer(r'href="(GCA_\d+\.\d+)/"', stdout):
        accessions.add(m.group(1))
    log.info("  %d EVA-%s assemblies", len(accessions), VERSION)
    if len(accessions) < 100:
        raise RuntimeError(f"only {len(accessions)} assemblies listed at {url}; "
                           f"EVA releases have had over 200")
    return accessions


def fetchGenArkAssemblies():
    log.info("Fetching GenArk assembly catalog...")
    stdout, _, _ = runCmd(f"{CURL} {sh(GENARK_API_URL)}", timeout=600)
    data = json.loads(stdout)
    genomes = data.get("genarkGenomes", {})
    log.info("  %d GenArk assemblies", len(genomes))
    return genomes


def ncbiPairsFile():
    """Path of a small extract (accession, organism, paired accession) of the
    four NCBI assembly summaries, kept under OUTPUT_BASE and rebuilt when a
    summary is newer than it."""
    path = os.path.join(OUTPUT_BASE, "ncbiPairs.tsv")
    sources = [os.path.join(NCBI_REPORTS_DIR, f) for f in NCBI_SUMMARIES]
    missing = [s for s in sources if not os.path.exists(s)]
    if missing:
        raise RuntimeError(f"NCBI summaries missing: {', '.join(missing)}")
    newest = max(os.path.getmtime(s) for s in sources)
    if os.path.exists(path) and os.path.getmtime(path) >= newest:
        return path
    os.makedirs(OUTPUT_BASE, exist_ok=True)
    tmp = path + ".tmp"
    log.info("Extracting GCA/GCF pairings from the NCBI summaries...")
    # Current GenBank first, so its organism name wins for an accession.
    runCmd("awk -F'\\t' 'BEGIN{OFS=\"\\t\"} !/^#/ {print $1, $8, $18}' "
           + " ".join(sh(s) for s in sources) + f" > {sh(tmp)}", timeout=3600)
    os.replace(tmp, path)
    return path


_NCBI_CACHE = None


def loadNcbiPairs():
    """Return (paired, organism). paired maps an accession to the set of
    accessions NCBI pairs it with (GCA <-> GCF), in both directions. organism
    maps an accession, and its version-less form, to NCBI's organism name."""
    global _NCBI_CACHE
    if _NCBI_CACHE is not None:
        return _NCBI_CACHE
    paired = collections.defaultdict(set)
    organism = {}
    with open(ncbiPairsFile(), errors="replace") as f:
        for line in f:
            fields = line.rstrip("\n").split("\t")
            if len(fields) < 3:
                continue
            acc, org, pair = fields[0], fields[1], fields[2]
            organism.setdefault(acc, org)
            organism.setdefault(acc.rsplit(".", 1)[0], org)
            if pair.startswith(("GCA_", "GCF_")):
                paired[acc].add(pair)
                paired[pair].add(acc)
    log.info("  NCBI GCA/GCF pairings for %d accessions", len(paired))
    _NCBI_CACHE = (paired, organism)
    return _NCBI_CACHE


def fetchActiveNativeDbs():
    """Return {db: set of GCA/GCF accessions of that db's assembly}.

    Only dbs marked active in hgcentral.dbDb that are served from their own
    tables. A row whose nibPath is 'hub:...' (rn8 and the other dbDb aliases
    of curated hubs) is a GenArk hub, and the GenArk side handles it.
    Accessions come from three places: the accessions named on the db's
    description page, hgFixed.asmEquivalent (at least ASM_EQUIV_MIN_FRACTION
    of the db's sequences identical to the assembly's), and
    NATIVE_EXTRA_ACCESSIONS.
    """
    log.info("Loading active UCSC dbs from hgcentral...")
    stdout, _, _ = runCmd(
        "hgsql -N -h genome-centdb -e "
        "\"select name from dbDb where active=1 and nibPath not like 'hub:%'\" "
        "hgcentral",
        timeout=60,
    )
    dbs = sorted(d for d in stdout.strip().split("\n") if d)
    dbSet = set(dbs)
    log.info("  %d active dbs that are not hub aliases", len(dbs))

    accPattern = re.compile(r"GC[AF]_\d+\.\d+")
    result = collections.defaultdict(set)
    for db in dbs:
        desc = os.path.join(GBDB_BASE, db, "html", "description.html")
        if not os.path.exists(desc):
            continue
        # Some description pages have non-UTF8 bytes (older legacy pages);
        # we only grep for accession patterns so replacement is harmless.
        with open(desc, errors="replace") as f:
            result[db].update(accPattern.findall(f.read()))
    fromPages = sum(1 for db in result if result[db])

    equiv = 0
    for row in hgsqlRows(
            "hgFixed",
            "select source, destination, matchCount, sourceCount "
            "from asmEquivalent where sourceAuthority='ucsc' "
            "and destinationAuthority in ('genbank','refseq')"):
        if len(row) < 4 or row[0] not in dbSet:
            continue
        m = re.match(r"(GC[AF]_\d{9}\.\d+)", row[1])
        matchCount, sourceCount = int(row[2]), int(row[3])
        if (m and sourceCount > 0
                and matchCount / sourceCount >= ASM_EQUIV_MIN_FRACTION):
            if m.group(1) not in result[row[0]]:
                equiv += 1
            result[row[0]].add(m.group(1))
    for db, accs in NATIVE_EXTRA_ACCESSIONS.items():
        if db in dbSet:
            result[db].update(accs)
    result = {db: accs for db, accs in result.items() if accs}
    log.info("  %d dbs have an accession (%d from description pages, %d "
             "accessions added from asmEquivalent, %d from the fixed table)",
             len(result), fromPages, equiv, len(NATIVE_EXTRA_ACCESSIONS))
    return result


_VCF_SIZE_CACHE = {}


def _evaVcfSize(evaGca):
    """HEAD-request the EVA VCF for `evaGca`, return Content-Length in bytes.

    Returns -1 if the URL can't be resolved or the HEAD fails — callers treat
    that as "smallest" so a successful sibling wins the tie. Cached, since
    several targets can share a candidate.
    """
    if evaGca not in _VCF_SIZE_CACHE:
        try:
            sizes = [_contentLength(u) for u in resolveEvaVcfUrls(evaGca)]
            _VCF_SIZE_CACHE[evaGca] = sum(sizes) if min(sizes) >= 0 else -1
        except RuntimeError:
            _VCF_SIZE_CACHE[evaGca] = -1
    return _VCF_SIZE_CACHE[evaGca]


def _orderEvaCandidatesBySize(key, evaGcas):
    """Return EVA accessions ordered largest-VCF-first.

    The first one is the default pick. If it fails the REF check in the
    pipeline, the next one is tried (felCat8 and galGal4 needed this in v9).
    """
    if len(evaGcas) < 2:
        return list(evaGcas)
    sized = sorted(((_evaVcfSize(g), g) for g in evaGcas),
                   key=lambda x: (-x[0], x[1]))
    log.info("  %s: ordered candidates: %s", key,
             ", ".join(f"{g}({s/1e6:.1f}MB)" for s, g in sized))
    return [g for _, g in sized]


def _accBase(acc):
    """GCA_000001635.9 -> 000001635, the number an assembly's GCA and GCF
    share."""
    return acc[4:13]


def buildMatchList():
    """Build this release's targets.

    Returns (native, contrib, skip): AssemblyTarget lists, and
    (evaGca, reason) for EVA assemblies that no target uses.

    Native dbs and GenArk hubs are matched independently, so an assembly
    that is both a native db and a GenArk hub gets both tracks. An EVA
    assembly matches the assemblies NCBI pairs with it: its GCA and the GCF
    copies, from all four NCBI summaries. A db or hub with no exactly
    matching EVA assembly falls back to EVA assemblies with the same
    accession number in another version (versionMismatch); those must pass
    stricter checks in the build (CROSS_VERSION_MIN_REF_RATE,
    CROSS_VERSION_MIN_MAPPED_PCT). Each target keeps an ordered candidate
    list, exact matches first, which the build walks when a candidate fails
    the REF check.
    """
    evaAsm = sorted(fetchEvaAssemblies())
    nativeDbs = fetchActiveNativeDbs()
    genarkSet = set(fetchGenArkAssemblies().keys())
    paired, _ = loadNcbiPairs()

    def family(acc):
        """The accession and the accessions NCBI pairs with it."""
        return {acc} | paired.get(acc, set())

    evaByBase = collections.defaultdict(list)
    for e in evaAsm:
        evaByBase[_accBase(e)].append(e)
    genarkByBase = collections.defaultdict(set)
    for h in genarkSet:
        genarkByBase[_accBase(h)].add(h)

    skippedByList = []   # (kind, key, evaGca, reason)

    def makeTarget(kind, key, exact, other):
        reason = SKIP_KEYS.get(key)
        if reason is not None:
            skippedByList.append((kind, key, (exact or other)[0], reason))
            return None
        candidates = ([(g, False) for g in _orderEvaCandidatesBySize(key, exact)]
                      + [(g, True) for g in _orderEvaCandidatesBySize(key, other)])
        t = AssemblyTarget(kind, candidates[0][0], key,
                           versionMismatch=candidates[0][1],
                           genarkAcc=key if kind == "contrib" else None)
        t.evaGcaCandidates = candidates
        return t

    nativeTargets = []
    for db in sorted(nativeDbs):
        dbFamily = set()
        for acc in nativeDbs[db]:
            dbFamily |= family(acc)
        exact = [e for e in evaAsm if e in dbFamily]
        bases = sorted({_accBase(a) for a in nativeDbs[db]})
        other = [e for b in bases for e in evaByBase.get(b, []) if e not in exact]
        if exact or other:
            t = makeTarget("native", db, exact, other)
            if t:
                nativeTargets.append(t)

    exactByHub = collections.defaultdict(list)
    for e in evaAsm:
        for h in family(e):
            if h in genarkSet:
                exactByHub[h].append(e)
    hubs = set(exactByHub)
    for e in evaAsm:
        hubs |= genarkByBase.get(_accBase(e), set())
    contribTargets = []
    for h in sorted(hubs):
        exact = sorted(exactByHub.get(h, []))
        other = [e for e in evaByBase.get(_accBase(h), []) if e not in exact]
        t = makeTarget("contrib", h, exact, other)
        if t:
            contribTargets.append(t)

    used = {g for t in nativeTargets + contribTargets
            for g, _ in t.evaGcaCandidates}
    skip = []
    for kind, key, evaGca, reason in skippedByList:
        skip.append((evaGca, f"in SKIP_KEYS ({kind} {key}): {reason}"))
    listed = {g for g, _ in skip}
    for evaGca in evaAsm:
        if evaGca not in used and evaGca not in listed:
            skip.append((evaGca, "no native db or GenArk hub with this accession"))

    mm = sum(1 for t in nativeTargets + contribTargets if t.versionMismatch)
    log.info("Discovery: %d native, %d contrib (%d from another version of "
             "their assembly), %d EVA assemblies unused (of %d EVA-%s)",
             len(nativeTargets), len(contribTargets), mm, len(skip),
             len(evaAsm), VERSION)
    return nativeTargets, contribTargets, skip


# --- EVA download ---

def _contentLength(url):
    """HEAD-request `url`, return Content-Length (or -1 on failure)."""
    try:
        stdout, _, _ = curlGet(url, extra="-IL --max-time 30")
    except RuntimeError:
        return -1
    size = -1
    for line in stdout.splitlines():
        if line.lower().startswith("content-length:"):
            try:
                size = int(line.split(":", 1)[1].strip())
            except ValueError:
                pass
    return size


def resolveEvaVcfUrls(gcaAccession):
    """URLs of the current_ids VCF in every species folder of an EVA assembly.

    Some EVA assemblies have several species folders (GCA_000003055.3 has
    bison_bison_bison, bos_indicus_x_bos_taurus and bos_taurus). Their RS IDs
    barely overlap (2,440 shared of 508,816 and 2,520,777 for pepper,
    GCA_000512255.2), so v9's habit of keeping only the largest dropped whole
    data sets, e.g. 15M tilapia and 25M rice variants. The build merges them.

    A folder without data rejects the candidate, so the build tries the next
    one: EVA emptied GCA_000001735.2 when it released Arabidopsis again on
    2026-12-10.
    """
    dirUrl = f"{EVA_FTP_BASE}{gcaAccession}/"
    stdout, _, _ = curlGet(dirUrl)
    speciesDirs = re.findall(r'href="([A-Za-z0-9_.-]+/)"\s*>', stdout)
    speciesDirs = [d for d in speciesDirs if not d.startswith("..")]
    if not speciesDirs:
        raise CandidateRejected(f"no species dirs at {dirUrl}")
    urls = []
    for species in speciesDirs:
        speciesUrl = f"{dirUrl}{species}"
        stdout, _, _ = curlGet(speciesUrl)
        vcfFiles = re.findall(r'href="([A-Za-z0-9_.-]*current_ids\.vcf\.gz)"',
                              stdout)
        if vcfFiles:
            urls.append(f"{speciesUrl}{vcfFiles[0]}")
    if not urls:
        raise CandidateRejected(
            f"no current_ids VCF in any species dir at {dirUrl}")
    return urls


def _evaMd5(url):
    """EVA's md5 for the file at `url`, from md5checksums.txt in the same
    species folder, or None if EVA lists none. Any failure to fetch the
    list other than its absence (404) raises, so a cached file is never
    reused unchecked because EBI was down."""
    folder, name = url.rsplit("/", 1)
    try:
        stdout, _, _ = curlGet(folder + "/md5checksums.txt")
    except RuntimeError as e:
        if "returned error: 404" in str(e):
            return None
        raise RuntimeError(f"could not fetch EVA's md5 list for {name}: "
                           f"{str(e)[:300]}") from e
    for line in stdout.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[1].lstrip("*").lstrip("./") == name:
            return parts[0].lower()
    return None


def _md5(path):
    stdout, _, _ = runCmd(f"md5sum {sh(path)}", timeout=7200)
    return stdout.split()[0].lower()


def vcfCacheDir(evaGca):
    """Downloads of one EVA assembly, shared by every target that uses it.
    Outside the target's work dir, so a failed build's quarantine does not
    throw the download away."""
    path = os.path.join(OUTPUT_BASE, "vcfCache", evaGca)
    os.makedirs(path, exist_ok=True)
    return path


def downloadVcf(url, cacheDir):
    """Download an EVA VCF into cacheDir and check it against EVA's md5.

    The download goes to <name>.part and is renamed only once the check
    passes, so an interrupted or truncated download is never taken for a
    finished one. A file already in place is reused only if its md5 matches.
    A lock keeps two workers from downloading the same file at once.
    """
    fileName = url.rsplit("/", 1)[-1]
    outPath = os.path.join(cacheDir, fileName)
    with fileLock(outPath + ".lock"):
        want = _evaMd5(url)
        if want is None:
            log.warning("  EVA lists no md5 for %s; the download is not "
                        "verified", fileName)
        if os.path.exists(outPath):
            if want is None or _md5(outPath) == want:
                log.info("  VCF cached: %s", fileName)
                return outPath
            log.warning("  cached %s does not match EVA's md5, downloading "
                        "again", fileName)
            os.remove(outPath)
        part = outPath + ".part"
        for attempt in range(1, 4):
            if os.path.exists(part):
                os.remove(part)
            log.info("  downloading: %s (attempt %d)", fileName, attempt)
            try:
                curlGet(url, extra=f"-o {sh(part)}", timeout=6 * 3600)
            except RuntimeError as e:
                log.warning("  download attempt %d failed: %s", attempt,
                            str(e)[:200])
                continue
            if want is not None and _md5(part) != want:
                log.warning("  md5 mismatch after attempt %d", attempt)
                continue
            os.replace(part, outPath)
            return outPath
        if os.path.exists(part):
            os.remove(part)
    raise RuntimeError(f"could not download a verified copy of {fileName}")


def mergeSpeciesVcfs(vcfPaths, evaGca, workDir):
    """Merge the per-species VCFs of one EVA assembly into one gzipped VCF.

    The header is the largest file's, with the ##contig lines of all files.
    Data lines are sorted and made unique on CHROM, POS, ID, REF and ALT;
    an RS ID listed under two species keeps one line.
    """
    if len(vcfPaths) == 1:
        return vcfPaths[0]
    outPath = os.path.join(workDir, f"merged_{evaGca}_current_ids.vcf.gz")
    with fileLock(outPath + ".lock"):
        if (os.path.exists(outPath) and os.path.getmtime(outPath)
                >= max(os.path.getmtime(p) for p in vcfPaths)):
            log.info("  merged species VCF cached: %s", os.path.basename(outPath))
            return outPath
        return _mergeSpeciesVcfs(vcfPaths, outPath, workDir)


def _mergeSpeciesVcfs(vcfPaths, outPath, workDir):
    largest = max(vcfPaths, key=os.path.getsize)
    other, contigs, colLine = [], set(), None
    for path in vcfPaths:
        with gzip.open(path, "rt") as f:
            for line in f:
                if not line.startswith("#"):
                    break
                if line.startswith("##contig"):
                    contigs.add(line)
                elif line.startswith("#CHROM"):
                    colLine = colLine or line
                elif path == largest:
                    other.append(line)
    headerPath = outPath + ".header"
    with open(headerPath, "w") as f:
        f.writelines(other)
        f.writelines(sorted(contigs))
        f.write(colLine)
    files = " ".join(sh(p) for p in vcfPaths)
    runCmd(f"(cat {sh(headerPath)}; zcat {files} | (grep -v '^#' || true)"
           f" | LC_ALL=C sort -S 4G -T {sh(buildTmpDir())} -t $'\\t'"
           f" -k1,1 -k2,2n -k3,3 -k4,4 -k5,5 -u) | gzip -1 > {sh(outPath + '.tmp')}",
           timeout=4 * 3600)
    os.replace(outPath + ".tmp", outPath)
    os.remove(headerPath)
    stdout, _, _ = runCmd(f"zcat {sh(outPath)} | (grep -v '^#' || true) | wc -l",
                          timeout=3600)
    log.info("  merged %d species VCFs into %s lines", len(vcfPaths),
             stdout.strip())
    return outPath


# --- VCF chrom conversion ---

def enrichChromMapFromVcfContigs(vcfGzPath, chromMap):
    """Extend chromMap using `##contig=<ID=X,accession=Y>` lines from the VCF.

    EVA VCFs use bare assembly chrom names like "1" or scaffold IDs like
    "scf7180017457635" that don't appear in the native UCSC chromAlias table.
    But their ##contig headers carry an `accession="..."` attribute pointing
    to the genbank/refseq name that *is* in chromAlias. Resolving the chain
    `ID -> accession -> chromMap[accession] -> native chrom` lets the
    downstream conversion proceed without per-db hacks.

    The accession says exactly which sequence EVA means, so it wins over a
    chromAlias name: an ID that chromAlias maps somewhere else is re-mapped,
    and the change is logged.

    Mutates chromMap; returns the ##contig IDs it could not map.
    """
    idPattern = re.compile(r'^##contig=<ID=([^,>]+)')
    accessionPattern = re.compile(r'[<,]accession="?([^",>]+)"?')
    added = 0
    remapped = []
    orphans = []  # ##contig IDs we couldn't bridge via accession
    with gzip.open(vcfGzPath, "rt") as f:
        for line in f:
            if not line.startswith("##"):
                break  # end of header
            if not line.startswith("##contig"):
                continue
            m = idPattern.match(line)
            if not m:
                continue
            chromId = m.group(1)
            # Red flour beetle's MT has no accession: ##contig=<ID=AJ312413.2>
            acc = accessionPattern.search(line)
            target = chromMap.get(acc.group(1)) if acc else None
            old = chromMap.get(chromId)
            if target is None:
                if old is None:
                    orphans.append(chromId)
                continue
            if old == target:
                continue
            if old is None:
                added += 1
            else:
                remapped.append(f"{chromId}: {old} -> {target}")
            chromMap[chromId] = target
    if added:
        log.info("  ##contig enrichment: added %d ID->native mappings", added)
    if remapped:
        log.warning("  ##contig accessions re-mapped %d IDs that chromAlias "
                    "sent elsewhere: %s", len(remapped), "; ".join(remapped[:10]))
    # Last, a name that differs only in case. ponAbe2's chromAlias has
    # Ensembl's "2a" and "2b", while EVA writes "2A" and "2B" with GenBank
    # accessions that chromAlias lacks. Used only when the name, case
    # ignored, points to a single chrom.
    if orphans:
        byLower = collections.defaultdict(set)
        for alias, chrom in chromMap.items():
            byLower[alias.lower()].add(chrom)
        caseMapped = []
        stillOrphans = []
        for chromId in orphans:
            hits = byLower.get(chromId.lower(), set())
            if len(hits) == 1:
                chromMap[chromId] = next(iter(hits))
                caseMapped.append(f"{chromId} -> {chromMap[chromId]}")
            else:
                stillOrphans.append(chromId)
        if caseMapped:
            log.info("  mapped %d ##contig IDs ignoring case: %s",
                     len(caseMapped), "; ".join(caseMapped[:10]))
        orphans = stillOrphans
    return orphans


def bridgeOrganelleOrphans(vcfGzPath, chromMap, orphans, organelles,
                           chromSizes, twoBitPath, workDir):
    """Map orphan ##contig IDs to the assembly's organelle sequences.

    EVA often puts organelle variants on the GenBank record of the organelle,
    an accession outside the assembly that the chromAlias tables do not have
    (KP263414.1 for sacCer3, AC024175.3 for danRer, X54252.1 for ce11, and
    for RefSeq assemblies the record their NC_ organelle was copied from,
    like AY526085.1 for cattle NC_006853.1). v8 had per-db hardcodes for
    these.

    v9 bridged the largest small orphan whatever it was: felCat8 got
    chrUn_Scaffold_147 and galGal4 got EVA chromosome 33 on chrM. Now an
    orphan is bridged to an organelle only when no VCF chrom maps to that
    organelle yet, the orphan's positions fit inside it, and at least
    REF_DROP_MIN_SAMPLES of its REF alleles (every kind of variant) are
    checked, with REF_CHROM_MIN_RATE matching. `organelles` comes
    mitochondria first, and for each one the orphans are tried from the most
    variants down, so a chloroplast record that fails on the mitochondrion
    (rice X15901.1) is still tried on the chloroplast. There is no limit on
    the orphan's share of the variants: for red flour beetle
    (GCA_000002335.3) EVA has only the MT.
    """
    if not orphans or not organelles:
        return
    orphanSet = set(orphans)
    organelleSet = set(organelles)
    counts = collections.Counter()
    maxPos = collections.Counter()
    taken = set()

    def orphanLines():
        with gzip.open(vcfGzPath, "rt") as f:
            for line in f:
                if line.startswith("#"):
                    continue
                chrom, pos, _ = line.split("\t", 2)
                if chrom in orphanSet:
                    counts[chrom] += 1
                    maxPos[chrom] = max(maxPos[chrom], int(pos))
                    yield line
                elif chromMap.get(chrom) in organelleSet:
                    taken.add(chromMap[chrom])

    samples = _sampleSnvs(orphanLines(), _vcfRef)
    used = set()
    for organelle in organelles:
        if organelle in taken:
            continue
        for candidate, n in counts.most_common():
            if (candidate in used
                    or maxPos[candidate] > chromSizes.get(organelle, 0)):
                continue
            perChrom = {organelle: samples.get(candidate, [0, []])}
            try:
                checkRefSample(perChrom, twoBitPath, chromSizes, workDir,
                               REF_CHROM_MIN_RATE, mustCheck=True,
                               minSample=REF_DROP_MIN_SAMPLES)
            except RefValidationError as e:
                log.info("  organelle bridge: %s (%d variants) is not %s: %s",
                         candidate, n, organelle, e)
                continue
            chromMap[candidate] = organelle
            used.add(candidate)
            log.info("  organelle bridge: %s (%d variants) -> %s",
                     candidate, n, organelle)
            break


NATIVE_ORGANELLE_NAMES = ("chrM", "chrMT", "chrMt", "chrPltd", "chrC", "chrCp",
                          "chrPt")
ORGANELLE_TYPES = {"Mitochondrion", "Chloroplast", "Plastid", "Apicoplast",
                   "Kinetoplast", "Cyanelle", "Chromatophore"}


def _reportName(row, isGcf, chromSizes):
    """The assembly's name for an NCBI assembly report row: its RefSeq or
    GenBank accession, or the UCSC-style name some GenArk hubs use."""
    for name in ((row["refseq"] if isGcf else row["genbank"]), row["ucsc"]):
        if name in chromSizes:
            return name
    return None


def organelleChroms(target, chromSizes, chromMap):
    """The assembly's organelle sequences, mitochondria first. A native db
    names them chrM, chrPltd and so on; on a GenArk hub NCBI's assembly
    report says which they are, and without a report the hub's chromAlias
    "chrM" or "MT" finds the mitochondrion."""
    if target.kind == "native":
        return [c for c in NATIVE_ORGANELLE_NAMES if c in chromSizes]
    isGcf = target.key.startswith("GCF_")
    found = {}
    for row in ncbiAssemblyReport(target.key):
        if row["type"] in ORGANELLE_TYPES:
            name = _reportName(row, isGcf, chromSizes)
            if name:
                found.setdefault(name, row["type"] != "Mitochondrion")
    if found:
        return sorted(found, key=lambda c: (found[c], c))
    for alias in ("chrM", "MT", "chrMT", "M"):
        if chromMap.get(alias) in chromSizes:
            return [chromMap[alias]]
    return []


def refseqOwnOrganelles(target, chromSizes):
    """A RefSeq assembly's organelle sequences that its GenBank twin does not
    have (RefSeq adds the reference record, NC_..., where GenBank has none
    or another one)."""
    if not target.key.startswith("GCF_"):
        return []
    return [name for row in ncbiAssemblyReport(target.key)
            if row["type"] in ORGANELLE_TYPES and row["refseq"] != "na"
            and (row["genbank"] == "na" or row["relation"] != "=")
            for name in [_reportName(row, True, chromSizes)] if name]


def convertAndDeduplicateVcf(vcfGzPath, chromMap, workDir):
    outPath = os.path.join(workDir, "converted.vcf")
    mapped = unmapped = dupes = total = 0
    chromsSeen = set()
    chromsUnmapped = set()
    prevLine = None
    with gzip.open(vcfGzPath, "rt") as inf, open(outPath, "w") as outf:
        for line in inf:
            if line.startswith("#"):
                outf.write(line)
                continue
            total += 1
            if line == prevLine:
                dupes += 1
                continue
            prevLine = line
            origChrom, rest = line.split("\t", 1)
            chromsSeen.add(origChrom)
            newChrom = chromMap.get(origChrom)
            if newChrom is None:
                unmapped += 1
                chromsUnmapped.add(origChrom)
                continue
            mapped += 1
            outf.write(newChrom + "\t" + rest)
    log.info("  chrom convert: %d mapped, %d unmapped, %d dupes (of %d)",
             mapped, unmapped, dupes, total)
    if mapped == 0:
        raise CandidateRejected("no variants mapped to assembly chromosomes")
    pctMapped = 100.0 * (len(chromsSeen) - len(chromsUnmapped)) / max(len(chromsSeen), 1)
    pctVariantsMapped = 100.0 * mapped / max(mapped + unmapped, 1)
    return (outPath, len(chromsSeen), len(chromsUnmapped), pctMapped,
            pctVariantsMapped)


def _sampleSnvs(lines, parse):
    """Reservoir-sample SNVs per chrom from an iterable of lines.

    `parse(line)` returns (chrom, 1-based pos, REF) for a single-base SNV, or
    None. Returns {chrom: [count, [(pos, ref), ...]]}, keeping up to
    REF_SAMPLE_PER_CHROM samples per chrom from anywhere in the file.
    """
    rng = random.Random(0)   # the same sample on every rerun
    perChrom = {}
    for line in lines:
        snv = parse(line)
        if snv is None:
            continue
        chrom, pos, ref = snv
        entry = perChrom.get(chrom)
        if entry is None:
            entry = perChrom[chrom] = [0, []]
        entry[0] += 1
        if entry[0] <= REF_SAMPLE_PER_CHROM:
            entry[1].append((pos, ref))
        else:
            j = rng.randrange(entry[0])
            if j < REF_SAMPLE_PER_CHROM:
                entry[1][j] = (pos, ref)
    return perChrom


def _vcfSnv(line):
    if line.startswith("#"):
        return None
    fields = line.split("\t", 5)
    if len(fields) < 5:
        return None
    ref, alt = fields[3], fields[4]
    if (len(ref) == 1 and len(alt) == 1
            and ref in "ACGTacgt" and alt in "ACGTacgt"):
        return fields[0], int(fields[1]), ref.upper()
    return None


def _vcfRef(line):
    """Like _vcfSnv for any kind of variant: its whole REF allele."""
    if line.startswith("#"):
        return None
    fields = line.split("\t", 5)
    if len(fields) < 5:
        return None
    ref = fields[3].upper()
    if ref and not ref.strip("ACGT"):
        return fields[0], int(fields[1]), ref
    return None


def checkRefSample(perChrom, twoBitPath, chromSizes, workDir, minRate,
                   mustCheck=False, minSample=20, evaLengths=None):
    """Compare sampled REF alleles with the assembly sequence.

    `perChrom` is from _sampleSnvs; every chrom's sample is checked. A
    position past the end of its chrom, or on a chrom the 2bit lacks, counts
    as a mismatch.
    Raises RefValidationError when the overall rate is below `minRate` or
    such a chrom matches below REF_CHROM_MIN_RATE. Returns the smaller chroms
    whose own sample fails (see REF_DROP_MIN_SAMPLES), left out of the overall
    rate, for the caller to remove. A chrom with too few SNVs to judge that
    way is removed too when `evaLengths` ({chrom: lengths of the EVA
    sequences mapped to it}) shows EVA's sequence has another length: honey
    bee GCF_003254395.2 had 3 variants from EVA's MT, CM009947.2 (16,471 bp),
    on RefSeq's NC_001566.1 (16,343 bp). With fewer than minSample variants
    there is nothing to go on: the check is skipped, or with mustCheck (a
    build from another version of the assembly, or the organelle bridge) it
    fails.
    """
    if not os.path.exists(twoBitPath):
        raise RuntimeError(f"2bit not found: {twoBitPath}")
    totalSnvs = sum(c for c, _ in perChrom.values())
    if totalSnvs < minSample:
        if mustCheck:
            raise RefValidationError(
                f"only {totalSnvs} variants to check REF alleles with")
        log.warning("  only %d SNVs — skipping ref check", totalSnvs)
        return
    chosen = [(chrom, pos, ref) for chrom, (_, samples) in perChrom.items()
              for pos, ref in samples]
    results = collections.defaultdict(lambda: [0, 0])   # chrom -> [match, n]
    bedPath = os.path.join(workDir, "refCheck.bed")
    faPath = os.path.join(workDir, "refCheck.fa")
    queries = {}
    with open(bedPath, "w") as bed:
        for i, (chrom, pos, ref) in enumerate(chosen):
            size = chromSizes.get(chrom)
            results[chrom][1] += 1
            end = pos - 1 + len(ref)
            if size is None or pos < 1 or end > size:
                continue    # counts as a mismatch
            name = f"s{i}"
            queries[name] = (chrom, ref)
            bed.write(f"{chrom}\t{pos - 1}\t{end}\t{name}\n")
    if queries:
        runCmd(f"twoBitToFa -bed={sh(bedPath)} {sh(twoBitPath)} {sh(faPath)}",
               timeout=600)
        seqs = {}
        name = None
        with open(faPath) as fa:
            for line in fa:
                line = line.strip()
                if line.startswith(">"):
                    name = line[1:]
                    seqs[name] = []
                elif name is not None:
                    seqs[name].append(line)
        for name, (chrom, ref) in queries.items():
            if "".join(seqs.get(name, ())).upper() == ref:
                results[chrom][0] += 1
    for path in (bedPath, faPath):
        if os.path.exists(path):
            os.remove(path)
    dropped = [chrom for chrom, (m, n) in sorted(results.items())
               if perChrom[chrom][0] < REF_CHROM_MIN_SHARE * totalSnvs
               and n >= REF_DROP_MIN_SAMPLES
               and 100.0 * m / n < REF_CHROM_MIN_RATE]
    otherLength = {chrom: sorted(evaLengths[chrom])
                   for chrom, (_, n) in sorted(results.items())
                   if evaLengths and n < REF_DROP_MIN_SAMPLES
                   and any(length != chromSizes.get(chrom)
                           for length in evaLengths.get(chrom, ()))}
    dropped += sorted(otherLength)
    keptSnvs = sum(perChrom[c][0] for c in results if c not in dropped)
    if (dropped and sum(perChrom[c][0] for c in dropped)
                    <= REF_DROP_MAX_SHARE * totalSnvs
            and keptSnvs >= REF_DROP_MIN_KEPT_SHARE * totalSnvs):
        for chrom in dropped:
            m, n = results.pop(chrom)
            if chrom in otherLength:
                log.warning("  ref validation: removing %s (%d SNVs, too few "
                            "to check; EVA's sequence is %s bp, the "
                            "assembly's %d bp)", chrom, perChrom[chrom][0],
                            " or ".join(str(x) for x in otherLength[chrom]),
                            chromSizes.get(chrom, 0))
            else:
                log.warning("  ref validation: removing %s (%d/%d match, %d "
                            "SNVs); likely a different sequence", chrom, m, n,
                            perChrom[chrom][0])
    else:
        dropped = []
    match = sum(m for m, _ in results.values())
    total = sum(n for _, n in results.values())
    rate = 100.0 * match / total
    log.info("  ref validation: %d/%d match (%.1f%%) over %d chroms",
             match, total, rate, len(results))
    badChroms = []
    for chrom, (m, n) in sorted(results.items()):
        if (perChrom[chrom][0] >= REF_CHROM_MIN_SHARE * totalSnvs
                and 100.0 * m / n < REF_CHROM_MIN_RATE):
            badChroms.append(f"{chrom} {m}/{n}")
    if rate < minRate or badChroms:
        raise RefValidationError(
            f"ref allele validation failed: {rate:.1f}% match overall "
            f"(threshold {minRate}%)"
            + (f"; chroms below {REF_CHROM_MIN_RATE}%: {', '.join(badChroms)}"
               if badChroms else "")
            + ". Likely a version mismatch or a wrong chrom mapping."
        )
    return dropped


def validateRefAlleles(vcfPath, twoBitPath, chromSizes, workDir,
                       minRate=REF_VALIDATION_MIN_RATE, mustCheck=False,
                       evaLengths=None):
    """REF allele check for a converted VCF; see checkRefSample. Returns the
    chroms to remove. Some EVA files hold almost no SNVs (mouse
    GCA_000001635.5: 8,307 variants, none of them SNVs); for those the whole
    REF allele of every kind of variant is checked."""
    with open(vcfPath) as f:
        perChrom = _sampleSnvs(f, _vcfSnv)
    if sum(c for c, _ in perChrom.values()) < 20:
        with open(vcfPath) as f:
            perChrom = _sampleSnvs(f, _vcfRef)
    return checkRefSample(perChrom, twoBitPath, chromSizes, workDir, minRate,
                          mustCheck=mustCheck, evaLengths=evaLengths)


def _dropChromLines(path, chroms):
    """Remove the data lines on `chroms` from a VCF or BED file, in place."""
    chroms = set(chroms)
    tmp = path + ".tmp"
    removed = 0
    with open(path) as inf, open(tmp, "w") as outf:
        for line in inf:
            if (not line.startswith("#")
                    and line.split("\t", 1)[0] in chroms):
                removed += 1
                continue
            outf.write(line)
    os.replace(tmp, path)
    log.info("  removed %d variants on %s", removed, ", ".join(sorted(chroms)))


def _ncbiAsmDir(acc):
    """The NCBI mirror's directory of assembly `acc`, or None. After NCBI
    renames an assembly the mirror keeps the old directory too
    (GCA_002263795.4 is there as ARS-UCD1.3 and as ARS-UCD2.0); the newest
    one is current."""
    d = acc[4:13]
    dirs = glob.glob(os.path.join(NCBI_GENOMES_DIR, acc[:3], d[0:3], d[3:6],
                                  d[6:9], f"{acc}_*"))
    return max(dirs, key=os.path.getmtime) if dirs else None


_ASM_REPORTS = {}


def ncbiAssemblyReport(acc):
    """The sequences of assembly `acc` from its NCBI assembly report, as dicts
    with name, type (Chromosome, Mitochondrion, ...), genbank, relation ("="
    when the GenBank and RefSeq sequences are the same), refseq, length and
    ucsc names; [] when the mirror does not have it."""
    if acc not in _ASM_REPORTS:
        rows = []
        d = _ncbiAsmDir(acc)
        paths = glob.glob(os.path.join(d, "*_assembly_report.txt")) if d else []
        if paths:
            with open(paths[0], errors="replace") as f:
                for line in f:
                    if line.startswith("#") or not line.strip():
                        continue
                    v = line.rstrip("\r\n").split("\t")
                    if len(v) < 9:
                        continue
                    rows.append({"name": v[0], "type": v[3], "genbank": v[4],
                                 "relation": v[5], "refseq": v[6],
                                 "length": int(v[8]) if v[8].isdigit() else None,
                                 "ucsc": v[9] if len(v) > 9 else "na"})
        _ASM_REPORTS[acc] = rows
    return _ASM_REPORTS[acc]


def vcfContigAccessions(vcfGzPath):
    """{##contig ID: its accession} from a VCF header. An ID without an
    accession attribute (red flour beetle's MT, AJ312413.2) stands for
    itself."""
    idPattern = re.compile(r'^##contig=<ID=([^,>]+)')
    accessionPattern = re.compile(r'[<,]accession="?([^",>]+)"?')
    contigs = {}
    with gzip.open(vcfGzPath, "rt") as f:
        for line in f:
            if not line.startswith("##"):
                break
            m = idPattern.match(line)
            if m:
                acc = accessionPattern.search(line)
                contigs[m.group(1)] = acc.group(1) if acc else m.group(1)
    return contigs


def evaExtraContigs(evaGca):
    """The sequences in EVA's downloaded VCFs (vcfCache) for `evaGca` that
    are not in that assembly, mostly the GenBank records of organelles."""
    inAssembly = {acc for r in ncbiAssemblyReport(evaGca)
                  for acc in (r["genbank"], r["refseq"]) if acc != "na"}
    if not inAssembly:
        return []   # no NCBI report to tell
    extra = set()
    for path in glob.glob(os.path.join(OUTPUT_BASE, "vcfCache", evaGca,
                                       "*.vcf.gz")):
        extra.update(acc for acc in vcfContigAccessions(path).values()
                     if acc not in inAssembly)
    return sorted(extra)


def evaLengthsByChrom(evaGca, vcfGzPath, chromMap):
    """{assembly chrom: lengths of the EVA sequences mapped to it}, for the
    EVA sequences whose length EVA's NCBI assembly report gives."""
    lengths = {}
    for r in ncbiAssemblyReport(evaGca):
        for acc in (r["genbank"], r["refseq"]):
            if acc != "na" and r["length"]:
                lengths[acc] = r["length"]
    byChrom = collections.defaultdict(set)
    for contigId, acc in vcfContigAccessions(vcfGzPath).items():
        chrom = chromMap.get(contigId)
        if chrom and acc in lengths:
            byChrom[chrom].add(lengths[acc])
    return byChrom


def changedRegions(evaGca, vcfGzPath, chromMap, chromSizes, twoBitPath):
    """Where the assembly's sequence differs from EVA's assembly `evaGca`:
    {chrom: [(start, end), ...]}, sorted runs of differing bases merged within
    SEQUENCE_DIFF_MERGE bp. EVA's sequences come from the NCBI mirror's
    genomic.fna.gz and are matched to the assembly's chroms through the VCF's
    ##contig accessions. A chrom whose length differs is one region."""
    asmDir = _ncbiAsmDir(evaGca)
    fastas = [p for p in (glob.glob(os.path.join(asmDir,
                                                 f"{evaGca}_*_genomic.fna.gz"))
                          if asmDir else [])
              if not re.search(r"_(cds|rna)_from_genomic\.fna\.gz$", p)]
    if len(fastas) != 1:
        raise RuntimeError(f"need one genomic.fna.gz for {evaGca} in the NCBI "
                           f"mirror, found {len(fastas)} in {asmDir}")
    accToChrom = {}
    for contigId, acc in vcfContigAccessions(vcfGzPath).items():
        if contigId in chromMap:
            accToChrom[contigId] = chromMap[contigId]
            accToChrom[acc] = chromMap[contigId]
    regions = {}
    compared = 0

    def compare(name, parts):
        nonlocal compared
        chrom = accToChrom[name]
        old = "".join(parts).upper()
        fa, _, _ = runCmd(f"twoBitToFa -seq={sh(chrom)} {sh(twoBitPath)} stdout")
        new = "".join(fa.split("\n")[1:]).upper()
        compared += 1
        if len(old) != len(new):
            log.warning("  %s (%s) is %d bp in %s and %d bp here; all of it "
                        "counts as changed", name, chrom, len(old), evaGca,
                        len(new))
            regions[chrom] = [(0, len(new))]
            return
        runs = []
        step = 4096
        for i in range(0, len(old), step):
            a, b = old[i:i + step], new[i:i + step]
            if a == b:
                continue
            for j, (x, y) in enumerate(zip(a, b)):
                if x != y:
                    pos = i + j
                    if runs and pos - runs[-1][1] <= SEQUENCE_DIFF_MERGE:
                        runs[-1][1] = pos + 1
                    else:
                        runs.append([pos, pos + 1])
        if runs:
            regions[chrom] = [(s, e) for s, e in runs]

    with gzip.open(fastas[0], "rt") as f:
        name, parts = None, None
        for line in f:
            if line.startswith(">"):
                if parts is not None:
                    compare(name, parts)
                name = line[1:].split()[0]
                parts = [] if name in accToChrom else None
            elif parts is not None:
                parts.append(line.strip())
        if parts is not None:
            compare(name, parts)
    log.info("  %s vs the assembly: %d of %d sequences with variants compared, "
             "%d differ in %d regions (%d bp)", evaGca, compared,
             len(set(accToChrom.values())), len(regions),
             sum(len(v) for v in regions.values()),
             sum(e - s for v in regions.values() for s, e in v))
    return regions


def dropRegionLines(path, regions):
    """Remove the VCF data lines whose REF allele overlaps one of `regions`
    (from changedRegions), in place. Returns the number removed."""
    starts = {c: [s for s, _ in v] for c, v in regions.items()}
    tmp = path + ".tmp"
    removed = 0
    with open(path) as inf, open(tmp, "w") as outf:
        for line in inf:
            if not line.startswith("#"):
                chrom, pos, _, ref = line.split("\t", 4)[:4]
                v = regions.get(chrom)
                if v:
                    s = int(pos) - 1
                    i = bisect.bisect_right(starts[chrom], s + len(ref) - 1) - 1
                    if i >= 0 and v[i][1] > s:
                        removed += 1
                        continue
            outf.write(line)
    os.replace(tmp, path)
    return removed


def sortVcf(vcfPath):
    """Sort a VCF in place, preserving any header lines.

    `grep '^#'` exits non-zero when zero header lines match, which would
    short-circuit the && chain and leave an empty sorted file. EVA VCFs
    always have headers, but we tolerate the headerless case defensively.
    """
    sortedPath = vcfPath + ".sorted"
    runCmd(
        f"(grep '^#' {sh(vcfPath)} || true) > {sh(sortedPath)}"
        f" && (grep -v '^#' {sh(vcfPath)} | LC_ALL=C sort -S 4G"
        f" -T {sh(buildTmpDir())} -k1,1 -k2,2n >> {sh(sortedPath)})",
        timeout=7200,
    )
    if os.path.getsize(sortedPath) == 0:
        os.remove(sortedPath)
        raise RuntimeError(f"sortVcf produced an empty file from {vcfPath}")
    os.replace(sortedPath, vcfPath)


def bgzipAndTabix(vcfPath, alreadySorted=False, csi=False):
    """bgzip and index vcfPath; returns the .gz path. csi is for sequences
    longer than TBI_MAX_POS. hgVai opens only <file>.tbi
    (lineFileTabixAndIndexMayOpen), and htslib takes the index type from the
    file's own header, so the CSI index is linked as .tbi too."""
    if not alreadySorted:
        sortVcf(vcfPath)
    gzPath = vcfPath + ".gz"
    for p in (gzPath, gzPath + ".tbi", gzPath + ".csi"):
        if os.path.lexists(p):
            os.remove(p)
    runCmd(f"{BGZIP} {sh(vcfPath)}", timeout=3600)
    if csi:
        runCmd(f"{TABIX} -C -p vcf {sh(gzPath)}", timeout=3600)
        os.symlink(os.path.basename(gzPath) + ".csi", gzPath + ".tbi")
    else:
        runCmd(f"{TABIX} -p vcf {sh(gzPath)}", timeout=3600)
    return gzPath


def vcfToBed(vcfGzPath, workDir):
    outPrefix = os.path.join(workDir, "evaSnp")
    runCmd(f"vcfToBed {sh(vcfGzPath)} {sh(outPrefix)} -fields=VC,SID",
           timeout=4 * 3600)
    bedPath = outPrefix + ".bed"
    if not os.path.exists(bedPath):
        raise RuntimeError(f"vcfToBed did not produce {bedPath}")
    return bedPath


# --- hgVai ---

def _hgVaiOpt():
    """vai.pl's --hgVai option when EVASNP_HGVAI names a binary, else ""."""
    return f" --hgVai={sh(HGVAI_BIN)}" if HGVAI_BIN else ""


def probeVaiResolvesNative(target, vcfGzPath, geneTrack):
    """Detect if vai.pl resolves a GenArk accession to a native UCSC db.

    For contrib targets only — a native AssemblyTarget always uses the native
    db directly, so this never applies. Returns (db_name or None).
    """
    if target.kind == "native":
        return None
    env = os.environ.copy()
    env["HGDB_CONF"] = HGDB_CONF
    stdout, _, _ = runCmd(f"{TABIX} -l {sh(vcfGzPath)}", timeout=300)
    firstChrom = (stdout.split() or ["chr1"])[0]
    cmd = (
        f"{VAI_PL}{_hgVaiOpt()} --variantLimit=1 --position={firstChrom}:0-1"
        f" --geneTrack={geneTrack}"
        f" --hgvsG=off --hgvsCN=off --hgvsP=on"
        f" {target.hgVaiDb} {sh(vcfGzPath)}"
    )
    try:
        stdout, _, _ = runCmd(cmd, timeout=300, allowedExitCodes={0, 9}, env=env)
        for line in stdout.split("\n"):
            if "Connected to UCSC database" in line:
                dbName = line.split("Connected to UCSC database")[-1].strip()
                if not dbName.startswith("hub_"):
                    log.info("  vai.pl resolves %s -> native db %s",
                             target.key, dbName)
                    return dbName
    except RuntimeError:
        pass
    return None


def reconvertVcfChromsForNativeDb(vcfGzPath, target, workDir):
    """When a contrib accession resolves to a native db (e.g. GCF mm39 -> mm39),
    re-translate VCF chroms to UCSC names so hgVai queries the right region."""
    aliasFile = os.path.join(getGenArkHubPath(target.key),
                             f"{target.key}.chromAlias.txt")
    nameToUcsc = {}
    ucscCol = None
    with open(aliasFile) as f:
        for line in f:
            if line.startswith("#"):
                cols = line.lstrip("#").strip().split("\t")
                for i, col in enumerate(cols):
                    if col.strip() == "ucsc":
                        ucscCol = i
                        break
                continue
            if ucscCol is None:
                break
            fields = line.rstrip("\n").split("\t")
            if len(fields) > ucscCol:
                ucscName = fields[ucscCol]
                if ucscName:
                    nameToUcsc[fields[0]] = ucscName
    if not nameToUcsc:
        log.warning("  no native->ucsc mapping built — leaving VCF alone")
        return vcfGzPath, {}
    newVcf = os.path.join(workDir, "converted_ucsc.vcf")
    renamed = kept = 0
    with gzip.open(vcfGzPath, "rt") as inf, open(newVcf, "w") as outf:
        for line in inf:
            if line.startswith("#"):
                outf.write(line)
                continue
            chrom, rest = line.split("\t", 1)
            mapped = nameToUcsc.get(chrom)
            if mapped:
                outf.write(mapped + "\t" + rest)
                renamed += 1
            else:
                outf.write(line)
                kept += 1
    log.info("  reconverted: %d renamed to UCSC, %d kept", renamed, kept)
    return bgzipAndTabix(newVcf), nameToUcsc


VEP_HEADER = "## ENSEMBL VARIANT EFFECT PREDICTOR"


def _runVai(vcfGzPath, hgVaiDb, geneTrack, env, region=None):
    """Run vai.pl on the whole VCF, or on `region` (chrom, start, end).
    Returns (output, error or None).

    vai.pl exits with hgVai's raw wait status, so a crash or kill shows up as
    the signal number (9 for SIGKILL), and an ordinary error exit as 0. An
    output without the VEP header is therefore a failure too.
    """
    position = (f" --position={region[0]}:{region[1]}-{region[2]}"
                if region else "")
    cmd = (
        f"{VAI_PL}{_hgVaiOpt()} --variantLimit=200000000{position}"
        f" --geneTrack={geneTrack}"
        f" --hgvsG=off --hgvsCN=off --hgvsP=on"
        f" {hgVaiDb} {sh(vcfGzPath)}"
    )
    try:
        out, err, rc = runCmd(cmd, timeout=3600,
                              allowedExitCodes=set(range(256)), env=env)
    except RuntimeError as e:
        return "", str(e)[:200]
    if rc != 0:
        firstErr = (err.strip().splitlines() or ["no stderr"])[0][:200]
        return out, f"vai.pl exit {rc}: {firstErr}"
    if not out.startswith(VEP_HEADER):
        firstErr = (err.strip().splitlines() or ["no stderr"])[0][:200]
        return out, f"no VEP header in vai.pl output ({firstErr})"
    # hgVai can errAbort after writing the header, and vai.pl still exits 0.
    # Its messages need not say "error" ("annoGrator ...: Unsorted input"),
    # and a clean run writes nothing to stderr, so any stderr is a failure.
    if err.strip():
        return out, f"vai.pl reported: {err.strip().splitlines()[0][:200]}"
    return out, None


def bigBedChroms(bbPath):
    """Names of the sequences that have items in a bigBed."""
    out, _, _ = runCmd(f"bigBedInfo -chroms {sh(bbPath)}", timeout=600)
    return {line.split()[0] for line in out.splitlines()
            if line.startswith("\t") and line.strip()}


def _vcfChromCounts(vcfGzPath):
    """[(chrom, variant count)] in file order, for a chrom-sorted VCF."""
    stdout, _, _ = runCmd(
        f"zcat {sh(vcfGzPath)} | (grep -v '^#' || true) | cut -f1 | uniq -c",
        timeout=3600)
    counts = collections.OrderedDict()
    for line in stdout.splitlines():
        n, chrom = line.split()
        counts[chrom] = counts.get(chrom, 0) + int(n)
    return list(counts.items())


def runHgVai(vcfGzPath, hgVaiDb, geneTrack, chromSizes, workDir,
             geneChroms=None):
    """Annotate the VCF with hgVai; returns the path of the VEP output.

    Sequences longer than HGVAI_CHUNK_SIZE are annotated in chunks of that
    size. Shorter ones are batched, up to HGVAI_BATCH_VARIANTS variants per
    run, through a VCF of just those sequences. A chunk or batch that fails
    is retried in smaller pieces (HGVAI_RETRY_SIZES, after one run per
    sequence for a batch); the output of a failed run is discarded. Whatever
    still fails is lost, and then the build fails, since a failure that
    splitting does not cure is usually the setup (a missing all.joiner, an
    unreadable trackDb cache) rather than the region.

    geneChroms is given when the gene track is a bigBed (a GenArk hub). A
    batch runs hgVai without a position, and there hgVai's bigBed reader
    (annoStreamBigBed.c) gives the next sequence's genes the name of the
    sequence it just left when a variant lies past that sequence's last
    gene: hgVai either stops ("Unsorted input") or annotates the variant
    with a gene from another sequence. So on a hub, sequences that have
    genes run one at a time by position, and only those without genes
    are batched.
    """
    outPath = os.path.join(workDir, "vep_all.txt")
    env = os.environ.copy()
    env["HGDB_CONF"] = HGDB_CONF
    env.setdefault("ALL_JOINER_FILE", ALL_JOINER)
    big, single, small = [], [], []
    for chrom, n in _vcfChromCounts(vcfGzPath):
        size = chromSizes.get(chrom)
        if size is None:
            log.warning("  chrom %s not in sizes — skipping hgVai", chrom)
            continue
        if size > HGVAI_CHUNK_SIZE:
            big.append((chrom, size, n))
        elif geneChroms is not None and chrom in geneChroms:
            single.append((chrom, size))
        else:
            small.append((chrom, size, n))
    if geneChroms is not None:
        log.info("  hgVai: %d large sequences, %d with genes run one at a "
                 "time, %d without genes batched", len(big), len(single),
                 len(small))
    runs = retried = 0
    lost = []
    with open(outPath, "w") as outf:

        def runRegion(chrom, start, end, pieceSizes):
            nonlocal runs, retried
            runs += 1
            out, err = _runVai(vcfGzPath, hgVaiDb, geneTrack, env,
                               (chrom, start, end))
            if err is None:
                outf.write(out)
                return
            sizes = [p for p in pieceSizes if p < end - start]
            if not sizes or retried >= HGVAI_MAX_SPLITS:
                lost.append(f"{chrom}:{start}-{end}")
                log.warning("  hgVai lost %s:%d-%d: %s", chrom, start, end, err)
                return
            retried += 1
            log.warning("  hgVai failed on %s:%d-%d (%s); retrying in %d bp "
                        "pieces", chrom, start, end, err, sizes[0])
            for pieceStart in range(start, end, sizes[0]):
                runRegion(chrom, pieceStart, min(pieceStart + sizes[0], end),
                          sizes[1:])

        for chrom, size, _ in big:
            for chunkStart in range(0, size, HGVAI_CHUNK_SIZE):
                runRegion(chrom, chunkStart,
                          min(chunkStart + HGVAI_CHUNK_SIZE, size),
                          HGVAI_RETRY_SIZES)

        for i, (chrom, size) in enumerate(single):
            if (i + 1) % 1000 == 0:
                log.info("  hgVai sequence %d/%d", i + 1, len(single))
            runRegion(chrom, 0, size, HGVAI_RETRY_SIZES)

        batch, batchVariants = [], 0
        batches = []
        for chrom, size, n in small:
            if batch and (batchVariants + n > HGVAI_BATCH_VARIANTS
                          or len(batch) >= HGVAI_BATCH_MAX_SEQS):
                batches.append(batch)
                batch, batchVariants = [], 0
            batch.append((chrom, size))
            batchVariants += n
        if batch:
            batches.append(batch)
        batchVcf = os.path.join(workDir, "vaiBatch.vcf")
        for i, batch in enumerate(batches):
            if (i + 1) % 20 == 0:
                log.info("  hgVai batch %d/%d", i + 1, len(batches))
            names = " ".join(sh(chrom) for chrom, _ in batch)
            runCmd(f"{TABIX} -h {sh(vcfGzPath)} {names} > {sh(batchVcf)}",
                   timeout=3600)
            batchGz = bgzipAndTabix(batchVcf, alreadySorted=True)
            runs += 1
            out, err = _runVai(batchGz, hgVaiDb, geneTrack, env)
            for p in (batchGz, batchGz + ".tbi"):
                if os.path.exists(p):
                    os.remove(p)
            if err is None:
                outf.write(out)
                continue
            retried += 1
            log.warning("  hgVai failed on a batch of %d sequences (%s); "
                        "retrying one sequence at a time", len(batch), err)
            for chrom, size in batch:
                runRegion(chrom, 0, size, HGVAI_RETRY_SIZES)
    log.info("  hgVai done: %d runs, %d retried, %d regions lost%s",
             runs, retried, len(lost),
             (": " + ", ".join(lost[:5])) if lost else "")
    if lost:
        raise RuntimeError(
            f"hgVai lost {len(lost)} regions ({', '.join(lost[:3])}); "
            f"see the 'hgVai lost' lines above")
    return outPath


# --- BED finalization ---

AA_THREE_LETTER = {
    "A": "Ala", "R": "Arg", "N": "Asn", "D": "Asp", "C": "Cys", "Q": "Gln",
    "E": "Glu", "G": "Gly", "H": "His", "I": "Ile", "L": "Leu", "K": "Lys",
    "M": "Met", "F": "Phe", "P": "Pro", "S": "Ser", "T": "Thr", "W": "Trp",
    "Y": "Tyr", "V": "Val", "U": "Sec", "*": "Ter",
}


def _pDotFromColumns(protPos, aminoAcids):
    """HGVS.p of a single-residue change, from hgVai's "Position in protein"
    and "Amino acid change" columns ("21", "E/K" -> "p.Glu21Lys"; "45",
    "I/I" -> "p.Ile45="). hgVai writes HGVSP only for RefSeq gene tracks, so
    without this every build on ncbiGene, ensGene, xenoRefGene or augustus
    (most GenArk hubs) had no amino acid change. Indels and frameshifts need
    the protein sequence, and start and stop losses have no fixed form
    (hgVai writes them with '?', which parseVep drops), so those return ""."""
    if not protPos.isdigit():
        return ""
    parts = aminoAcids.split("/")
    if len(parts) != 2 or not all(p in AA_THREE_LETTER for p in parts):
        return ""
    ref, alt = parts
    if ref == alt:
        return f"p.{AA_THREE_LETTER[ref]}{protPos}="
    if (ref == "M" and protPos == "1") or ref == "*":
        return ""
    return f"p.{AA_THREE_LETTER[ref]}{protPos}{AA_THREE_LETTER[alt]}"


def parseVep(vepFile):
    """Read hgVai's VEP output.

    Returns (best, multi). best maps an rsID to (rank, consequence, aaChange)
    for the most severe consequence over all its variants. multi maps an
    rsID with several variants (EVA lists each ALT of a multi-allelic site
    as its own row with the same rsID, and one rsID can sit at two
    positions) to {_hgVaiKey: (rank, consequence, aaChange)}, so each row
    can get its own variant's consequence. The key is hgVai's Location
    without the sequence name, and its Allele: the allele alone cannot tell
    two deletions apart, since hgVai writes every deletion as "-".

    One rsID's lines are usually consecutive, but another rsID can sit
    between them; the last VEP_RECENT_RSIDS rsIDs with a single variant are
    kept, so such an rsID still gets per-variant consequences.
    """
    best = {}
    multi = {}
    recent = collections.OrderedDict()
    skipped = 0
    curId, curAlleles = None, {}

    def flush():
        if curId is None:
            return
        top = min(curAlleles.values())
        old = best.get(curId)
        if old is None or top[0] < old[0]:
            best[curId] = top
        earlier = recent.pop(curId, None)
        if len(curAlleles) == 1 and earlier is None and curId not in multi:
            recent[curId] = curAlleles
            if len(recent) > VEP_RECENT_RSIDS:
                recent.popitem(last=False)
            return
        merged = multi.setdefault(curId, {})
        for alleles in (earlier or {}, curAlleles):
            for key, hit in alleles.items():
                if key not in merged or hit[0] < merged[key][0]:
                    merged[key] = hit

    with open(vepFile) as f:
        for line in f:
            if any(line.startswith(p) for p in VEP_SKIP_PREFIXES):
                skipped += 1
                continue
            fields = line.rstrip("\n").split("\t")
            if len(fields) < 14:
                skipped += 1
                continue
            rsid, consequence = fields[0], fields[6]
            allele = (fields[1].rsplit(":", 1)[-1], fields[2])
            aaChange = ""
            extra = fields[13]
            if extra != "-" and "p." in extra and "?" not in extra:
                for part in extra.split(";"):
                    if "p." in part:
                        pDot = part.split("p.", 1)[1]
                        if pDot:
                            aaChange = "p." + pDot
                            break
            elif "p." not in extra:
                aaChange = _pDotFromColumns(fields[9], fields[10])
            hit = (CONSEQUENCE_RANK.get(consequence, 99), consequence, aaChange)
            if rsid != curId:
                flush()
                curId, curAlleles = rsid, {}
            old = curAlleles.get(allele)
            if old is None or hit[0] < old[0]:
                curAlleles[allele] = hit
    flush()
    if skipped:
        log.debug("  VEP: skipped %d noise/header lines", skipped)
    log.info("  VEP: %d unique rsIDs annotated, %d with several variants",
             len(best), len(multi))
    return best, multi


def _isNt(seq):
    return bool(seq) and not seq.strip("ACGTNacgtn")


def _hgVaiKey(ref, alt, pos):
    """(Location without the sequence name, Allele) the way hgVai writes the
    VCF record with 1-based POS pos, REF ref and one ALT alt.
    annoStreamVcf.c trims a first base all alleles share
    (vcfRecordTrimIndelLeftBase), then last bases they share
    (vcfRecordTrimAllelesRight); an empty allele is "-". annoFormatVep.c
    shortens a long allele (limitLength: 24 bases, "...", 24 bases and the
    length)."""
    if ref != alt and _isNt(ref) and _isNt(alt) and ref[0] == alt[0]:
        ref, alt, pos = ref[1:] or "-", alt[1:] or "-", pos + 1
    if ref != alt and ref != "-" and alt != "-" and _isNt(ref) and _isNt(alt):
        while ref and alt and ref[-1] == alt[-1]:
            ref, alt = ref[:-1], alt[:-1]
        ref, alt = ref or "-", alt or "-"
    refLen = 0 if ref == "-" else len(ref)
    if refLen == 0:
        location = f"{pos - 1}-{pos}"
    elif refLen == 1:
        location = str(pos)
    else:
        location = f"{pos}-{pos + refLen - 1}"
    note = f"({len(alt)} nt)"
    if len(alt) > 2 * 24 + 3 + len(note):
        alt = alt[:24] + "..." + alt[-24:] + note
    return location, alt


def buildFinalBed(bedFile, vepData, vepMulti, workDir):
    outPath = os.path.join(workDir, "evaSnp_final.bed")
    annotated = total = unmatched = 0
    with open(bedFile) as inf, open(outPath, "w") as outf:
        for line in inf:
            if line.startswith("#"):
                continue
            fields = line.rstrip("\n").split("\t")
            if len(fields) < 14:
                continue
            chrom = fields[0]
            start, end = fields[1], fields[2]
            rsid = fields[3]
            ref, alt = fields[9], fields[10]
            vcSo = fields[12]
            sid = fields[13]
            varClass = SO_TO_CLASS.get(vcSo, SO_FALLBACK_CLASS)
            ucscClass = aaChange = ""
            color = DEFAULT_COLOR
            # An rsID with several variants gets this row's own consequence,
            # or none: the most severe one may belong to another variant.
            # vcfToBed's end is POS-1 plus the REF length.
            if rsid in vepMulti:
                pos = (int(end) - len(ref) + 1 if _isNt(ref)
                       else int(start) + 1)
                hit = vepMulti[rsid].get(_hgVaiKey(ref, alt, pos))
                if hit is None:
                    unmatched += 1
            else:
                hit = vepData.get(rsid)
            if hit is not None:
                _, ucscClass, aaChange = hit
                color = CONSEQUENCE_COLORS.get(ucscClass, DEFAULT_COLOR)
                annotated += 1
            total += 1
            outf.write(
                f"{chrom}\t{start}\t{end}\t{rsid}\t0\t.\t{start}\t{end}\t{color}"
                f"\t{ref}\t{alt}\t{varClass}\t{sid}\t{ucscClass}\t{aaChange}\n"
            )
    pct = 100.0 * annotated / total if total > 0 else 0
    if unmatched:
        log.warning("  %d rows of rsIDs with several variants matched no "
                    "hgVai line, left without a consequence", unmatched)
    log.info("  final BED: %d total, %d annotated (%.1f%%)",
             total, annotated, pct)
    return outPath, total, annotated


def validateFinalBed(finalBed, chromSizes):
    """Drop rows on unknown chroms or past the chrom end, and fail the build
    when there are more than PAST_END_MAX_FRACTION of them: then the chrom
    mapping is wrong, as with cucumber in v9."""
    filteredPath = finalBed + ".filtered"
    removedChrom = 0
    removedCoordByChrom = {}
    kept = 0
    with open(finalBed) as inf, open(filteredPath, "w") as outf:
        for line in inf:
            fields = line.split("\t", 3)
            chromSize = chromSizes.get(fields[0])
            if chromSize is None:
                removedChrom += 1
                continue
            endPos = int(fields[2])
            if endPos > chromSize:
                e = removedCoordByChrom.get(fields[0], (0, 0, chromSize))
                removedCoordByChrom[fields[0]] = (e[0] + 1, max(e[1], endPos),
                                                  chromSize)
                continue
            outf.write(line)
            kept += 1
    removedCoord = sum(v[0] for v in removedCoordByChrom.values())
    total = kept + removedChrom + removedCoord
    if removedChrom + removedCoord > PAST_END_MAX_FRACTION * total:
        os.remove(filteredPath)
        raise CandidateRejected(
            f"{removedChrom} rows on unknown chroms and {removedCoord} past "
            f"the chrom end, of {total}: more than "
            f"{100.0 * PAST_END_MAX_FRACTION:.0f}%, so the chrom mapping is "
            f"probably wrong (per chrom: "
            + ", ".join(f"{c} {v[0]}" for c, v in sorted(
                removedCoordByChrom.items(), key=lambda x: -x[1][0])[:5])
            + ")")
    if removedChrom:
        log.warning("  removed %d lines with unknown chroms", removedChrom)
    if removedCoord:
        log.warning("  removed %d lines past chrom end:", removedCoord)
        for chrom, (cnt, maxEnd, size) in sorted(
                removedCoordByChrom.items(), key=lambda x: -x[1][0]):
            log.warning("    %s: %d variants, chromSize=%d, maxEnd=%d",
                        chrom, cnt, size, maxEnd)
    os.replace(filteredPath, finalBed)
    log.info("  validated: %d BED lines kept", kept)
    return finalBed


def _bigBedCounts(bbPath):
    """(itemCount, chromCount) from bigBedInfo, or (None, None)."""
    try:
        stdout, _, _ = runCmd(f"bigBedInfo {sh(bbPath)}", timeout=120)
    except RuntimeError:
        return None, None
    items = chroms = None
    for line in stdout.splitlines():
        if line.startswith("itemCount:"):
            items = int(line.split(":", 1)[1].strip().replace(",", ""))
        elif line.startswith("chromCount:"):
            chroms = int(line.split(":", 1)[1].strip().replace(",", ""))
    return items, chroms


def _exampleRange(bbPath):
    """(chrom, start, end) for the Data Access examples on a GenArk page: the
    100,000-base window of the longest sequence that holds its first variant,
    cut at the sequence end (bigBedToBed refuses an end past it). So the
    example returns rows as printed."""
    try:
        stdout, _, _ = runCmd(f"bigBedInfo -chroms {sh(bbPath)}", timeout=120)
    except RuntimeError:
        return None, None, None
    chrom, size = None, 0
    for line in stdout.splitlines():
        words = line.split()
        if (line.startswith("\t") and len(words) == 3
                and words[2].isdigit() and int(words[2]) > size):
            chrom, size = words[0], int(words[2])
    if chrom is None:
        return None, None, None
    # only the first row is needed: read it and stop bigBedToBed
    proc = subprocess.Popen(["bigBedToBed", f"-chrom={chrom}", bbPath, "stdout"],
                            stdout=subprocess.PIPE, text=True)
    line = proc.stdout.readline()
    proc.kill()
    proc.wait()
    first = int(line.split("\t")[1]) if line.strip() else 0
    start = first // 100000 * 100000
    return chrom, start, min(start + 100000, size)


def _bigBedItemCount(bbPath):
    """Return the itemCount from `bigBedInfo` output, or None on failure."""
    return _bigBedCounts(bbPath)[0]


def validateAgainstPriorRelease(target, bbFile):
    """Reject a build whose item count is well below the previous release's.

    Belt-and-braces against EVA-version selection accidents on multi-version
    native dbs. If the previous release for this key built substantially more
    items, the new build almost certainly picked the wrong EVA VCF, so this
    raises CandidateRejected and processOne tries the next candidate.
    """
    priorPath, priorRelease = _priorReleaseBb(target)
    if priorPath is None:
        log.info("  prior-release check: no earlier release — skipping")
        return
    priorCount = _bigBedItemCount(priorPath)
    currentCount = _bigBedItemCount(bbFile)
    if priorCount is None or currentCount is None:
        raise RuntimeError(f"prior-release check: could not read item counts "
                           f"of {priorPath} or {bbFile}")
    if priorCount < 1000:
        log.info("  prior-release check: prior had only %d items — skipping",
                 priorCount)
        return
    ratio = currentCount / priorCount
    log.info("  prior-release check: this=%d, evaSnp%s=%d (%.1f%%)",
             currentCount, priorRelease, priorCount, 100.0 * ratio)
    if ratio < PRIOR_RELEASE_MIN_RATIO:
        os.remove(bbFile)
        raise CandidateRejected(
            f"item-count regression vs evaSnp{priorRelease}: this build has "
            f"{currentCount:,} items, previous release had {priorCount:,} "
            f"({100.0 * ratio:.1f}%, threshold "
            f"{100.0 * PRIOR_RELEASE_MIN_RATIO:.0f}%). Almost certainly the "
            f"wrong EVA VCF."
        )


def createBigBed(finalBed, target, chromSizes, workDir):
    """Sort the BED and write the bigBed under a temporary name; see
    finishBigBed."""
    sizesFile = os.path.join(workDir, "chrom.sizes")
    with open(sizesFile, "w") as f:
        for chrom, size in chromSizes.items():
            f.write(f"{chrom}\t{size}\n")
    sortedBed = os.path.join(workDir, "evaSnp_sorted.bed")
    bbTmp = os.path.join(workDir, f"{TRACK_NAME}.bb.tmp")
    runCmd(f"bedSort {sh(finalBed)} {sh(sortedBed)}", timeout=4 * 3600)
    runCmd(
        f"bedToBigBed -tab -as={sh(EVASNP_AS)} -type=bed9+6"
        f" -extraIndex=name {sh(sortedBed)} {sh(sizesFile)} {sh(bbTmp)}",
        timeout=4 * 3600,
    )
    if not os.path.exists(bbTmp):
        raise RuntimeError(f"bedToBigBed did not produce {bbTmp}")
    return bbTmp


def finishBigBed(target, bbTmp):
    """Check a new bigBed and move it to its final name. Only a complete,
    checked file ever has the final name: later runs, `pages` and the deploy
    steps take its existence to mean the build is done."""
    items, chroms = _bigBedCounts(bbTmp)
    if not items:
        raise RuntimeError(f"{bbTmp} is unreadable or empty")
    validateAgainstPriorRelease(target, bbTmp)
    bbFile = os.path.join(target.workDir, f"{TRACK_NAME}.bb")
    os.replace(bbTmp, bbFile)
    log.info("  bigBed created: %s", bbFile)
    log.info("    itemCount: %s", f"{items:,}")
    log.info("    chromCount: %d", chroms or 0)
    return bbFile


# --- Per-assembly pipeline (kind-agnostic) ---

# Intermediate files of one attempt, removed between candidates and at the end.
INTERMEDIATES = ("converted.vcf", "converted.vcf.gz", "converted.vcf.gz.tbi",
                 "converted.vcf.gz.csi", "converted_ucsc.vcf",
                 "converted_ucsc.vcf.gz", "converted_ucsc.vcf.gz.tbi",
                 "converted_ucsc.vcf.gz.csi", "evaSnp.bed", "evaSnp_final.bed",
                 "evaSnp_final.bed.filtered", "evaSnp_sorted.bed",
                 "vep_all.txt", "chrom.sizes", "vaiBatch.vcf", "vaiBatch.vcf.gz",
                 "vaiBatch.vcf.gz.tbi", "refCheck.bed", "refCheck.fa",
                 "converted.vcf.sorted")


def _removeIntermediates(workDir):
    for fname in INTERMEDIATES + (f"{TRACK_NAME}.bb.tmp",):
        fpath = os.path.join(workDir, fname)
        if os.path.lexists(fpath):
            os.remove(fpath)


def processOne(target):
    """Run the per-assembly pipeline, walking the target's EVA candidates:
    when a candidate is rejected (REF check, chrom or variant coverage, item
    count far below the previous release), the next one is tried."""
    bbFile = os.path.join(target.workDir, f"{TRACK_NAME}.bb")
    if os.path.exists(bbFile):
        log.info("  SKIPPING: bigBed already exists")
        return {"status": "skipped", "bbFile": bbFile}

    candidates = getattr(target, "evaGcaCandidates", None)
    if not candidates:
        candidates = [(target.evaGca, target.versionMismatch)]
    for idx, (candGca, candMm) in enumerate(candidates):
        if idx > 0:
            log.warning("previous candidate rejected — trying %s (#%d of %d)",
                        candGca, idx + 1, len(candidates))
            _removeIntermediates(target.workDir)
        target.evaGca = candGca
        target.versionMismatch = candMm
        try:
            return _processOneAttempt(target)
        except CandidateRejected as e:
            if idx == len(candidates) - 1:
                raise
            log.warning("  candidate %s rejected: %s", candGca, e)
    raise RuntimeError("processOne: exhausted all candidates without success")


def _processOneAttempt(target):
    """Single-EVA-version attempt at the per-assembly pipeline. See processOne
    for the candidate loop."""
    label = f"{target.kind:>7} {target.key} (<-{target.evaGca}" + (
        " MM" if target.versionMismatch else "") + ")"
    log.info("=" * 70)
    log.info("Processing: %s", label)
    log.info("  work dir: %s", target.workDir)
    os.makedirs(target.workDir, exist_ok=True)
    chromSizes = target.loadChromSizes()

    # 1-2. every species VCF of the EVA assembly, downloaded and merged
    log.info("Step 1: resolve EVA VCF URLs...")
    vcfUrls = resolveEvaVcfUrls(target.evaGca)
    for url in vcfUrls:
        log.info("  %s", url)
    log.info("Step 2: download VCF...")
    cacheDir = vcfCacheDir(target.evaGca)
    vcfPaths = [downloadVcf(url, cacheDir) for url in vcfUrls]
    vcfGzPath = mergeSpeciesVcfs(vcfPaths, target.evaGca, cacheDir)

    # 3. chrom map
    log.info("Step 3: load chrom map...")
    chromMap = target.loadChromMap()
    log.info("  %d name mappings from assembly", len(chromMap))
    orphans = enrichChromMapFromVcfContigs(vcfGzPath, chromMap)
    organelles = organelleChroms(target, chromSizes, chromMap)
    if orphans and organelles:
        bridgeOrganelleOrphans(vcfGzPath, chromMap, orphans, organelles,
                               chromSizes, target.twoBit, target.workDir)
    log.info("  %d name mappings after enrichment", len(chromMap))

    # 4. convert + dedup, then chrom and variant coverage
    log.info("Step 4: convert chrom names + dedup...")
    (convertedVcf, chromsSeen, chromsUnmapped, pctChromsMapped,
     pctVariantsMapped) = convertAndDeduplicateVcf(vcfGzPath, chromMap,
                                                   target.workDir)
    log.info("  %s: %d/%d chroms map (%.1f%%), %.2f%% of variants",
             "version mismatch" if target.versionMismatch else "coverage",
             chromsSeen - chromsUnmapped, chromsSeen, pctChromsMapped,
             pctVariantsMapped)
    minMapped = (CROSS_VERSION_MIN_MAPPED_PCT if target.versionMismatch
                 else MIN_VARIANTS_MAPPED_PCT)
    if (pctChromsMapped < VERSION_MISMATCH_BUILD_THRESHOLD
            or pctVariantsMapped < minMapped):
        raise CandidateRejected(
            f"EVA {target.evaGca}: only {pctVariantsMapped:.1f}% of variants "
            f"and {pctChromsMapped:.1f}% of chroms map (need {minMapped}% of "
            f"variants)")

    # 4b. ref validation
    log.info("Step 4b: validate ref alleles...")
    refDropped = validateRefAlleles(convertedVcf, target.twoBit, chromSizes,
                                    target.workDir,
                                    minRate=(CROSS_VERSION_MIN_REF_RATE
                                             if target.versionMismatch
                                             else REF_VALIDATION_MIN_RATE),
                                    mustCheck=target.versionMismatch,
                                    evaLengths=evaLengthsByChrom(
                                        target.evaGca, vcfGzPath, chromMap))
    if refDropped:
        _dropChromLines(convertedVcf, refDropped)
    if target.key in SEQUENCE_DIFF_TARGETS:
        regions = changedRegions(target.evaGca, vcfGzPath, chromMap,
                                 chromSizes, target.twoBit)
        log.info("  removed %d variants in regions that differ from %s",
                 dropRegionLines(convertedVcf, regions), target.evaGca)

    # 5. bgzip + tabix
    log.info("Step 5: bgzip + tabix...")
    csi = max(chromSizes.values()) > TBI_MAX_POS
    if csi:
        log.info("  a sequence is longer than %d bp: CSI index", TBI_MAX_POS)
    convertedVcfGz = bgzipAndTabix(convertedVcf, csi=csi)

    # 6. vcfToBed
    log.info("Step 6: vcfToBed...")
    bedFile = vcfToBed(convertedVcfGz, target.workDir)

    # 7. gene track
    log.info("Step 7: pick gene track...")
    geneTrack = target.getGeneTrack()
    if geneTrack:
        log.info("  using gene track: %s", geneTrack)
    else:
        log.warning("  no gene track — hgVai will be skipped")

    # 8-9a. hgVai
    vepData, vepMulti = {}, {}
    if geneTrack:
        vaiSizes = chromSizes
        nativeDb = probeVaiResolvesNative(target, convertedVcfGz, geneTrack)
        if nativeDb:
            log.info("  reconverting to UCSC names for native db %s",
                     nativeDb)
            convertedVcfGz, ucscRename = reconvertVcfChromsForNativeDb(
                convertedVcfGz, target, target.workDir)
            if ucscRename:
                vaiSizes = {ucscRename.get(k, k): v
                            for k, v in chromSizes.items()}
        log.info("Step 8: run hgVai...")
        geneChroms = None
        if target.kind != "native" and not nativeDb:
            geneBb = target.geneBigBed(geneTrack)
            # Without the bigBed, batch nothing (see runHgVai).
            geneChroms = bigBedChroms(geneBb) if geneBb else set(vaiSizes)
        vepFile = runHgVai(convertedVcfGz, target.hgVaiDb, geneTrack,
                           vaiSizes, target.workDir, geneChroms)
        log.info("Step 9a: parse VEP...")
        vepData, vepMulti = parseVep(vepFile)
    else:
        log.info("Steps 8-9a: skipped (no gene track)")

    # 9b. final BED, and the annotation check
    log.info("Step 9b: build final BED...")
    finalBed, totalVariants, annotatedVariants = buildFinalBed(
        bedFile, vepData, vepMulti, target.workDir)
    del vepData, vepMulti   # tens of GB for the largest assemblies
    annotationPct = (100.0 * annotatedVariants / totalVariants
                     if totalVariants > 0 else 0.0)
    if geneTrack and totalVariants:
        if annotationPct < MIN_ANNOTATED_PCT:
            raise RuntimeError(
                f"only {annotationPct:.1f}% of variants got a consequence "
                f"from hgVai with {geneTrack} (need {MIN_ANNOTATED_PCT}%); "
                f"see the hgVai lines above")
        if annotationPct < WARN_ANNOTATED_PCT:
            log.warning("  only %.1f%% of variants got a consequence",
                        annotationPct)

    # 10. validate + bigBed, written under a temporary name
    log.info("Step 10: validate + bigBed...")
    finalBed = validateFinalBed(finalBed, chromSizes)
    bbTmp = createBigBed(finalBed, target, chromSizes, target.workDir)

    # 10b. item count against the previous release, then the final name
    log.info("Step 10b: validate against prior release...")
    bbFile = finishBigBed(target, bbTmp)

    # 11. cleanup intermediates; the VCF downloads stay in the cache
    log.info("Step 11: clean up intermediates...")
    _removeIntermediates(target.workDir)
    itemCount, chromCount = _bigBedCounts(bbFile)

    log.info("DONE: %s", bbFile)
    return {
        "status": "succeeded",
        "bbFile": bbFile,
        "evaGca": target.evaGca,
        "versionMismatch": target.versionMismatch,
        "chromsSeen": chromsSeen,
        "chromsUnmapped": chromsUnmapped,
        "pctUnmapped": 100.0 - pctChromsMapped,
        "itemCount": itemCount or 0,
        "chromCount": chromCount or 0,
        "geneTrack": geneTrack or "none",
        "totalVariants": totalVariants,
        "annotatedVariants": annotatedVariants,
        "annotationPct": f"{annotationPct:.1f}",
    }


# A copy must keep at least this share of the source build's rows.
COPY_MIN_TRANSLATED_PCT = 99.0


def copyBuild(target, source, sourceEvaGca):
    """Make target's bigBed by converting source's: the same EVA assembly on
    an identical assembly (a GCA/GCF pair, or a GenArk copy of a native db).

    Chrom names are translated through the two assemblies' aliases; rows that
    do not translate, or fall past the chrom end, are dropped. A sequence of
    another length that is not an organelle rejects the copy, and so does a
    sequence the source lacks that EVA has variants on. The result
    must keep COPY_MIN_TRANSLATED_PCT of the rows and pass the REF check on
    the target's own sequence. Consequences are not computed again. Raises
    CandidateRejected when the copy does not fit; the caller then builds the
    target from scratch.
    """
    label = f"{target.kind:>7} {target.key} (<-{sourceEvaGca})"
    log.info("=" * 70)
    log.info("Processing: %s copied from %s", label, source.key)
    os.makedirs(target.workDir, exist_ok=True)
    srcBb = os.path.join(source.workDir, f"{TRACK_NAME}.bb")
    srcInfo = parsePipelineLog(os.path.join(source.workDir, "pipeline.log"))
    for url in srcInfo.get("urls", []):
        log.info("  %s", url)
    geneTrack = srcInfo.get("geneTrack", "none")
    log.info("  using gene track: %s (from %s)", geneTrack, source.key)

    targetMap = target.loadChromMap()
    srcMap = source.loadChromMap()
    srcAliases = collections.defaultdict(set)
    for alias, chrom in srcMap.items():
        srcAliases[chrom].add(alias)
    sizes = target.loadChromSizes()
    srcSizes = source.loadChromSizes()
    translation = {}
    otherLength = {}    # source chrom -> target chrom of another length

    def translate(srcChrom):
        if srcChrom not in translation:
            names = srcAliases.get(srcChrom, set()) | {srcChrom}
            hits = {targetMap[a] for a in names if a in targetMap}
            tChrom = hits.pop() if len(hits) == 1 else None
            # A copy is between the same sequences; one of another length is
            # another sequence, whatever the names say (a RefSeq assembly's
            # reference mitochondrion against its GenBank twin's own).
            if tChrom is not None and srcSizes.get(srcChrom) != sizes.get(tChrom):
                otherLength[srcChrom] = tChrom
                tChrom = None
            translation[srcChrom] = tChrom
        return translation[srcChrom]

    # Any other sequence of another length makes the two assemblies different
    # versions: panTro3 (chimp 2.1.3) shares all but five sequences with
    # EVA's 2.1.4, chrY among them. Its build left out EVA's chrY variants,
    # and a copy would leave them out of panTro4, which is 2.1.4.
    organelles = (set(organelleChroms(source, srcSizes, srcMap))
                  | set(organelleChroms(target, sizes, targetMap)))
    for srcChrom in srcSizes:
        translate(srcChrom)
    differ = sorted(c for c, t in otherLength.items()
                    if c not in organelles and t not in organelles)
    if differ:
        c = differ[0]
        raise CandidateRejected(
            f"{c} is {srcSizes[c]} bp in {source.key}, {otherLength[c]} is "
            f"{sizes[otherLength[c]]} bp here; sequences of another length: "
            f"{len(differ)}")

    # A sequence that no source sequence translates to stays empty in a copy,
    # but a full build places EVA's variants on it when EVA names it by
    # accession (EVA's header lists only sequences with variants): GenBank's
    # Plasmodium falciparum GCA_000002765.3 has the mitochondrion LR605957.1,
    # which RefSeq's GCF_000002765.5 left out.
    cached = glob.glob(os.path.join(OUTPUT_BASE, "vcfCache", sourceEvaGca,
                                    "*.vcf.gz"))
    notInSource = sorted({targetMap.get(acc) for path in cached
                          for acc in vcfContigAccessions(path).values()
                          if SEQ_ACC_RE.match(acc)}
                         - set(translation.values()) - {None})
    if notInSource:
        raise CandidateRejected(
            f"{', '.join(notInSource[:3])}: not in {source.key}, and EVA has "
            f"variants on it; building in full")

    finalBed = os.path.join(target.workDir, "evaSnp_final.bed")
    total = kept = annotated = 0
    dropped = collections.Counter()
    keptOn = collections.Counter()
    srcRows = collections.Counter()
    proc = subprocess.Popen(["bigBedToBed", srcBb, "stdout"],
                            stdout=subprocess.PIPE, text=True)
    with open(finalBed, "w") as out:
        for line in proc.stdout:
            total += 1
            fields = line.rstrip("\n").split("\t")
            srcRows[fields[0]] += 1
            tChrom = translate(fields[0])
            if tChrom is None or int(fields[2]) > sizes.get(tChrom, 0):
                dropped[fields[0]] += 1
                continue
            fields[0] = tChrom
            out.write("\t".join(fields) + "\n")
            kept += 1
            keptOn[tChrom] += 1
            if len(fields) > 13 and fields[13]:
                annotated += 1
    if proc.wait() != 0:
        raise RuntimeError(f"bigBedToBed failed on {srcBb}")
    for srcChrom, tChrom in sorted(otherLength.items()):
        if not dropped[srcChrom]:
            continue
        log.warning("  left out %d rows on %s: %s is %d bp in %s, %s is %d bp "
                    "here; a different sequence", dropped[srcChrom], tChrom,
                    srcChrom, srcSizes.get(srcChrom, 0), source.key, tChrom,
                    sizes.get(tChrom, 0))
    pct = 100.0 * kept / max(total, 1)
    log.info("  copied %d of %d rows (%.2f%%)", kept, total, pct)
    # A RefSeq assembly's own organelle (goat GCF_001704415.1's NC_005044.2)
    # gets EVA's variants only in a full build, through the organelle
    # bridge from EVA's record outside its assembly (GU295658.1). Not worth
    # a full build when the source has organelle rows (EVA's record is that
    # organelle, and it was not copied because it is another sequence) or
    # an EVA sequence takes the organelle by name (cattle's "MT").
    missing = [c for c in refseqOwnOrganelles(target, sizes) if not keptOn[c]]
    if missing and not any(srcRows[c] for c in
                           organelleChroms(source, srcSizes, srcMap)):
        taken = {targetMap.get(name) for path in cached
                 for contigId, acc in vcfContigAccessions(path).items()
                 for name in (contigId, acc)}
        missing = [c for c in missing if c not in taken]
        extra = evaExtraContigs(sourceEvaGca) if missing else []
        if extra:
            raise CandidateRejected(
                f"{', '.join(missing)}: RefSeq's own organelle sequence, not "
                f"in {source.key}, and EVA has sequences outside its assembly "
                f"({', '.join(extra[:3])}); building in full")
    if pct < COPY_MIN_TRANSLATED_PCT:
        worst = ", ".join(f"{c} {n}" for c, n in dropped.most_common(5))
        raise CandidateRejected(
            f"only {pct:.2f}% of {source.key}'s rows translate to "
            f"{target.key} (dropped: {worst})")

    def parse(line):
        f = line.split("\t", 11)
        ref, alt = f[9], f[10]
        if (len(ref) == 1 and len(alt) == 1
                and ref in "ACGTacgt" and alt in "ACGTacgt"):
            return f[0], int(f[1]) + 1, ref.upper()
        return None

    with open(finalBed) as f:
        perChrom = _sampleSnvs(f, parse)
    refDropped = checkRefSample(perChrom, target.twoBit, sizes,
                                target.workDir, REF_VALIDATION_MIN_RATE)
    if refDropped:
        _dropChromLines(finalBed, refDropped)
        kept = annotated = 0
        with open(finalBed) as f:
            for line in f:
                kept += 1
                fields = line.rstrip("\n").split("\t")
                if len(fields) > 13 and fields[13]:
                    annotated += 1
    log.info("  final BED: %d total, %d annotated (%.1f%%)", kept, annotated,
             100.0 * annotated / max(kept, 1))
    if (geneTrack != "none" and kept
            and 100.0 * annotated / kept < MIN_ANNOTATED_PCT):
        raise CandidateRejected(
            f"{source.key}'s build has only {100.0 * annotated / kept:.1f}% "
            f"of variants annotated; not copying it")
    bbTmp = createBigBed(finalBed, target, sizes, target.workDir)
    bbFile = finishBigBed(target, bbTmp)
    _removeIntermediates(target.workDir)
    itemCount, chromCount = _bigBedCounts(bbFile)
    unmappedChroms = sum(1 for v in translation.values() if v is None)
    log.info("DONE: %s", bbFile)
    return {
        "status": "succeeded",
        "bbFile": bbFile,
        "evaGca": sourceEvaGca,
        "versionMismatch": target.versionMismatch,
        "copiedFrom": source.key,
        "chromsSeen": len(translation),
        "chromsUnmapped": unmappedChroms,
        "pctUnmapped": 100.0 * unmappedChroms / max(len(translation), 1),
        "itemCount": itemCount or 0,
        "chromCount": chromCount or 0,
        "geneTrack": geneTrack,
        "totalVariants": kept,
        "annotatedVariants": annotated,
        "annotationPct": f"{100.0 * annotated / max(kept, 1):.1f}",
    }


# --- Failure handling ---

def _quarantineFailedDir(workDir):
    """Move a failed build dir aside so the pipeline.log survives for debugging.

    Removes any prior <workDir>.failed first so repeated retries don't pile up.
    Preserves the log but lets the next build attempt start clean.
    """
    failedDir = workDir + ".failed"
    if os.path.exists(failedDir):
        shutil.rmtree(failedDir)
    os.rename(workDir, failedDir)


# --- Parallel worker ---

def _buildOne(target, source, sourceEvaGca, verbose):
    """Build one target in this process, logging to its pipeline.log: as a
    copy of `source` when given (falling back to a full build if the copy
    does not fit), else the full pipeline. Returns (status, result, error)."""
    bbFile = os.path.join(target.workDir, f"{TRACK_NAME}.bb")
    if os.path.exists(bbFile):
        return "skipped", {}, None
    os.makedirs(target.workDir, exist_ok=True)
    asmLog = logging.getLogger(f"evaSnp.{target.key}")
    asmLog.setLevel(logging.DEBUG if verbose else logging.INFO)
    asmLog.propagate = False
    fh = logging.FileHandler(os.path.join(target.workDir, "pipeline.log"),
                             mode="w")
    fh.setFormatter(logging.Formatter(
        "%(asctime)s %(levelname)s %(message)s", datefmt="%Y-%m-%d %H:%M:%S"))
    asmLog.addHandler(fh)
    global log
    origLog = log
    log = asmLog
    try:
        result = None
        if source is not None:
            try:
                result = copyBuild(target, source, sourceEvaGca)
            except CandidateRejected as e:
                log.warning("  copy from %s does not fit (%s); building from "
                            "scratch", source.key, e)
                _removeIntermediates(target.workDir)
        if result is None:
            result = processOne(target)
        result.setdefault("evaGca", target.evaGca)
        result.setdefault("versionMismatch", target.versionMismatch)
        return result["status"], result, None
    except Exception as e:
        log.error("FAILED: %s", e)
        return "failed", {}, str(e)
    finally:
        log = origLog
        fh.close()
        asmLog.removeHandler(fh)
        if not os.path.exists(bbFile) and os.path.isdir(target.workDir):
            _quarantineFailedDir(target.workDir)


def _workerProcess(args):
    target, source, sourceEvaGca, verbose, release = args
    # A worker started by spawn instead of fork re-imports this module with
    # the release settings unset.
    setRelease(release)
    status, result, err = _buildOne(target, source, sourceEvaGca, verbose)
    return target.kind, target.key, status, result, err


def planCopies(targets):
    """Split targets into full builds and copies.

    Targets whose first EVA candidate is an exact match for the same EVA
    assembly have identical sequence: the one with the best gene track (then
    native first, then the GCA hub) runs the full pipeline, and the others
    copy its result, so a RefSeq hub with ncbiRefSeq does not get consequences
    from its GenBank twin's xenoRefGene. A native db does not copy a hub: it
    builds on its own. A target that would use another version of its
    assembly always builds on its own, since its coordinates can differ.
    Returns (primaries, [(copy, source)]).
    """
    groups = collections.defaultdict(list)
    primaries = []
    for t in targets:
        candidates = getattr(t, "evaGcaCandidates", None) or [(t.evaGca,
                                                               t.versionMismatch)]
        evaGca, mismatch = candidates[0]
        if mismatch:
            primaries.append(t)
        else:
            groups[evaGca].append(t)
    order = GENE_TRACK_PRIORITY + ["refGene", "sgdGene"]
    copies = []
    for evaGca, ts in sorted(groups.items()):
        rank = {}
        if len(ts) > 1:
            for t in ts:
                g = t.getGeneTrack() or ""
                g = g[:-3] if g.endswith("BGP") else g
                rank[t.key] = order.index(g) if g in order else len(order)
        ts.sort(key=lambda t: (rank.get(t.key, 0), t.kind != "native",
                               not t.key.startswith("GCA_"), t.key))
        primaries.append(ts[0])
        for t in ts[1:]:
            if t.kind == "native" and ts[0].kind != "native":
                primaries.append(t)
            else:
                copies.append((t, ts[0]))
    return primaries, copies


def _builtEvaGca(target):
    """The EVA accession an existing build of `target` used, from its log."""
    return parsePipelineLog(os.path.join(target.workDir, "pipeline.log")).get(
        "evaGca")


class _BuildStats:
    def __init__(self, total):
        self.total = total
        self.succeeded = self.failed = self.skipped = 0
        self.failures = []
        self.mismatch = []
        self.unmappedFlags = []
        self.start = time.time()

    def record(self, t, status, result, err):
        done = self.succeeded + self.failed + self.skipped + 1
        if status == "succeeded":
            self.succeeded += 1
            pct = result.get("pctUnmapped", 0.0)
            if result.get("versionMismatch"):
                self.mismatch.append((t.kind, t.key, pct))
            if pct > VERSION_MISMATCH_REPORT_THRESHOLD:
                self.unmappedFlags.append((t.kind, t.key, pct))
            log.info("OK   [%d/%d] %s/%s%s (%.0fs)", done, self.total, t.kind,
                     t.key, (f" copied from {result['copiedFrom']}"
                             if result.get("copiedFrom") else ""),
                     time.time() - self.start)
        elif status == "skipped":
            self.skipped += 1
            log.info("SKIP [%d/%d] %s/%s", done, self.total, t.kind, t.key)
        else:
            self.failed += 1
            self.failures.append((t.kind, t.key, t.evaGca, err))
            log.error("FAIL [%d/%d] %s/%s: %s", done, self.total, t.kind,
                      t.key, (err or "unknown")[:200])


def _runJobs(jobs, numWorkers, verbose, stats):
    """Run (target, source, sourceEvaGca) jobs; returns {key: (status,
    result)}. Description pages of GenArk builds are written as they finish."""
    items = [(t, src, eg, verbose, VERSION) for t, src, eg in jobs]
    results = {}

    def handle(t, status, result, err):
        if status == "succeeded" and t.kind == "contrib":
            try:
                writeContribAssemblyFiles(t, result)
            except Exception as e:
                status, err = "failed", f"description page: {e}"
        stats.record(t, status, result, err)
        results[t.key] = (status, result)

    if numWorkers == 1:
        for it in items:
            _, _, status, result, err = _workerProcess(it)
            handle(it[0], status, result, err)
        return results
    with concurrent.futures.ProcessPoolExecutor(max_workers=numWorkers) as ex:
        futureMap = {ex.submit(_workerProcess, it): it for it in items}
        for future in concurrent.futures.as_completed(futureMap):
            t = futureMap[future][0]
            try:
                _, _, status, result, err = future.result()
            except concurrent.futures.process.BrokenProcessPool as e:
                # A worker was killed (OOM?); the pool cannot go on. Builds
                # that finished are kept; rerun `build all` to resume.
                raise RuntimeError(f"worker pool broke while building "
                                   f"{t.key}: {e}; rerun to resume")
            except Exception as e:
                status, result, err = "failed", {}, str(e)
            handle(t, status, result, err)
    return results


# --- Orchestration ---

def runBuild(targets, numWorkers, verbose, reportTargets=None,
             planTargets=None):
    """Build `targets`: first the full builds, then the copies (see
    planCopies, computed over `planTargets`, default `targets`). The build
    report covers `reportTargets` (default: `targets`), so a rebuild of one
    assembly keeps every other row."""
    primaries, copies = planCopies(planTargets or targets)
    wanted = {t.key for t in targets}
    phase1 = [t for t in primaries if t.key in wanted]
    phase2 = [(t, src) for t, src in copies if t.key in wanted]
    stats = _BuildStats(len(phase1) + len(phase2))
    log.info("Building %d targets: %d full builds, %d copies", stats.total,
             len(phase1), len(phase2))
    _runJobs([(t, None, None) for t in phase1], numWorkers, verbose, stats)

    jobs = []
    for t, src in phase2:
        srcBb = os.path.join(src.workDir, f"{TRACK_NAME}.bb")
        firstCandidate = (getattr(t, "evaGcaCandidates", None)
                          or [(t.evaGca, False)])[0][0]
        if os.path.exists(srcBb) and _builtEvaGca(src) == firstCandidate:
            jobs.append((t, src, firstCandidate))
        else:
            jobs.append((t, None, None))   # no usable source: full build
    _runJobs(jobs, numWorkers, verbose, stats)

    elapsed = time.time() - stats.start
    log.info("=" * 70)
    log.info("SUMMARY: %d succeeded, %d failed, %d skipped (of %d) in %.0fs",
             stats.succeeded, stats.failed, stats.skipped, stats.total, elapsed)
    if stats.mismatch:
        log.info("Builds from another version of their assembly:")
        for kind, key, pct in sorted(stats.mismatch):
            log.info("  %s/%s — %.1f%% chroms unmapped", kind, key, pct)
    if stats.unmappedFlags:
        log.warning("Builds with >%.0f%% chroms unmapped — please QA-spot-check:",
                    VERSION_MISMATCH_REPORT_THRESHOLD)
        for kind, key, pct in sorted(stats.unmappedFlags):
            log.warning("  %s/%s — %.1f%% chroms unmapped", kind, key, pct)
    if stats.failures:
        log.info("Failed:")
        for kind, key, evaGca, err in stats.failures:
            log.info("  %s/%s (%s): %s", kind, key, evaGca, (err or "")[:150])
    writeBuildReport(reportTargets or targets)


# --- Build report (per-assembly match-rate audit) ---

def _statsFromPipelineLog(logPath):
    """Pull source-VCF and chrom-convert counters from a per-assembly log.

    Returns a dict with whatever could be parsed; missing fields are None.
    """
    info = {"vcfLines": None, "mapped": None, "unmapped": None, "dupes": None,
            "finalTotal": None, "annotated": None, "annotationPct": None,
            "geneTrack": None}
    if not os.path.exists(logPath):
        return info
    with open(logPath, errors="replace") as f:
        for line in f:
            m = re.search(r"chrom convert: (\d+) mapped, (\d+) unmapped, "
                          r"(\d+) dupes \(of (\d+)(?: total)?\)", line)
            if m:
                info["mapped"] = int(m.group(1))
                info["unmapped"] = int(m.group(2))
                info["dupes"] = int(m.group(3))
                info["vcfLines"] = int(m.group(4))
                continue
            m = re.search(r"final BED: (\d+) total, (\d+) annotated "
                          r"\(([0-9.]+)%\)", line)
            if m:
                info["finalTotal"] = int(m.group(1))
                info["annotated"] = int(m.group(2))
                info["annotationPct"] = m.group(3)
                continue
            m = re.search(r"using gene track: (\S+)", line)
            if m:
                info["geneTrack"] = m.group(1)
    return info


def _priorReleaseBb(target):
    """(path, release) of the newest earlier release's bigBed for this
    target, or (None, None). Native release 3 has no number in its name."""
    floor = 3 if target.kind == "native" else FIRST_CONTRIB_RELEASE
    for release in range(int(VERSION) - 1, floor - 1, -1):
        if target.kind == "native":
            name = "evaSnp.bb" if release == 3 else f"evaSnp{release}.bb"
            path = os.path.join(GBDB_BASE, target.key, "bbi", name)
        else:
            path = contribReleaseBb(release, target.key)
        if os.path.exists(path):
            return path, release
    return None, None


def _priorItemCount(target):
    """(item count, release) of the newest earlier release, or (None, None)."""
    path, release = _priorReleaseBb(target)
    if path is None:
        return None, None
    return _bigBedItemCount(path), release


def writeBuildReport(targets):
    """Write /hive/data/outside/eva{VERSION}/buildReport.tsv, one row per
    target. The EVA accession is the one the build used (from its
    pipeline.log), which can be a later candidate than discovery's first.

    `match_pct` = items / vcf_lines * 100 — how much of the source EVA VCF
    survived through chrom mapping, dedup, and validation. `vs_prior_pct` =
    items / prior_items * 100, against the newest earlier release.
    """
    reportPath = os.path.join(OUTPUT_BASE, "buildReport.tsv")
    tmp = reportPath + ".tmp"
    rows = []
    with open(tmp, "w") as out:
        out.write("kind\tkey\teva_gca\tcopied_from\tvcf_lines\titems\t"
                  "match_pct\tprior_release\tprior_items\tvs_prior_pct\t"
                  "annotation_pct\tgene_track\tstatus\n")
        for t in sorted(targets, key=lambda x: (x.kind, x.key)):
            bb = os.path.join(t.workDir, f"{TRACK_NAME}.bb")
            failedDir = t.workDir + ".failed"
            if os.path.exists(bb):
                items = _bigBedItemCount(bb)
                logPath = os.path.join(t.workDir, "pipeline.log")
                status = "succeeded"
            elif os.path.isdir(failedDir):
                items = None
                logPath = os.path.join(failedDir, "pipeline.log")
                status = "failed"
            else:
                items = None
                logPath = os.path.join(t.workDir, "pipeline.log")
                status = "not-built"
            logInfo = _statsFromPipelineLog(logPath)
            built = parsePipelineLog(logPath)
            vcfLines = logInfo.get("vcfLines")
            matchPct = ""
            if items is not None and vcfLines and vcfLines > 0:
                matchPct = f"{100.0 * items / vcfLines:.2f}"
            priorItems, priorRelease = _priorItemCount(t)
            vsPrior = ""
            if items is not None and priorItems and priorItems > 0:
                vsPrior = f"{100.0 * items / priorItems:.2f}"
            row = (t.kind, t.key, built.get("evaGca") or t.evaGca,
                   built.get("copiedFrom", ""), vcfLines or "",
                   "" if items is None else items, matchPct,
                   priorRelease or "", priorItems or "", vsPrior,
                   logInfo.get("annotationPct") or "",
                   logInfo.get("geneTrack") or "", status)
            rows.append(row)
            out.write("\t".join(str(x) for x in row) + "\n")
    os.replace(tmp, reportPath)
    log.info("Build report: %s", reportPath)

    suspects = []
    for (kind, key, _, copiedFrom, _, _, mp, _, _, vp, ap, _, status) in rows:
        if status != "succeeded":
            continue
        problems = []
        if mp == "" and not copiedFrom:
            problems.append("no match rate")
        elif mp and float(mp) < 99.0:
            problems.append(f"match {mp}%")
        if vp and float(vp) < 100.0:
            problems.append(f"{vp}% of prior")
        if ap and float(ap) < WARN_ANNOTATED_PCT:
            problems.append(f"annotated {ap}%")
        if problems:
            suspects.append((kind, key, ", ".join(problems)))
    if suspects:
        log.warning("%d builds to QA-spot-check:", len(suspects))
        for kind, key, why in suspects:
            log.warning("  %s/%s  %s", kind, key, why)


# --- Standalone hub (hub.txt + genomes.txt + documentation.html) ---

def writeHubTxt():
    path = os.path.join(CONTRIB_DIR, "hub.txt")
    with open(path, "w") as f:
        f.write(
            f"hub {TRACK_NAME}\n"
            f"shortLabel EVA SNP Release {VERSION}\n"
            f"longLabel Short Genetic Variants from European Variation Archive Release {VERSION}\n"
            f"genomesFile genomes.txt\n"
            f"email genome-www@soe.ucsc.edu\n"
            f"descriptionUrl documentation.html\n"
        )
    log.info("  wrote %s", path)


def writeGenomesTxt():
    """Write genomes.txt: one entry per completed contrib build whose
    accession GenArk serves (live GenArk list), with the build's directory
    name, its accession, as the `genome` line."""
    genarkSet = set(fetchGenArkAssemblies())
    path = os.path.join(CONTRIB_DIR, "genomes.txt")
    written = 0
    skipped = []
    with open(path, "w") as f:
        for d in sorted(os.listdir(CONTRIB_DIR)):
            asmDir = os.path.join(CONTRIB_DIR, d)
            if not os.path.isdir(asmDir):
                continue
            if not os.path.exists(os.path.join(asmDir, f"{TRACK_NAME}.bb")):
                continue
            resolved = d if d in genarkSet else None
            if resolved is None:
                skipped.append(d)
                continue
            f.write(f"genome {resolved}\n")
            f.write(f"trackDb {d}/trackDb.txt\n\n")
            written += 1
    log.info("  wrote %s (%d genomes)", path, written)
    if skipped:
        log.warning("  %d contrib dirs skipped (not in GenArk hub list): %s",
                    len(skipped),
                    ", ".join(skipped[:5]) + ("..." if len(skipped) > 5 else ""))


def writeDocumentationHtml():
    path = os.path.join(CONTRIB_DIR, "documentation.html")
    with open(path, "w") as f:
        f.write(_renderHubDocumentationHtml())
    log.info("  wrote %s", path)


def _renderHubDocumentationHtml():
    """Hub-level documentation.html — describes the whole release, not a
    single assembly. Linked from hub.txt's descriptionUrl."""
    return f"""\
<h2>Description</h2>
<p>
This track contains mappings of single nucleotide variants and small
insertions and deletions (indels) from the European Variation Archive
(<a href="https://www.ebi.ac.uk/eva/" target="_blank">EVA</a>) Release {VERSION}
for GenArk assemblies. The dbSNP database at NCBI no longer hosts non-human
variants.
</p>

<h2>Interpreting and Configuring the Graphical Display</h2>
<p>
Variants are shown as single tick marks at most zoom levels. When viewing the
track at or near base-level resolution, the displayed width corresponds to
the width of the variant in the reference sequence. Insertions are indicated
by a single tick mark between two nucleotides; single nucleotide variants
display as one base wide; multiple-nucleotide variants span two or more
bases. Display automatically collapses to dense visibility when more than
100k variants are in view; above 250 kb of window, the display switches to
density-graph mode.
</p>

<h3>Searching, details, and filtering</h3>
<p>
Navigation to an individual variant can be done by typing or pasting the
rsID or genomic coordinates into the Position/Search box. Clicking an item
opens a details page with the Reference and Alternate alleles, the EVA
variant class, the source study, any amino acid change, and the functional
class predicted by UCSC's Variant Annotation Integrator.
</p>
<p>
Variants can be filtered using the track controls by EVA Sequence Ontology
term, UCSC-generated functional effect, or color.
</p>

<h3>Mouse-over</h3>
<p>
Mousing over an item shows the ucscClass (consequence per the
<a target="_blank" href="/cgi-bin/hgVai">Variant Annotation Integrator</a>)
and the aaChange in HGVS.p form when available. Starting with EVA SNP
Release 9, each variant carries the single most-severe consequence
ranked by Sequence Ontology severity, so ucscClass is one term per variant.
Earlier releases (3 through 8) listed every overlapping consequence in a
comma-separated string.
</p>
<p>
The gene model used for functional annotation varies by assembly based on
availability, with the following priority:
ncbiRefSeq, ncbiRefSeqCurated, ensGene, ncbiGene, Tiberius (mammals only),
xenoRefGene, augustus. A gene set with fewer than a tenth of the transcripts
of the largest one on the assembly is passed over.
</p>

<h3>Track colors</h3>
<p>
Variants are colored by the most potentially deleterious functional effect
predicted by the Variant Annotation Integrator:
</p>
<table cellpadding='2'>
  <thead><tr>
    <th style="border-bottom: 2px solid;">Color</th>
    <th style="border-bottom: 2px solid;">Variant Type</th>
  </tr></thead>
  <tr><td style="background-color: red">&nbsp;&nbsp;</td><td>Protein-altering variants and splice site variants</td></tr>
  <tr><td style="background-color: green">&nbsp;&nbsp;</td><td>Synonymous codon variants</td></tr>
  <tr><td style="background-color: blue">&nbsp;&nbsp;</td><td>Non-coding transcript or UTR variants</td></tr>
  <tr><td style="background-color: black">&nbsp;&nbsp;</td><td>Intergenic and intronic variants</td></tr>
</table>

<h3>Sequence Ontology (SO) variant classes</h3>
<p>
Starting with EVA SNP Release 9, the variant class labels follow the short
Sequence Ontology names used by modern VCF / dbSNP exports (<b>SNV</b>,
<b>deletion</b>, <b>insertion</b>, <b>indel</b>, <b>MNV</b>,
<b>sequence_alteration</b>). Releases 3 through 8 retained their original
labels (<b>substitution</b>, <b>delins</b>, <b>multipleNucleotideSubstitution</b>,
etc.). The underlying SO terms and the biology they describe are unchanged.
</p>
<ul>
  <li><b>SNV</b> &mdash; single nucleotide variant.</li>
  <li><b>deletion</b> &mdash; one or more nucleotides deleted (Ref = GA, Alt = G).</li>
  <li><b>insertion</b> &mdash; one or more nucleotides inserted (Ref = G, Alt = GT).</li>
  <li><b>indel</b> &mdash; reference and alternate alleles differ in length and content.</li>
  <li><b>MNV</b> &mdash; multiple nucleotide variant (Ref = AA, Alt = GC).</li>
  <li><b>sequence_alteration</b> &mdash; generic class for uncharacterized variants.</li>
</ul>

<h2>Methods</h2>
<p>
Data were downloaded from the European Variation Archive
<a href="https://ftp.ebi.ac.uk/pub/databases/eva/rs_releases/release_{VERSION}/by_assembly/" target="_blank">release {VERSION}</a>
<code>current_ids.vcf.gz</code> files corresponding to each assembly.
Chromosome names were converted to the assembly's native naming convention
using GenArk chromAlias tables. Variants were passed through the
<a target="_blank" href="/cgi-bin/hgVai">Variant Annotation Integrator</a>
to predict consequence. The gene model used varies by assembly based on
availability.
</p>

<h2>Data Access</h2>
<p>
On GenArk assemblies this data is the track <tt>{GENARK_TRACK}</tt>. The bigBed
file for each assembly can be downloaded from that assembly's hub directory on
our download server, for example
<a href="https://hgdownload.soe.ucsc.edu/hubs/GCA/000/002/325/GCA_000002325.2/contrib/{GENARK_TRACK}/{GENARK_TRACK}.bb"
target="_blank">https://hgdownload.soe.ucsc.edu/hubs/GCA/000/002/325/GCA_000002325.2/contrib/{GENARK_TRACK}/{GENARK_TRACK}.bb</a>.
Individual regions can be obtained via
<a href="https://hgdownload.soe.ucsc.edu/downloads.html#utilities_downloads"
target="_blank"><tt>bigBedToBed</tt></a>.
</p>

<h2>Credits</h2>
<p>
Produced from the <a target="_blank" href="https://www.ebi.ac.uk/eva/">European
Variation Archive release {VERSION}</a> data. Consequences were predicted using
UCSC's Variant Annotation Integrator and the best available gene model for
each assembly.
</p>

<h2>References</h2>
<p>
Cezard T, Cunningham F, Hunt SE, Koylass B, Kumar N, Saunders G, Shen A,
Silva AF, Tsukanov K, Venkataraman S <em>et al.</em>
<a href="https://doi.org/10.1093/nar/gkab960" target="_blank">The European
Variation Archive: a FAIR resource of genomic variation for all species</a>.
<em>Nucleic Acids Res.</em> 2021. PMID:
<a href="https://pubmed.ncbi.nlm.nih.gov/34718739/" target="_blank">34718739</a>.
</p>
<p>
Hinrichs AS, Raney BJ, Speir ML, Rhead B, Casper J, Karolchik D, Kuhn RM,
Rosenbloom KR, Zweig AS, Haussler D, Kent WJ.
<a href="https://academic.oup.com/bioinformatics/article/32/9/1430/1744314/" target="_blank">UCSC
Data Integrator and Variant Annotation Integrator</a>.
<em>Bioinformatics</em>. 2016;32(9):1430-2. PMID:
<a href="https://www.ncbi.nlm.nih.gov/pubmed/26740527" target="_blank">26740527</a>.
</p>
"""


def writeStandaloneHub():
    """Write hub.txt + genomes.txt + documentation.html for the standalone
    contrib hub at /hive/data/outside/eva{VERSION}/contributedTracks/."""
    if not os.path.isdir(CONTRIB_DIR):
        log.warning("No contrib dir at %s — nothing to do", CONTRIB_DIR)
        return
    log.info("Writing standalone hub files under %s ...", CONTRIB_DIR)
    writeHubTxt()
    writeGenomesTxt()
    writeDocumentationHtml()
    # Refresh per-assembly trackDb.txt so they use the standalone-hub layout
    # (paths relative to the per-assembly directory, not contrib/<TRACK>/).
    refreshed = 0
    for d in sorted(os.listdir(CONTRIB_DIR)):
        asmDir = os.path.join(CONTRIB_DIR, d)
        if not os.path.isdir(asmDir):
            continue
        if not os.path.exists(os.path.join(asmDir, f"{TRACK_NAME}.bb")):
            continue
        with open(os.path.join(asmDir, "trackDb.txt"), "w") as f:
            f.write(STANDALONE_TRACKDB_TEMPLATE)
        refreshed += 1
    log.info("  refreshed %d per-assembly trackDb.txt to standalone layout",
             refreshed)


# --- Deployment ---

def deployNative(targets, dryRun=False):
    """For each native build, ensure /gbdb/<db>/bbi/<TRACK_NAME>.bb symlink exists.
    Write assemblyReleaseList.txt for the makedoc record. With dryRun, only
    say what would be linked."""
    if not targets:
        log.warning("No native targets to deploy.")
        return
    deployed = []
    for t in targets:
        bbSrc = os.path.join(t.workDir, f"{TRACK_NAME}.bb")
        if not os.path.exists(bbSrc):
            log.warning("  no bigBed for %s — skipping deploy", t.key)
            continue
        gbdbDir = os.path.join(GBDB_BASE, t.key, "bbi")
        if not os.path.isdir(gbdbDir):
            # cavPor3, oryCun2 and ponAbe2 had no bbi dir for EVA SNP 10
            if not os.path.isdir(os.path.dirname(gbdbDir)):
                log.warning("  %s does not exist — skipping",
                            os.path.dirname(gbdbDir))
                continue
            if dryRun:
                log.info("  would create %s", gbdbDir)
            else:
                os.mkdir(gbdbDir)
                log.info("  created %s", gbdbDir)
        gbdbLink = os.path.join(gbdbDir, f"{TRACK_NAME}.bb")
        if os.path.islink(gbdbLink) or os.path.exists(gbdbLink):
            existing = (os.path.realpath(gbdbLink) if os.path.islink(gbdbLink)
                        else gbdbLink)
            if os.path.realpath(bbSrc) == existing:
                log.info("  %s already symlinked", t.key)
                deployed.append(t.key)
                continue
            log.warning("  %s exists but doesn't match — leaving alone", gbdbLink)
            continue
        if dryRun:
            log.info("  would symlink %s -> %s", gbdbLink, bbSrc)
            deployed.append(t.key)
            continue
        os.symlink(bbSrc, gbdbLink)
        log.info("  symlinked %s -> %s", gbdbLink, bbSrc)
        deployed.append(t.key)
    if not deployed:
        log.warning("No native bigBeds deployed — release list NOT written.")
        return
    if dryRun:
        log.info("Dry run: %d dbs would be linked; nothing was changed.",
                 len(deployed))
        return
    listPath = os.path.join(OUTPUT_BASE, "assemblyReleaseList.txt")
    with open(listPath, "w") as f:
        for db in sorted(deployed):
            f.write(db + "\n")
    log.info("Wrote %s (%d dbs)", listPath, len(deployed))
    log.info(
        "Next: add the %s subtrack to ~/kent/src/hg/makeDb/trackDb/evaSnp.ra "
        "(parent evaSnpContainer on), flip %s to off, add searchTable, "
        "commit, run 'make alpha DBS=\"%s\"' from src/hg/makeDb/trackDb.",
        TRACK_NAME, f"evaSnp{int(VERSION) - 1}", " ".join(sorted(deployed)),
    )


# --- GenArk: one unversioned evaSnp track per hub ---

_GENARK_GID = None


def _genarkGid():
    """Group id of GENARK_GROUP, looked up once."""
    global _GENARK_GID
    if _GENARK_GID is None:
        _GENARK_GID = grp.getgrnam(GENARK_GROUP).gr_gid
    return _GENARK_GID


def _setGroup(path, isLink=False):
    """Give a new dir, file or link in Hiram's build tree the build tree's
    group, so the GenArk maintainers can manage it. Dirs get mode 775."""
    try:
        if isLink:
            os.lchown(path, -1, _genarkGid())
        else:
            os.chown(path, -1, _genarkGid())
            if os.path.isdir(path):
                os.chmod(path, 0o775)
    except PermissionError as e:
        log.warning("  could not set group %s on %s: %s", GENARK_GROUP, path, e)


def _pointLink(path, target):
    """Make `path` a symlink to `target`. An existing link is replaced in one
    rename, so the name never disappears while the browser may be reading it."""
    tmp = _tmpNameFor(path)
    if os.path.lexists(tmp):
        os.unlink(tmp)
    os.symlink(target, tmp)
    try:
        os.replace(tmp, path)
    finally:
        if os.path.lexists(tmp):
            os.unlink(tmp)
    _setGroup(path, isLink=True)


def contribNewestReleases():
    """{acc: newest release with a bigBed for that GenArk accession}, over
    releases FIRST_CONTRIB_RELEASE through VERSION."""
    newest = {}
    for release in range(FIRST_CONTRIB_RELEASE, int(VERSION) + 1):
        root = contribReleaseRoot(release)
        if not os.path.isdir(root):
            continue
        for acc in os.listdir(root):
            if ACC_RE.match(acc) and os.path.exists(contribReleaseBb(release, acc)):
                newest[acc] = release
    return newest


def contribReleasesByAcc():
    """{acc: sorted list of every release with a bigBed for that accession}."""
    byAcc = collections.defaultdict(list)
    for release in range(FIRST_CONTRIB_RELEASE, int(VERSION) + 1):
        root = contribReleaseRoot(release)
        if not os.path.isdir(root):
            continue
        for acc in os.listdir(root):
            if ACC_RE.match(acc) and os.path.exists(contribReleaseBb(release, acc)):
                byAcc[acc].append(release)
    return byAcc


def genarkBuildDir(acc):
    """Hiram's build dir for a GenArk hub, found through the hub.txt that
    /gbdb/genark serves. None if this machine has no such hub."""
    hubTxt = os.path.join(GENARK_GBDB_BASE, genarkPath(acc), "hub.txt")
    if not os.path.exists(hubTxt):
        return None
    buildDir = os.path.dirname(os.path.realpath(hubTxt))
    if (not buildDir.startswith(tuple(d + "/" for d in GENARK_BUILD_DIRS))
            or not os.path.basename(buildDir).startswith(acc + "_")):
        raise RuntimeError(f"{acc}: hub.txt resolves outside the GenArk build "
                           f"dirs: {buildDir}")
    return buildDir


def _contribLinkTargets(release, acc):
    """The three files a hub's contrib/evaSnp/ links to, for one release."""
    relDir = contribReleaseDir(release, acc)
    return [
        (f"{GENARK_TRACK}.bb", contribReleaseBb(release, acc)),
        ("description.html", os.path.join(relDir, "description.html")),
        ("version.txt", os.path.join(relDir, "version.txt")),
    ]


def _planContribHub(acc, release):
    """Work out what deploy contrib has to change on one hub, without changing
    anything. Returns (buildDir, actions, error); actions is a list of
    (kind, path, target) tuples that _applyContribActions carries out."""
    buildDir = genarkBuildDir(acc)
    if buildDir is None:
        return None, [], "no GenArk hub for this accession on this machine"
    actions = []
    relDir = contribReleaseDir(release, acc)
    if not os.path.exists(os.path.join(relDir, "description.html")):
        return buildDir, [], f"no description.html in {relDir}"
    if not _bigBedItemCount(contribReleaseBb(release, acc)):
        return buildDir, [], (f"{contribReleaseBb(release, acc)} is unreadable "
                              f"or empty")

    # version.txt lives in the release dir, next to the bigBed it describes
    versionFile = os.path.join(relDir, "version.txt")
    wantVersion = versionText(release)
    haveVersion = None
    if os.path.exists(versionFile):
        with open(versionFile) as f:
            haveVersion = f.read()
    if haveVersion != wantVersion:
        actions.append(("versionFile", versionFile, str(release)))

    # contrib/ in the build dir, and the two links mkSymLinks.pl would make
    contribDir = os.path.join(buildDir, "contrib")
    if not os.path.isdir(contribDir):
        actions.append(("mkdir", contribDir, None))
    for linkDir in (os.path.join(GENARK_GBDB_BASE, genarkPath(acc)),
                    os.path.join(GENARK_HUB_BASE, genarkPath(acc))):
        link = os.path.join(linkDir, "contrib")
        if not os.path.isdir(linkDir):
            continue
        if os.path.islink(link):
            if os.path.realpath(link) != os.path.realpath(contribDir):
                return buildDir, [], (f"{link} points to "
                                      f"{os.readlink(link)}, not {contribDir}")
        elif os.path.lexists(link):
            return buildDir, [], f"{link} exists and is not a symlink"
        else:
            actions.append(("link", link, contribDir))

    trackDir = os.path.join(contribDir, GENARK_TRACK)
    if os.path.lexists(trackDir) and not os.path.isdir(trackDir):
        return buildDir, [], f"{trackDir} exists and is not a directory"
    if not os.path.isdir(trackDir):
        actions.append(("mkdir", trackDir, None))
    for name, target in _contribLinkTargets(release, acc):
        path = os.path.join(trackDir, name)
        if os.path.islink(path):
            if os.readlink(path) != target:
                actions.append(("relink", path, target))
        elif os.path.lexists(path):
            return buildDir, [], f"{path} exists and is not a symlink"
        else:
            actions.append(("link", path, target))

    tdbPath = os.path.join(trackDir, f"{GENARK_TRACK}.trackDb.txt")
    if os.path.islink(tdbPath):
        return buildDir, [], f"{tdbPath} is a symlink; expected a plain file"
    wantTdb = renderGenArkTrackDb(acc)
    haveTdb = None
    if os.path.exists(tdbPath):
        with open(tdbPath) as f:
            haveTdb = f.read()
    if haveTdb != wantTdb:
        actions.append(("trackDb", tdbPath, None))
    return buildDir, actions, None


def _applyContribActions(acc, actions):
    """Carry out the actions from _planContribHub, in order. If one fails,
    the links already re-pointed are put back, so the hub is not left with
    the bigBed of one release and the version of another."""
    undo = []
    try:
        _applyContribActionsInOrder(acc, actions, undo)
    except Exception:
        for path, oldTarget in reversed(undo):
            if oldTarget is None:
                if os.path.lexists(path):
                    os.unlink(path)
            else:
                _pointLink(path, oldTarget)
        raise


def _applyContribActionsInOrder(acc, actions, undo):
    for kind, path, target in actions:
        if kind == "versionFile":
            writeVersionFile(target, acc)
        elif kind == "mkdir":
            os.mkdir(path)
            _setGroup(path)
        elif kind in ("link", "relink"):
            undo.append((path, os.readlink(path) if os.path.islink(path)
                         else None))
            _pointLink(path, target)
        elif kind == "trackDb":
            if _writeIfChanged(path, renderGenArkTrackDb(acc)):
                _setGroup(path)
        else:
            raise RuntimeError(f"unknown deploy action {kind}")


def deployContrib(dryRun=False, accs=None):
    """Give every GenArk hub that has any EVA release the evaSnp track,
    pointing at the newest release on disk for that hub. `accs` limits it to
    those accessions."""
    newest = contribNewestReleases()
    if not newest:
        log.warning("No GenArk builds found for releases %d-%s.",
                    FIRST_CONTRIB_RELEASE, VERSION)
        return
    if accs:
        unknown = sorted(set(accs) - set(newest))
        if unknown:
            raise SystemExit(f"deploy contrib: no EVA build for "
                             f"{', '.join(unknown)} in releases "
                             f"{FIRST_CONTRIB_RELEASE}-{VERSION}")
        newest = {acc: newest[acc] for acc in accs}
    counts = collections.Counter()
    firstTime = []
    rows = []
    for acc in sorted(newest):
        release = newest[acc]
        if contribExcluded(acc, release):
            rows.append((acc, release, "excluded",
                         contribExcluded(acc, release)))
            counts["excluded"] += 1
            continue
        try:
            buildDir, actions, error = _planContribHub(acc, release)
        except RuntimeError as e:
            buildDir, actions, error = None, [], str(e)
        if error:
            rows.append((acc, release, "error", error))
            counts["error"] += 1
            log.warning("  %s: %s", acc, error)
            continue
        if not actions:
            rows.append((acc, release, "unchanged", ""))
            counts["unchanged"] += 1
            continue
        trackDir = os.path.join(buildDir, "contrib", GENARK_TRACK)
        isNew = not os.path.isdir(trackDir)
        summary = "; ".join(
            f"{kind} {os.path.basename(path)}" + (f" -> {target}"
                                                 if kind in ("link", "relink")
                                                 else "")
            for kind, path, target in actions)
        rows.append((acc, release, "new" if isNew else "update", summary))
        counts["new" if isNew else "update"] += 1
        if isNew:
            firstTime.append(acc)
        if not dryRun:
            try:
                _applyContribActions(acc, actions)
            except OSError as e:
                rows[-1] = (acc, release, "error", f"deploy failed: {e}")
                counts["new" if isNew else "update"] -= 1
                counts["error"] += 1
                log.warning("  %s: deploy failed and was undone: %s", acc, e)

    byRelease = collections.Counter(r for _, r, status, _ in rows
                                    if status != "excluded")
    verb = "would change" if dryRun else "changed"
    for acc, release, status, detail in rows:
        if status != "unchanged":
            print(f"{acc}\trelease {release}\t{status}\t{detail}")
    print(f"\n{len(rows)} GenArk hubs with EVA data. Newest release per hub: "
          + ", ".join(f"v{r}: {n}" for r, n in sorted(byRelease.items())))
    print(f"  {verb}: {counts['new']} new, {counts['update']} updated; "
          f"{counts['unchanged']} already up to date; "
          f"{counts['excluded']} excluded; {counts['error']} errors")
    if dryRun:
        print("Dry run: nothing was changed.")
        return
    if accs:
        log.info("Deployed only %s; the deploy record was not rewritten.",
                 ", ".join(sorted(accs)))
        return
    recordPath = os.path.join(OUTPUT_BASE, "genarkDeploy.tsv")
    with open(recordPath, "w") as f:
        f.write("accession\trelease\tstatus\tdetail\n")
        for row in rows:
            f.write("\t".join(str(x) for x in row) + "\n")
    log.info("Wrote %s", recordPath)
    if firstTime:
        log.info("%d hubs got contrib/%s for the first time. pushContrib.sh "
                 "finds hubs in the hgwdev listing made each evening "
                 "(devList.sh), so push them the next day.",
                 len(firstTime), GENARK_TRACK)
    log.info("Next: ~/kent/src/hg/utils/otto/genArk/pushContrib.sh %s "
             "<redmine #> beta|public", GENARK_TRACK)


def retireContrib(name, dryRun=False):
    """Remove the contrib/<name>/ dirs of an old versioned GenArk collection
    (evaSnp8, evaSnp9) from every hub that has one. Only symlinks are removed;
    a dir holding anything else is reported and left alone."""
    m = re.match(r"^evaSnp(\d+)$", name)
    if not m or int(m.group(1)) < FIRST_CONTRIB_RELEASE:
        raise SystemExit(f"retire-contrib: {name} is not a versioned GenArk "
                         f"EVA collection (evaSnp{FIRST_CONTRIB_RELEASE} or later)")
    root = contribReleaseRoot(m.group(1))
    removed = kept = 0
    for acc in sorted(os.listdir(root)):
        if not ACC_RE.match(acc):
            continue
        try:
            buildDir = genarkBuildDir(acc)
        except RuntimeError as e:
            log.warning("  %s", e)
            continue
        if buildDir is None:
            continue
        d = os.path.join(buildDir, "contrib", name)
        if not os.path.isdir(d) or os.path.islink(d):
            continue
        if not os.path.isdir(os.path.join(buildDir, "contrib", GENARK_TRACK)):
            log.warning("  %s: no contrib/%s yet, so %s stays", acc,
                        GENARK_TRACK, d)
            kept += 1
            continue
        entries = sorted(os.listdir(d))
        notLinks = [e for e in entries if not os.path.islink(os.path.join(d, e))]
        if notLinks:
            log.warning("  %s: %s holds files that are not symlinks (%s), "
                        "left alone", acc, d, ", ".join(notLinks))
            kept += 1
            continue
        print(f"{acc}\t{d}\t{len(entries)} links")
        if not dryRun:
            for e in entries:
                os.unlink(os.path.join(d, e))
            os.rmdir(d)
        removed += 1
    verb = "would remove" if dryRun else "removed"
    print(f"\n{verb} contrib/{name} on {removed} hubs; {kept} left alone")
    if removed:
        print(f"Until their hub files are rebuilt, these hubs' hub.txt files "
              f"still name contrib/{name}/ (hgwdev only; the RR keeps its "
              f"copy). Rebuild them in the same sitting: pushContrib.sh "
              f"{GENARK_TRACK} <redmine #> beta|public.")
    if not dryRun and removed:
        log.info("Next: drop %s from betaGenArk.txt and publicGenArk.txt, then "
                 "rebuild and push those hubs' hub files (pushContrib.sh %s "
                 "does it for every hub that has the new track).",
                 name, GENARK_TRACK)


# --- Native: newest release on, per-db overrides ---

def nativeTrackName(release):
    """Release 3 was the first native release and has no number in its name."""
    return "evaSnp" if int(release) == 3 else f"evaSnp{release}"


def nativeReleasesByDb():
    """{db: sorted list of releases with a bigBed under /gbdb/<db>/bbi/}, plus
    a list of evaSnp*.bb links that do not resolve."""
    byDb = collections.defaultdict(list)
    broken = []
    for path in glob.glob(os.path.join(GBDB_BASE, "*", "bbi", "evaSnp*.bb")):
        m = re.match(r"^evaSnp(\d*)\.bb$", os.path.basename(path))
        if not m:
            continue
        if not os.path.exists(path):
            broken.append(path)
            continue
        db = path.split("/")[2]
        byDb[db].append(int(m.group(1)) if m.group(1) else 3)
    for db in byDb:
        byDb[db].sort()
    return byDb, sorted(broken)


TRACKDB_ROOT = os.path.expanduser("~/kent/src/hg/makeDb/trackDb")


def _evaSnpOverrides(raPath):
    """{trackName: 'on'|'off'} for 'track evaSnpN override' stanzas that set
    'parent evaSnpContainer on|off' in one trackDb .ra file."""
    found = {}
    if not os.path.exists(raPath):
        return found
    current = None
    with open(raPath) as f:
        for line in f:
            words = line.split()
            if not words:
                current = None
                continue
            if (len(words) == 3 and words[0] == "track"
                    and re.match(r"^evaSnp\d*$", words[1])
                    and words[2] == "override"):
                current = words[1]
            elif (current and len(words) == 3 and words[0] == "parent"
                    and words[1] == "evaSnpContainer"):
                found[current] = words[2]
    return found


def _sharedEvaSnpDefaults():
    """{trackName: 'on'|'off'} for the subtracks in the shared evaSnp.ra, as
    hgwdev sees them. A subtrack whose default is switched on hgwdev before
    the RR has two stanzas, one 'release alpha' and one 'release beta,public';
    the alpha one is used."""
    defaults = {}
    stanza = {}

    def finish():
        rel = stanza.get("release")
        if ("track" in stanza and "parent" in stanza
                and (rel is None or "alpha" in rel.split(","))):
            defaults[stanza["track"]] = stanza["parent"]
        stanza.clear()

    with open(os.path.join(TRACKDB_ROOT, "evaSnp.ra")) as f:
        for line in f:
            words = line.split()
            if not words:
                finish()
            elif words[0] == "track" and len(words) == 2:
                stanza["track"] = words[1]
            elif (words[0] == "parent" and len(words) == 3
                    and words[1] == "evaSnpContainer"):
                stanza["parent"] = words[2]
            elif words[0] == "release" and len(words) >= 2:
                stanza["release"] = "".join(words[1:])
    finish()
    return defaults


def nativeVisibility(write=False):
    """Show, and with write=True add, the per-db overrides that keep a db's
    newest EVA release on when that release is older than this one. Returns
    the number of problems left for a person to fix."""
    current = int(VERSION)
    problems = 0
    defaults = _sharedEvaSnpDefaults()
    for name, state in sorted(defaults.items()):
        want = "on" if name == TRACK_NAME else "off"
        if state != want:
            print(f"evaSnp.ra: {name} is {state}, should be {want}")
            problems += 1
    if TRACK_NAME not in defaults:
        print(f"evaSnp.ra: no {TRACK_NAME} subtrack yet")
        problems += 1

    byDb, _ = nativeReleasesByDb()
    added = 0
    for db in sorted(byDb):
        newest = byDb[db][-1]
        raDirs = glob.glob(os.path.join(TRACKDB_ROOT, "*", db))
        if len(raDirs) != 1:
            print(f"{db}: found {len(raDirs)} trackDb dirs, expected 1")
            problems += 1
            continue
        raPath = os.path.join(raDirs[0], "trackDb.ra")
        have = _evaSnpOverrides(raPath)
        want = {}
        if newest < current:
            want[nativeTrackName(newest)] = "on"
        for name, state in sorted(have.items()):
            if want.get(name) != state:
                print(f"{db}: remove 'track {name} override' / "
                      f"'parent evaSnpContainer {state}' from {raPath}")
                problems += 1
        for name, state in sorted(want.items()):
            if have.get(name) == state:
                continue
            if name in have:
                print(f"{db}: {raPath} already sets 'track {name} override' "
                      f"to {have[name]}; change it to {state} by hand")
                problems += 1
                continue
            stanza = (f"track {name} override\n"
                      f"parent evaSnpContainer {state}\n")
            if write:
                with open(raPath, "a") as f:
                    f.write(f"\n# {db} has no EVA release newer than "
                            f"{newest}, so keep that one on\n{stanza}")
                print(f"{db}: added to {raPath}:\n{stanza}")
                added += 1
            else:
                print(f"{db}: newest release is {newest}; add to "
                      f"{raPath}:\n{stanza}")
                problems += 1
    if write and added:
        print(f"Added {added} overrides. Rebuild trackDb for those dbs and "
              f"check them before committing.")
    return problems


def checkDeploy():
    """Check the GenArk links and the native files against what is on disk.
    Returns the number of problems found."""
    problems = 0
    current = int(VERSION)

    # GenArk
    byAcc = contribReleasesByAcc()
    ok = collections.Counter()
    for acc in sorted(byAcc):
        release = byAcc[acc][-1]
        try:
            buildDir = genarkBuildDir(acc)
        except RuntimeError as e:
            print(f"GenArk {acc}: {e}")
            problems += 1
            continue
        if buildDir is None:
            print(f"GenArk {acc}: no GenArk hub on this machine")
            problems += 1
            continue
        trackDir = os.path.join(buildDir, "contrib", GENARK_TRACK)
        if contribExcluded(acc, release):
            if os.path.exists(trackDir):
                print(f"GenArk {acc}: excluded but has {trackDir}")
                problems += 1
            continue
        if not os.path.isdir(trackDir):
            print(f"GenArk {acc}: not deployed (newest release {release})")
            problems += 1
            continue
        hubProblems = []
        gbdbContrib = os.path.join(GENARK_GBDB_BASE, genarkPath(acc), "contrib")
        if os.path.realpath(gbdbContrib) != os.path.realpath(
                os.path.join(buildDir, "contrib")):
            hubProblems.append(f"{gbdbContrib} does not lead to the build dir")
        for name, target in _contribLinkTargets(release, acc):
            path = os.path.join(trackDir, name)
            if not os.path.exists(path):
                hubProblems.append(f"{name} missing or broken")
            elif os.path.realpath(path) != os.path.realpath(target):
                hubProblems.append(f"{name} -> {os.path.realpath(path)}, "
                                   f"newest is release {release}")
        versionPath = os.path.join(trackDir, "version.txt")
        if os.path.exists(versionPath):
            with open(versionPath) as f:
                if f.read() != versionText(release):
                    hubProblems.append(f"version.txt does not say release {release}")
        tdbPath = os.path.join(trackDir, f"{GENARK_TRACK}.trackDb.txt")
        if not os.path.exists(tdbPath):
            hubProblems.append("no trackDb file")
        else:
            with open(tdbPath) as f:
                if f.read() != renderGenArkTrackDb(acc):
                    hubProblems.append("trackDb file differs from the template")
        if hubProblems:
            for p in hubProblems:
                print(f"GenArk {acc}: {p}")
            problems += len(hubProblems)
        else:
            ok[release] += 1
        if current not in byAcc[acc] and (current - 1) in byAcc[acc]:
            print(f"GenArk {acc}: had release {current - 1} but not "
                  f"{current}, keeps release {release} (info)")
    print("GenArk hubs checked OK, by release: "
          + (", ".join(f"v{r}: {n}" for r, n in sorted(ok.items())) or "none"))

    # Native
    byDb, broken = nativeReleasesByDb()
    for path in broken:
        print(f"native: {path} does not resolve")
        problems += 1
    haveCurrent = [db for db, rs in byDb.items() if current in rs]
    older = {db: rs[-1] for db, rs in byDb.items() if rs[-1] < current}
    dropped = [db for db, rs in byDb.items()
               if (current - 1) in rs and current not in rs]
    print(f"native dbs with {TRACK_NAME}: {len(haveCurrent)}; with only older "
          f"releases: {len(older)}")
    for db in sorted(dropped):
        print(f"native {db}: had release {current - 1} but not {current} (info)")
    problems += nativeVisibility(write=False)
    print(f"{problems} problems")
    return problems


# --- Description / trackDb writers (contrib only — native uses evaSnp.ra) ---

def loadOrganismNames():
    """GCA/GCF (and version-less) accession -> NCBI organism name."""
    return loadNcbiPairs()[1]


def parsePipelineLog(logPath):
    """Recover the result info dict from a per-assembly pipeline.log. Each
    "Processing:" line starts an attempt (another EVA candidate, or a full
    build after a rejected copy), and only the last attempt's lines count."""
    info = {}
    if not os.path.exists(logPath):
        return info
    with open(logPath, errors="replace") as f:
        for line in f:
            m = re.search(r"Processing: \s*\S+\s+(\S+)\s+\(<-(\S+?)\)?\s", line)
            if m:
                processDate = info.get("processDate")
                info.clear()
                if processDate:
                    info["processDate"] = processDate
                info["key"] = m.group(1)
                info["evaGca"] = m.group(2).rstrip(")")
                info["versionMismatch"] = " MM)" in line
                c = re.search(r"copied from (\S+)\s*$", line)
                if c:
                    info["copiedFrom"] = c.group(1)
            m = re.search(r"by_assembly/GCA_[^/]+/([^/]+)/", line)
            if m:
                info["species"] = m.group(1).replace("_", " ").capitalize()
            m = re.search(r"(https?://\S+/by_assembly/\S+\.vcf\.gz)\s*$", line)
            if m:
                info.setdefault("urls", []).append(m.group(1))
            m = re.search(r"chrom convert: \d+ mapped, (\d+) unmapped", line)
            if m:
                info["unmapped"] = int(m.group(1))
            m = re.search(r"copied (\d+) of (\d+) rows", line)
            if m:
                info["copiedRows"] = (int(m.group(1)), int(m.group(2)))
            m = re.search(r"final BED: (\d+) total, (\d+) annotated \(([0-9.]+)%\)",
                          line)
            if m:
                info["totalVariants"] = int(m.group(1))
                info["annotatedVariants"] = int(m.group(2))
                info["annotationPct"] = m.group(3)
            m = re.search(r"using gene track: (\S+)", line)
            if m:
                info["geneTrack"] = m.group(1)
            # sequences left out (Step 4b, or a copy), and the regions left
            # out where the assembly differs from EVA's (SEQUENCE_DIFF_TARGETS)
            m = (re.search(r"removed (\d+) variants on (\S.*?)\s*$", line)
                 or re.search(r"left out (\d+) rows on (\S+): ", line))
            if m and int(m.group(1)):
                info.setdefault("removedSeqs", []).append(
                    (int(m.group(1)), m.group(2).split(", ")))
            m = re.search(r"removed (\d+) variants in regions that differ from "
                          r"(\S+)", line)
            if m:
                info["regionsRemoved"] = (int(m.group(1)), m.group(2))
            m = re.search(r"vs the assembly: .* differ in (\d+) regions "
                          r"\((\d+) bp\)", line)
            if m:
                info["regionStats"] = (int(m.group(1)), int(m.group(2)))
            m = re.search(r"itemCount: ([0-9,]+)", line)
            if m:
                info["itemCount"] = m.group(1).replace(",", "")
            m = re.search(r"chromCount: (\d+)", line)
            if m:
                info["chromCount"] = m.group(1)
            m = re.match(r"(\d{4}-\d{2}-\d{2})", line)
            if m and "processDate" not in info:
                info["processDate"] = m.group(1)
    return info


def _removedNote(removedSeqs, sourceBuild=None):
    """The description page's sentence on the sequences whose variants were
    left out, from parsePipelineLog's removedSeqs; sourceBuild names the
    build a copy left them out in."""
    if not removedSeqs:
        return ""
    n = sum(count for count, _ in removedSeqs)
    names = [f"<code>{html.escape(name)}</code>"
             for _, seqs in removedSeqs for name in seqs]
    seqs = (names[0] if len(names) == 1
            else ", ".join(names[:-1]) + " and " + names[-1])
    one = len(names) == 1
    why = (f"EVA's data for {'this sequence' if one else 'these sequences'} is "
           f"on a different version of {'it' if one else 'them'}, so the "
           f"positions would be wrong")
    if sourceBuild:
        return (f"\n<p>{n:,} variants that the {html.escape(sourceBuild)} "
                f"build left out on {seqs} are left out here too: {why}.</p>")
    return f"\n<p>{n:,} variants on {seqs} were left out: {why}.</p>"


def _renderDescriptionHtml(target, info):
    """Build the per-assembly contrib description.html."""
    acc = target.key
    evaGca = info.get("evaGca", target.evaGca)
    # NCBI's organism name is properly spelled; the name taken from EVA's
    # download path (lower case, no punctuation) only fills in when NCBI's
    # summary lacks the accession.
    species = html.escape(loadOrganismNames().get(evaGca)
                          or info.get("species") or "Unknown")
    # The bigBed's item count is what the track shows; totalVariants is the
    # count before validateFinalBed drops rows, so it is only a fallback.
    totalVariants = int(info.get("itemCount") or info.get("totalVariants") or 0)
    geneTrack = info.get("geneTrack", "none")
    geneTrackDisplay = geneTrack if geneTrack != "none" else "none (no gene models)"
    processDate = info.get("processDate") or datetime.date.today().isoformat()
    chromCount = info.get("chromCount", "?")
    copyNote = ""
    if info.get("copiedFrom"):
        copyNote = (
            f"\n<p>The variants and their predicted consequences were "
            f"converted from the {info['copiedFrom']} build of the same EVA "
            f"data, which has the same sequence; only the sequence names "
            f"were translated.</p>")
    mismatchNote = ""
    if info.get("versionMismatch", target.versionMismatch):
        mismatchNote = (
            f"\n<p><b>Note:</b> The EVA data is for <code>{evaGca}</code>, "
            f"another version of the GenArk assembly <code>{acc}</code>. "
            f"Variants are shown on the sequences the two versions share, at "
            f"the same positions.</p>")
    removedNote = _removedNote(info.get("removedSeqs", []))
    # Variants on sequences with no counterpart in this assembly. A copy also
    # misses those its source left out, and its own untranslated rows (the
    # rows its "left out" lines name are in removedNote already).
    unmatched = info.get("unmapped", 0)
    if info.get("copiedFrom"):
        src = info["copiedFrom"]
        srcLog = os.path.join(CONTRIB_DIR if src.startswith(("GCA_", "GCF_"))
                              else OUTPUT_BASE, src, "pipeline.log")
        srcInfo = parsePipelineLog(srcLog)
        removedNote += _removedNote(srcInfo.get("removedSeqs", []), src)
        kept, copyTotal = info.get("copiedRows", (0, 0))
        unmatched = (srcInfo.get("unmapped", 0) + copyTotal - kept
                     - sum(n for n, _ in info.get("removedSeqs", [])))
    if unmatched > 0:
        removedNote += (
            f"\n<p>{unmatched:,} variants in EVA's data are on sequences that "
            f"could not be matched to this assembly and were left out.</p>")
    if info.get("regionsRemoved"):
        n, regionsGca = info["regionsRemoved"]
        regions, bp = info.get("regionStats", (0, 0))
        where = (f"{regions:,} regions ({bp / 1e6:.1f} Mb)" if regions
                 else "the regions")
        removedNote += (
            f"\n<p>{n:,} variants were left out because they lie in {where} "
            f"where the sequence of this assembly differs from "
            f"<code>{regionsGca}</code>, the assembly EVA's data is on; their "
            f"positions there would be wrong.</p>")

    exChrom, exStart, exEnd = _exampleRange(os.path.join(target.workDir,
                                                         f"{TRACK_NAME}.bb"))
    hubUrl = f"https://hgdownload.soe.ucsc.edu/hubs/{genarkPath(acc)}"
    bbUrl = f"{hubUrl}/contrib/{GENARK_TRACK}/{GENARK_TRACK}.bb"
    apiExample = bbExample = ""
    if exChrom:   # no examples when the bigBed cannot be read
        apiExample = (f", for example\n<tt>https://api.genome.ucsc.edu/getData/"
                      f"track?genome={acc};track={GENARK_TRACK};chrom={exChrom};"
                      f"start={exStart};end={exEnd}</tt>")
        bbExample = (f" For example:\n<tt>bigBedToBed {bbUrl} -chrom={exChrom} "
                     f"-start={exStart} -end={exEnd} stdout</tt>")
    kentUrl = "https://github.com/ucscGenomeBrowser/kent"
    return f"""\
<h2>Build information</h2>
<table cellpadding='2' cellspacing='0' border='1' style='border-collapse:collapse;'>
<tr><td><b>GenArk assembly</b></td><td>{acc}</td></tr>
<tr><td><b>EVA source assembly</b></td><td>{evaGca}</td></tr>
<tr><td><b>Organism</b></td><td><em>{species}</em></td></tr>
<tr><td><b>Total variants</b></td><td>{totalVariants:,}</td></tr>
<tr><td><b>Gene model</b></td><td>{geneTrackDisplay}</td></tr>
<tr><td><b>Sequences</b></td><td>{chromCount}</td></tr>
<tr><td><b>Processed</b></td><td>{processDate}</td></tr>
<tr><td><b>EVA release</b></td><td>{VERSION}</td></tr>
</table>
{mismatchNote}{removedNote}

<h2>Description</h2>
<p>
This track contains mappings of single nucleotide variants and small
insertions and deletions (indels) from the European Variation Archive
(<a href="https://www.ebi.ac.uk/eva/" target="_blank">EVA</a>) Release {VERSION}
for the <em>{species}</em> {acc} assembly. The track always shows the most
recent EVA release available for this assembly.
</p>

<h2>Interpreting and configuring the graphical display</h2>
<p>
Variants are shown as single tick marks at most zoom levels. When viewing the
track at or near base-level resolution, the displayed width corresponds to the
width of the variant in the reference sequence. Insertions are indicated by a
single tick mark between two nucleotides; single nucleotide variants are
displayed as one base wide; multiple-nucleotide variants span two or more
bases. Display automatically collapses to dense when more than 100k variants
are in view. When the window exceeds 250k bp the display switches to density
graph mode.
</p>

<h3>Mouse-over</h3>
<p>
Mousing over an item shows the ucscClass (consequence from the
<a target="_blank" href="/cgi-bin/hgVai">Variant Annotation Integrator</a>) and
the aaChange when available, in HGVS.p form. Each variant shows its single most
severe consequence, and the amino acid change for that consequence when there
is one.
</p>
<p>
The gene model used for functional annotation of this assembly was
<b>{geneTrackDisplay}</b>.
</p>

<h3>Track colors</h3>
<p>
Variants are colored by the most potentially deleterious functional effect:
</p>
<table cellpadding='2'>
<tr><td style="background-color: red">&nbsp;&nbsp;</td><td>Protein-altering variants and splice site variants</td></tr>
<tr><td style="background-color: green">&nbsp;&nbsp;</td><td>Synonymous codon variants</td></tr>
<tr><td style="background-color: blue">&nbsp;&nbsp;</td><td>Non-coding transcript or UTR variants</td></tr>
<tr><td style="background-color: black">&nbsp;&nbsp;</td><td>Intergenic and intronic variants</td></tr>
</table>

<h3>Sequence Ontology (SO) variant classes</h3>
<p>Variants are classified by EVA into the following Sequence Ontology terms:</p>
<ul>
  <li><b>SNV</b> &mdash; single nucleotide variant.</li>
  <li><b>deletion</b> &mdash; one or more nucleotides deleted (Ref = GA, Alt = G).</li>
  <li><b>insertion</b> &mdash; one or more nucleotides inserted (Ref = G, Alt = GT).</li>
  <li><b>indel</b> &mdash; reference and alternate alleles differ in length and content.</li>
  <li><b>MNV</b> &mdash; multiple nucleotide variant (Ref = AA, Alt = GC).</li>
  <li><b>sequence_alteration</b> &mdash; generic class for uncharacterized variants.</li>
</ul>

<h2>Methods</h2>
<p>
Data were downloaded from the European Variation Archive
<a href="https://ftp.ebi.ac.uk/pub/databases/eva/rs_releases/release_{VERSION}/by_assembly/" target="_blank">release {VERSION}</a>
<code>current_ids.vcf.gz</code> file for assembly {evaGca}.
Chromosome names were converted to the assembly's native naming convention
using GenArk chromAlias tables. Variants were passed through the
<a target="_blank" href="/cgi-bin/hgVai">Variant Annotation Integrator</a>
using <b>{geneTrackDisplay}</b> gene models to predict consequence.
</p>{copyNote}
<p>
The build steps are recorded in the
<a href="{kentUrl}/blob/master/src/hg/makeDb/doc/evaSnp{VERSION}.txt"
target="_blank">makedoc</a>, and the build script is in
<a href="{kentUrl}/tree/master/src/hg/makeDb/scripts/evaSnp"
target="_blank">makeDb/scripts/evaSnp</a>.
</p>

<h2>Data access</h2>
<p>
The data can be explored interactively with the
<a href="../cgi-bin/hgTables?hgta_track={GENARK_TRACK}">Table Browser</a> or the
<a href="../cgi-bin/hgIntegrator">Data Integrator</a> and exported from there
to spreadsheet or tab-separated tables. From scripts, the data can be
accessed through our <a href="https://api.genome.ucsc.edu" target="_blank">API</a>
as track <tt>{GENARK_TRACK}</tt>{apiExample}.
</p>
<p>
The bigBed file is <tt>{GENARK_TRACK}.bb</tt> on our
<a href="{hubUrl}/contrib/{GENARK_TRACK}/" target="_blank">download server</a>.
Individual regions or the whole file can be extracted with our tool
<tt>bigBedToBed</tt>, which can be compiled from the source code or downloaded
as a precompiled binary for your system from
<a href="https://hgdownload.soe.ucsc.edu/downloads.html#utilities_downloads"
target="_blank">our utilities page</a>.{bbExample}
</p>

<h2>Credits</h2>
<p>
Produced from the
<a target="_blank" href="https://www.ebi.ac.uk/eva/">European Variation Archive release {VERSION}</a>
data. Consequences were predicted using UCSC's Variant Annotation Integrator
and <b>{geneTrackDisplay}</b> gene models.
</p>

<h2>References</h2>
<p>
Cezard T, Cunningham F, Hunt SE, Koylass B, Kumar N, Saunders G, Shen A,
Silva AF, Tsukanov K, Venkataraman S <em>et al.</em>
<a href="https://doi.org/10.1093/nar/gkab960" target="_blank">The European
Variation Archive: a FAIR resource of genomic variation for all species</a>.
<em>Nucleic Acids Res.</em> 2021. PMID:
<a href="https://pubmed.ncbi.nlm.nih.gov/34718739/" target="_blank">34718739</a>.
</p>
<p>
Hinrichs AS, Raney BJ, Speir ML, Rhead B, Casper J, Karolchik D, Kuhn RM,
Rosenbloom KR, Zweig AS, Haussler D, Kent WJ.
<a href="https://academic.oup.com/bioinformatics/article/32/9/1430/1744314/" target="_blank">UCSC
Data Integrator and Variant Annotation Integrator</a>.
<em>Bioinformatics</em>. 2016;32(9):1430-2. PMID:
<a href="https://www.ncbi.nlm.nih.gov/pubmed/26740527" target="_blank">26740527</a>.
</p>
"""


def writeContribAssemblyFiles(target, info=None):
    """Write per-assembly trackDb.txt, description.html and version.txt for a
    contrib build.

    `info` is the result dict from processOne(). When None (e.g. invoked at
    deploy-time on a previously-completed build), the function recovers what
    it can from pipeline.log.
    """
    asmDir = target.workDir
    bbFile = os.path.join(asmDir, f"{TRACK_NAME}.bb")
    if not os.path.exists(bbFile):
        return
    logInfo = parsePipelineLog(os.path.join(asmDir, "pipeline.log"))
    if info is None:
        info = logInfo
    else:
        # what was left out is known only from the log
        info = dict(info, **{key: logInfo[key] for key in
                             ("removedSeqs", "regionsRemoved", "regionStats")
                             if key in logInfo})
    # Per-assembly trackDb.txt uses the standalone QA hub layout (relative
    # paths). The GenArk stanza is written per hub by deploy contrib.
    _writeIfChanged(os.path.join(asmDir, "trackDb.txt"),
                    STANDALONE_TRACKDB_TEMPLATE)
    _writeIfChanged(os.path.join(asmDir, "description.html"),
                    _renderDescriptionHtml(target, info))
    writeVersionFile(VERSION, target.key)


def _tmpNameFor(path):
    """Temp name for replacing `path` with one rename. Inside a hub's
    contrib/<track>/ the temp goes one level up: the GenArk push copies that
    directory with rsync -L and no --delete, so a leftover temp there would
    reach the RR and never leave."""
    folder = os.path.dirname(path)
    if os.path.basename(folder) == GENARK_TRACK and \
            os.path.basename(os.path.dirname(folder)) == "contrib":
        folder = os.path.dirname(folder)
    return os.path.join(folder, f".{os.path.basename(path)}.{os.getpid()}.tmp")


def _writeIfChanged(path, text):
    """Write `text` to `path` unless it already holds exactly that. Files on
    GenArk hubs are pushed when their modification time changes, so an
    unchanged file is left alone. Returns True if the file was written."""
    if os.path.exists(path):
        with open(path, errors="replace") as f:
            if f.read() == text:
                return False
    tmp = _tmpNameFor(path)
    try:
        with open(tmp, "w") as f:
            f.write(text)
        os.replace(tmp, path)
    finally:
        if os.path.exists(tmp):
            os.remove(tmp)
    return True


def writeVersionFile(release, acc):
    """Make sure version.txt in a release's per-assembly dir names that
    release. Returns True if it had to be written."""
    path = os.path.join(contribReleaseDir(release, acc), "version.txt")
    return _writeIfChanged(path, versionText(release))


def rewritePages():
    """Rewrite description.html and version.txt for every completed contrib
    build of this release from its pipeline.log, without rebuilding data."""
    if not os.path.isdir(CONTRIB_DIR):
        log.warning("No contrib dir at %s — nothing to do", CONTRIB_DIR)
        return
    done = 0
    for acc in sorted(os.listdir(CONTRIB_DIR)):
        if not ACC_RE.match(acc):
            continue
        asmDir = os.path.join(CONTRIB_DIR, acc)
        if not os.path.exists(os.path.join(asmDir, f"{TRACK_NAME}.bb")):
            continue
        info = parsePipelineLog(os.path.join(asmDir, "pipeline.log"))
        if info.get("key") != acc or not info.get("evaGca"):
            log.warning("  %s: pipeline.log does not name this build, skipped",
                        acc)
            continue
        target = AssemblyTarget("contrib", info["evaGca"], acc,
                                versionMismatch=info.get("versionMismatch",
                                                         False),
                                genarkAcc=acc)
        writeContribAssemblyFiles(target, info)
        done += 1
    log.info("Rewrote description.html and version.txt for %d builds in %s",
             done, CONTRIB_DIR)


# --- CLI ---

def main():
    parser = argparse.ArgumentParser(
        description="Build EVA SNP tracks (native + GenArk contrib) for one "
                    "EVA release")
    parser.add_argument("--release", required=True, type=int,
                        help="EVA release number, e.g. 10")
    sub = parser.add_subparsers(dest="cmd", required=True)

    pClassify = sub.add_parser("classify",
                               help="print three-bucket assembly report")
    pClassify.add_argument("-v", "--verbose", action="store_true")

    pBuild = sub.add_parser("build", help="run per-assembly pipeline")
    pBuild.add_argument("target",
                        help="'all', or UCSC db names and GenArk accessions "
                             "separated by commas")
    pBuild.add_argument("-j", "--parallel", type=int, default=1)
    pBuild.add_argument("-v", "--verbose", action="store_true")

    pDeploy = sub.add_parser("deploy", help="deploy completed builds")
    pDeploy.add_argument("which", choices=["native", "contrib", "all"])
    pDeploy.add_argument("--dry-run", action="store_true",
                         help="contrib: show what would change, change nothing")
    pDeploy.add_argument("--acc", action="append",
                         help="contrib: deploy only this GenArk accession "
                              "(repeatable), e.g. for a pilot")
    pDeploy.add_argument("-v", "--verbose", action="store_true")

    pReport = sub.add_parser("report",
                             help="(re)generate the per-assembly match-rate "
                                  "TSV from current state on disk")
    pReport.add_argument("-v", "--verbose", action="store_true")

    pHub = sub.add_parser("hub",
                          help="write hub.txt + genomes.txt + documentation.html "
                               "for the standalone contributed-tracks hub")
    pHub.add_argument("-v", "--verbose", action="store_true")

    pPages = sub.add_parser("pages",
                            help="rewrite each GenArk build's description.html "
                                 "and version.txt from its pipeline.log")
    pPages.add_argument("-v", "--verbose", action="store_true")

    pCheck = sub.add_parser("check",
                            help="check the GenArk links and native files on "
                                 "disk; exit 1 if anything is wrong")
    pCheck.add_argument("-v", "--verbose", action="store_true")

    pVis = sub.add_parser("visibility",
                          help="list the native per-db overrides needed so each "
                               "db shows its newest release")
    pVis.add_argument("--write", action="store_true",
                      help="append the missing overrides to each db's "
                           "trackDb.ra")
    pVis.add_argument("-v", "--verbose", action="store_true")

    pRetire = sub.add_parser("retire-contrib",
                             help="remove an old versioned GenArk collection's "
                                  "contrib/<name> dirs (e.g. evaSnp8)")
    pRetire.add_argument("name")
    pRetire.add_argument("--dry-run", action="store_true")
    pRetire.add_argument("-v", "--verbose", action="store_true")

    args = parser.parse_args()
    logging.basicConfig(
        level=logging.DEBUG if getattr(args, "verbose", False) else logging.INFO,
        format="%(asctime)s %(levelname)s %(message)s",
        datefmt="%Y-%m-%d %H:%M:%S",
    )
    if args.release < 9:
        parser.error("--release must be 9 or later; release 8 and earlier "
                     "were built with their own scripts")
    setRelease(args.release)
    if VERSION not in SKIP_KEYS_BY_RELEASE:
        log.info("No SKIP_KEYS entry for release %s, skipping nothing", VERSION)

    if args.cmd == "classify":
        nativeT, contribT, skip = buildMatchList()
        print("=" * 80)
        print(f"EVA Release {VERSION} discovery — three-bucket classification")
        print("=" * 80)
        print(f"\nNative ({len(nativeT)} assemblies — /gbdb deployment):")
        for t in nativeT:
            mm = " *MM" if t.versionMismatch else ""
            print(f"  {t.key:<12} <- {t.evaGca}{mm}")
        print(f"\nContrib ({len(contribT)} assemblies — GenArk hub deployment):")
        for t in contribT:
            mm = " *MM" if t.versionMismatch else ""
            print(f"  {t.key:<25} <- {t.evaGca}{mm}")
        print(f"\nSkipped ({len(skip)} EVA assemblies with no matching UCSC/GenArk):")
        for evaGca, reason in skip[:25]:
            print(f"  {evaGca:<25} {reason}")
        if len(skip) > 25:
            print(f"  ... and {len(skip) - 25} more")
        return

    if args.cmd in ("build", "deploy", "pages", "retire-contrib"):
        os.makedirs(OUTPUT_BASE, exist_ok=True)
        runLock = fileLock(os.path.join(OUTPUT_BASE, ".evaSnp.lock"), wait=False)
        runLock.__enter__()

    if args.cmd == "build":
        nativeT, contribT, _ = buildMatchList()
        allT = nativeT + contribT
        if args.target == "all":
            runBuild(allT, max(1, args.parallel), args.verbose)
        else:
            wanted = set(args.target.split(","))
            # A name that is a target's own key selects only that target;
            # otherwise it is an EVA accession and selects its targets.
            keys = {t.key for t in allT}
            match = [t for t in allT if t.key in wanted
                     or (t.evaGca in wanted and t.evaGca not in keys)]
            unknown = wanted - {t.key for t in match} - {t.evaGca for t in match}
            if unknown:
                log.error("not in the match list: %s", ", ".join(sorted(unknown)))
                sys.exit(1)
            runBuild(match, max(1, args.parallel), args.verbose,
                     reportTargets=allT, planTargets=allT)
        return

    if args.cmd == "deploy":
        if args.which in ("native", "all"):
            log.info("Deploying native...")
            nativeT, _, _ = buildMatchList()
            deployNative(nativeT, dryRun=args.dry_run)
        if args.which in ("contrib", "all"):
            log.info("Deploying contrib...")
            deployContrib(dryRun=args.dry_run, accs=args.acc)
        return

    if args.cmd == "report":
        nativeT, contribT, _ = buildMatchList()
        writeBuildReport(nativeT + contribT)
        return

    if args.cmd == "hub":
        writeStandaloneHub()
        return

    if args.cmd == "pages":
        rewritePages()
        return

    if args.cmd == "check":
        sys.exit(1 if checkDeploy() else 0)

    if args.cmd == "visibility":
        sys.exit(1 if nativeVisibility(write=args.write) else 0)

    if args.cmd == "retire-contrib":
        retireContrib(args.name, dryRun=args.dry_run)
        return


if __name__ == "__main__":
    main()
