#!/usr/bin/env python3
"""Convert the SSCV DB download files (variant and source TSVs) to a bed12+ file of the
novel splice junctions with all variant fields (sscv.as) and a decorator bed file that marks
the variant on each junction (sscvVariants.as).
Usage: sscvToBed.py variant.tsv source.tsv chrom.sizes outJunctions.bed outDecorations.bed

One row per SSCV DB variant in each file. Positions in the input are 1-based (Variant_ID is
chrom-pos-ref-alt like VCF). All splice-site positions (primary, matching, hijacked,
secondary) are the 1-based intron-edge bases: a donor position is the G of the GT, an
acceptor position the G of the AG. The strand is taken from the junction: a donor is at
the 5' end of an intron, an acceptor at the 3' end.

The junction feature has a 10 bp exon block on each side of the novel intron. For a cryptic
exon, it goes from the hijacked site to the matching site, with the cryptic exon as the
middle block, i.e. the two introns of the predicted transcript. When the novel junction
also skips the exon of the hijacked site (negative Distance_from_hijacked_SS), the exon
before the cryptic exon is not known: the feature is then the cryptic exon, the novel
intron and 10 bp of the matching exon. The variant always lies within its junction feature,
the decoration is a 1 bp block on the variant base.
"""
import sys, csv
from collections import defaultdict, Counter

# colors by predicted splicing consequence
colors = {
    "Partial exon loss": "255,0,0",
    "Exon extension": "0,0,255",
    "Cryptic exon inclusion": "0,107,27",
    "Ambiguous": "140,140,140",
}

# the variant, a 1 bp block decoration on the junction, labeled with the nucleotide change,
# one color for all, distinct from the four above
VAR_OUTLINE = "0,0,0"
VAR_FILL = "255,200,0"

sjLocNames = {
    "Start_codon_disruption1": "Start codon disruption",
    "Stop_codon_disruption1": "Stop codon disruption",
    "Non-coding": "Non-coding transcript",
}

maneNames = {"MANE_Select": "MANE Select", "MANE_Plus_Clinical": "MANE Plus Clinical",
             "unmatched_MANE": ""}

def na(s):
    " NA -> empty string "
    return "" if s == "NA" else s

FLANK = 10 # bp of exon drawn on the outer side of each intron

def junctionBlocks(sjStart, sjEnd, hijSs, secSs, primSs, chromSize, stats):
    """ return (chromStart, chromEnd, blockCount, blockSizes, blockStarts, crypticExon, crypticLen),
    0-based. All input positions are 1-based intron-edge bases. """
    if secSs is None:
        intronLeft, intronRight = sjStart, sjEnd
        exonBlocks = []
        crypticExon, crypticLen = "", ""
    else:
        # cryptic exon between the secondary and the primary novel site,
        # first intron from the hijacked to the secondary site
        lo, hi = min(secSs, primSs), max(secSs, primSs)
        crypticStart, crypticEnd = lo, hi - 1 # 0-based half-open: 1-based lo+1 .. hi-1
        if crypticEnd <= crypticStart:
            # one case in v1.2 (chr19-2096186-C-G): secondary and primary site adjacent
            stats["cryptic exon of length 0, drawn as junction only"] += 1
            return junctionBlocks(sjStart, sjEnd, hijSs, None, primSs, chromSize, stats)
        crypticExon = "%d-%d" % (crypticStart + 1, crypticEnd)
        crypticLen = str(crypticEnd - crypticStart)
        positions = sorted([sjStart, sjEnd, hijSs, secSs])
        if positions[1] == lo and positions[2] == hi:
            # usual case: the hijacked site is on the other side of the cryptic exon than the
            # matching site, draw both introns of the predicted transcript
            intronLeft, intronRight = positions[0], positions[3]
            exonBlocks = [(crypticStart, crypticEnd)]
        elif secSs < primSs == sjStart or secSs > primSs == sjEnd:
            # Distance_from_hijacked_SS < 0: the novel junction skips the exon of the hijacked
            # site (authors, 2026-12). The exon before the cryptic exon is not known, so the
            # feature starts or ends with the cryptic exon.
            stats["cryptic exon with exon skipping, drawn without the first intron"] += 1
            intronLeft, intronRight = sjStart, sjEnd
            if secSs < primSs:
                blocks = [(crypticStart, crypticEnd), (sjEnd, min(chromSize, sjEnd + FLANK))]
            else:
                blocks = [(max(0, sjStart - 1 - FLANK), sjStart - 1), (crypticStart, crypticEnd)]
            return blocksToBed(blocks) + (crypticExon, crypticLen)
        else:
            stats["cryptic exon not next to the novel junction, drawn as junction only"] += 1
            return junctionBlocks(sjStart, sjEnd, hijSs, None, primSs, chromSize, stats)

    # 1-based intron start intronLeft -> exon ends at 0-based intronLeft-1
    leftBlock = (max(0, intronLeft - 1 - FLANK), intronLeft - 1)
    rightBlock = (intronRight, min(chromSize, intronRight + FLANK))
    blocks = [leftBlock] + exonBlocks + [rightBlock]
    return blocksToBed(blocks) + (crypticExon, crypticLen)

def blocksToBed(blocks):
    " list of 0-based (start, end) -> (chromStart, chromEnd, blockCount, blockSizes, blockStarts) "
    start, end = blocks[0][0], blocks[-1][1]
    sizes = ",".join(str(e - s) for s, e in blocks)
    starts = ",".join(str(s - start) for s, e in blocks)
    return start, end, len(blocks), sizes, starts

def main():
    varFname, srcFname, sizesFname, juncFname, decFname = sys.argv[1:]
    juncOut = open(juncFname, "w")
    decOut = open(decFname, "w")
    chromSizes = dict(line.split()[:2] for line in open(sizesFname))

    # per variant: runs and projects from the source file
    runs = defaultdict(set)
    projects = defaultdict(list)
    for row in csv.DictReader(open(srcFname), delimiter="\t"):
        key = (row["Variant_ID"], row["SJ_key"])
        runs[key].add(row["Run_ID"])
        if row["Project_ID"] not in projects[key]:
            projects[key].append(row["Project_ID"])

    stats = Counter()
    seen = set()
    for row in csv.DictReader(open(varFname), delimiter="\t"):
        stats["input rows"] += 1
        varId = row["Variant_ID"]
        chrom, pos, ref, alt = varId.split("-")
        pos = int(pos)
        if chrom not in chromSizes:
            sys.exit("unknown chrom: " + varId)
        if pos > int(chromSizes[chrom]):
            sys.exit("variant beyond chrom end: " + varId)
        if varId in seen:
            sys.exit("duplicate variant ID: " + varId)
        seen.add(varId)

        sjChrom, sjRange = row["SJ_key"].split(":")
        sjStart, sjEnd = [int(x) for x in sjRange.split("-")]
        primSs = int(row["Primary_SS_pos"])
        motif = row["Motif_type"]
        if motif == "Donor":
            strand = "+" if primSs == sjStart else "-"
        elif motif == "Acceptor":
            strand = "+" if primSs == sjEnd else "-"
        else:
            sys.exit("unknown motif: " + motif)
        if primSs not in (sjStart, sjEnd):
            sys.exit("novel site not at a junction end: " + varId)

        key = (varId, row["SJ_key"])
        if key not in runs:
            stats["no rows in source file"] += 1

        splType = row["Predicted_splicing_type"]
        pfam = na(row["Protein_domain_URL"]).split("/")[-1]

        secSs = None
        if splType == "Cryptic exon inclusion":
            secSs = int(row["Secondary_SS_pos"])
        elif row["Secondary_SS_pos"] != "NA":
            sys.exit("secondary site but not a cryptic exon: " + varId)
        jStart, jEnd, blockCount, sizes, starts, crypticExon, crypticLen = \
            junctionBlocks(sjStart, sjEnd, int(row["Hijacked_SS_pos"]), secSs, primSs,
                int(chromSizes[chrom]), stats)
        if not jStart <= pos - 1 < jEnd:
            sys.exit("variant outside of its junction feature: " + varId)

        change = ref + ">" + alt
        bed = [chrom, jStart, jEnd, varId, 0, strand, jStart, jEnd, colors[splType],
            blockCount, sizes, starts,
            change,
            pos,
            row["Gene_ID"],
            row["Gencode_ID"],
            maneNames[row["MANE"]],
            row["Exon_number"],
            motif,
            splType,
            row["SJ_key"],
            (chrom + ":" + crypticExon) if crypticExon else "",
            crypticLen,
            primSs,
            int(row["Matching_SS_pos"]),
            int(row["Hijacked_SS_pos"]),
            na(row["Secondary_SS_pos"]),
            int(row["Distance_from_hijacked_SS"]),
            sjLocNames.get(row["SJ_location"], row["SJ_location"]),
            na(row["Inframe"]),
            na(row["PTC_generation"]),
            {"TRUE": "Yes", "FALSE": "No"}.get(row["NMD_sensitivity"], ""),
            na(row["Protein_change"]),
            na(row["Protein_change_short"]),
            na(row["Protein_description_change_mut"]),
            row["MaxEntScore_Ref"],
            row["MaxEntScore_Alt"],
            row["MaxEntScore_Diff"],
            int(row["Sample_count"]),
            len(runs[key]),
            ",".join(projects[key]),
            "" if row["gnomAD_AF"] in ("NA", "0.0") else "%.3g" % float(row["gnomAD_AF"]),
            na(row["ClinVar_ID"]),
            na(row["ClinVar_Sig"]).replace("_", " "),
            na(row["Protein_domain"]),
            pfam,
            na(row["Alu_repName"]),
            na(row["Alu_direction"]),
            na(row["Juncmut_primary_SS_in_Alu"]),
            na(row["Juncmut_secondary_SS_in_Alu"]),
            na(row["Mut_pos_in_Alu"]),
            varId + "@" + row["Gene_ID"],
        ]
        juncOut.write("\t".join([str(x) for x in bed]) + "\n")
        stats["output rows"] += 1

        # the variant, as a block decoration on its junction feature
        mouseOver = "<b>%s</b> %s, creates a %s site" % (row["Gene_ID"], change, motif.lower())
        dec = [chrom, pos - 1, pos, change, 0, strand, pos - 1, pos, VAR_OUTLINE, 1, 1, 0,
            "%s:%d-%d:%s" % (chrom, jStart, jEnd, varId), "block", VAR_FILL, "Ignored",
            mouseOver]
        decOut.write("\t".join([str(x) for x in dec]) + "\n")

    srcOnly = set(k[0] for k in runs) - seen
    stats["variants only in source file, not in variant file (skipped)"] = len(srcOnly)
    for k, v in stats.items():
        print(k, v, file=sys.stderr)

main()
