#!/usr/bin/env python3
""" Convert the Mitelman Database of Chromosome Aberrations and Gene Fusions in Cancer (tab-sep
table dump, mitelman_db.zip) to four BED files for bigBed tracks on hg38:
    mitelmanFusions.bed    gene fusions, one feature per partner gene, linked to each other
    mitelmanGenes.bed      rearranged genes with unknown partner (GENE+) and amplified genes (+GENE)
    mitelmanCnv.bed        gains and losses per case and clone, from CytoConverter (in the dump)
    mitelmanRecurrent.bed  recurrent structural aberrations per band and numerical aberrations
Genes are placed with the HGNC bigBed of the browser (Ensembl gene coordinates), via the
approved symbol, then previous symbols, then aliases. """

import sys, os, json, argparse, subprocess, urllib.parse
from collections import defaultdict, Counter, OrderedDict

# Okabe-Ito colors
BLUE = "0,114,178"
VERMILLION = "213,94,0"
GREEN = "0,158,115"
PURPLE = "204,121,167"
ORANGE = "230,159,0"

# symbols used by Mitelman that are not in the HGNC bigBed, not even as previous symbols,
# because HGNC renamed them after it was built
symbolFixes = {
    "IQCA1": "DRC11",
    "IQCD": "DRC10",
    "PALM2": "PALM2AKAP2",
}
# where the HGNC bigBed has no coordinates for the new symbol, from knownGene
extraGenes = {
    "DRC11": ("chr2", 236324146, 236507716, "+"),
    "DRC10": ("chr12", 113192308, 113221103, "-"),
}

warnCounts = Counter()

def warn(msg):
    warnCounts[msg] += 1

def readTable(fname):
    """ read a Mitelman .TXT.DATA file, return list of dicts. Some records contain an embedded
    newline, those lines are joined until the record has as many fields as the header. """
    rows = []
    with open(fname, encoding="latin-1") as fh:
        header = fh.readline().rstrip("\r\n").split("\t")
        n = len(header)
        buf = None
        for line in fh:
            line = line.rstrip("\r\n")
            if buf is not None:
                line = buf + " " + line
                buf = None
            fields = line.split("\t")
            if len(fields) < n:
                # KODER has short rows, the trailing empty fields are not written
                if fname.endswith("KODER.TXT.DATA"):
                    fields += [""] * (n - len(fields))
                else:
                    buf = line
                    continue
            if len(fields) > n:
                sys.exit("too many fields in %s: %s" % (fname, line))
            rows.append({k: v.strip() for k, v in zip(header, fields)})
        if buf is not None:
            sys.exit("incomplete last record in %s" % fname)
    return rows

def readKoder(inDir):
    """ return dicts code -> name for morphology and topography """
    morph, topo = {}, {}
    for r in readTable(os.path.join(inDir, "KODER.TXT.DATA")):
        if r["KodTyp"] == "MORPH":
            morph[r["Kod"]] = r["Benamning"]
        elif r["KodTyp"] == "TOP":
            topo[r["Kod"]] = r["Benamning"]
    return morph, topo

def stripAllSubtypes(name):
    return name.replace(" (all subtypes)", "").replace(" (all sites)", "")

class Diseases:
    """ morphology and topography codes to names """
    def __init__(self, inDir):
        self.morph, self.topo = readKoder(inDir)

    def morphName(self, code):
        if code not in self.morph:
            warn("unknown morphology code, shown as code")
            return code
        return self.morph[code]

    def group(self, code):
        """ the top level morphology group, e.g. Acute myeloid leukemia for 1101 """
        if code[:2] not in self.morph:
            warn("unknown morphology group")
            return "Unknown"
        return stripAllSubtypes(self.morph[code[:2]])

    def topoName(self, code):
        # MBCA has "0" for no topography in a few rows
        if not code or code == "0":
            return ""
        if code not in self.topo:
            warn("unknown topography code %s, shown as code" % code)
            return code
        return stripAllSubtypes(self.topo[code])

    def label(self, morph, topo):
        """ disease label, e.g. 'Adenocarcinoma, Lung' """
        s = self.morphName(morph)
        t = self.topoName(topo)
        return s + ", " + t if t else s

def readRefs(inDir):
    """ return dict refNo -> (abbreviation e.g. 'Park et al 2009', PMID) """
    refs = {}
    for r in readTable(os.path.join(inDir, "REF.TXT.DATA")):
        refs[r["RefNo"]] = (r["Abbreviation"], r["Pubmed"])
    return refs

def readHgnc(bbFile):
    """ return dict symbol -> (chrom, start, end, strand) and dicts prev/alias -> set of symbols.
    A symbol on a main chromosome wins over alt/fix sequences, chrX over chrY (PAR genes). """
    out = subprocess.run(["bigBedToBed", bbFile, "stdout"], check=True,
        stdout=subprocess.PIPE, universal_newlines=True).stdout
    locs = defaultdict(list)
    prev, alias = defaultdict(set), defaultdict(set)
    for line in out.splitlines():
        f = line.split("\t")
        chrom, start, end, strand, sym = f[0], int(f[1]), int(f[2]), f[5], f[9]
        locs[sym].append((chrom, start, end, strand))
        for p in f[18].split("|"):
            if p:
                prev[p.upper()].add(sym)
        for a in f[16].split("|"):
            if a:
                alias[a.upper()].add(sym)
    genes = {}
    for sym, ls in locs.items():
        main = [l for l in ls if "_" not in l[0]]
        if not main:
            # e.g. GSTT1, which hg38 has only on chr22_KI270879v1_alt
            main = ls
        main.sort(key=lambda l: (l[0] == "chrY", l[0], l[1]))
        genes[sym] = main[0]
    for sym, loc in extraGenes.items():
        genes.setdefault(sym, loc)
    return genes, prev, alias

class GeneMapper:
    def __init__(self, bbFile):
        self.genes, self.prev, self.alias = readHgnc(bbFile)
        self.upper = {s.upper(): s for s in self.genes}
        self.changed = Counter()
        self.missing = Counter()

    def find(self, sym):
        """ return (approved symbol, (chrom, start, end, strand)) or None """
        if sym in self.genes:
            return sym, self.genes[sym]
        new = None
        if sym in symbolFixes:
            new = symbolFixes[sym]
        elif sym.upper() in self.upper:
            # Mitelman writes e.g. C10ORF67, HGNC C10orf67
            new = self.upper[sym.upper()]
        elif len(self.prev.get(sym.upper(), ())) == 1:
            new = list(self.prev[sym.upper()])[0]
        elif len(self.alias.get(sym.upper(), ())) == 1:
            new = list(self.alias[sym.upper()])[0]
        if new is None or new not in self.genes:
            self.missing[sym] += 1
            return None
        if new.upper() != sym.upper():
            self.changed[(sym, new)] += 1
        return new, self.genes[new]

def region(chrom, start, end):
    return "%s:%d-%d" % (chrom, start + 1, end)

def locStr(chrom, start):
    return "%s %.1f Mb" % (chrom, start / 1e6)

def partnerQuery(chrom, start, end, name):
    """ hgTracks query string that shows the region and highlights the item. No comma: hgc splits
    urls fields on commas. """
    return "%s&hgFind.matches=%s" % (region(chrom, start, end), urllib.parse.quote(name, safe=""))

def topCounts(counter, n):
    """ 'a (3), b (2)' for the n most frequent, plus 'and k more' """
    items = counter.most_common()
    s = ", ".join("%s (%d)" % (k, v) for k, v in items[:n])
    if len(items) > n:
        s += ", and %d more" % (len(items) - n)
    return s

def shorten(s, maxLen):
    return s if len(s) <= maxLen else s[:maxLen - 3] + "..."

def jsonTable(header, rows):
    """ JSON for detailsDynamicTable: object of arrays, the first is the header. Keys are not
    integer-like so they keep their order. """
    d = OrderedDict()
    d["r0000"] = header
    for i, r in enumerate(rows):
        d["r%04d" % (i + 1)] = r
    return json.dumps(d, ensure_ascii=True)

def karyotype(r):
    return r.get("KaryLong") or r.get("KaryShort") or ""

class Entry:
    """ one row of the MBCA table: one investigation of one case or case series in one paper """
    def __init__(self, r, refs, dis):
        self.refNo = r["RefNo"]
        self.abbrev, self.pmid = refs.get(self.refNo, ("", ""))
        if self.refNo not in refs:
            warn("MBCA reference number not in REF table")
        self.morph = r["Morph"]
        self.topo = r["Topo"]
        self.disease = dis.label(self.morph, self.topo)
        self.group = dis.group(self.morph)
        self.kary = karyotype(r)

def entrySummary(entries):
    """ fields shared by fusions and genes: entry count, references, PMIDs, diseases,
    disease groups, JSON table of entries """
    refNos = sorted(set(e.refNo for e in entries), key=int)
    pmids = sorted(set(e.pmid for e in entries if e.pmid), key=int)
    diseases = Counter(e.disease for e in entries)
    groups = sorted(set(e.group for e in entries))
    rows = []
    for e in sorted(entries, key=lambda e: (int(e.refNo), e.disease)):
        rows.append([e.abbrev, e.pmid, e.disease, shorten(e.kary, 200)])
    table = jsonTable(["Reference", "PubMed", "Disease", "Karyotype"], rows)
    return {
        "entryCount": str(len(entries)),
        "refCount": str(len(refNos)),
        "pmids": ",".join(pmids),
        "diseases": "; ".join("%s (%d)" % (k, v) for k, v in diseases.most_common()),
        "diseaseTop": topCounts(diseases, 3),
        "groups": ",".join(groups),
        "_jsonEntries": table,
    }

def parseGeneField(geneField):
    """ split the MBCA gene field into (kind, value): ('fusion', [genes], amplified) or
    ('gene', gene, rearranged, amplified). Notation: A::B fusion, GENE+ rearranged gene with
    unknown partner, +GENE amplification (hsr, dmin, ring, giant marker). """
    out = []
    for item in geneField.split(","):
        item = item.strip()
        if not item:
            continue
        amp = item.startswith("+")
        rearr = item.endswith("+")
        core = item.strip("+")
        if "::" in item:
            if rearr:
                warn("fusion with trailing +, ignored the +")
            out.append(("fusion", core.split("::"), amp))
        elif amp or rearr:
            out.append(("gene", core, rearr, amp))
        else:
            warn("gene entry without :: or +, skipped")
    return out

def sideNames(n):
    """ names of the parts of a fusion of n genes """
    if n == 2:
        return ["5p", "3p"]
    return ["5p"] + ["mid%d" % i for i in range(1, n - 1)] + ["3p"]

sideLabels = {"5p": "5' partner", "3p": "3' partner"}

def sideLabel(side):
    return sideLabels.get(side, "middle partner")

def sideColor(side):
    return {"5p": BLUE, "3p": VERMILLION}.get(side, GREEN)

def makeFusions(mbca, refs, dis, mapper, outFname):
    """ write the fusion BED, return (fusions in input, fusions written, features written) """
    byFusion = defaultdict(list)   # fusion string -> list of Entry
    ampCount = Counter()
    for r in mbca:
        for item in parseGeneField(r["GeneShort"]):
            if item[0] != "fusion":
                continue
            fus = "::".join(item[1])
            byFusion[fus].append(Entry(r, refs, dis))
            if item[2]:
                ampCount[fus] += 1

    rows = []
    fusOk = 0
    for fus in sorted(byFusion):
        genes = fus.split("::")
        locs = [mapper.find(g) for g in genes]
        if None in locs:
            warn("fusion skipped, a partner gene has no coordinates")
            continue
        fusOk += 1
        entries = byFusion[fus]
        summ = entrySummary(entries)
        sides = sideNames(len(genes))
        parts = []
        for gene, (approved, loc), side in zip(genes, locs, sides):
            chrom, start, end, strand = loc
            parts.append((fus + "." + side, gene, approved, side, chrom, start, end, strand))
        for name, gene, approved, side, chrom, start, end, strand in parts:
            others = [p for p in parts if p[0] != name]
            links, moLinks = [], []
            for oName, oGene, _, oSide, oChrom, oStart, oEnd, _ in others:
                q = partnerQuery(oChrom, oStart, oEnd, oName)
                text = "%s (%s) %s" % (oGene, sideLabel(oSide), locStr(oChrom, oStart))
                links.append(q + "|" + text)
                moLinks.append('<a href="hgTracks?position=%s">%s</a>' %
                    (q.replace("&", "&amp;"), text))
            geneLabel = gene if gene == approved else "%s (HGNC: %s)" % (gene, approved)
            mo = ["<b>%s</b>, %s part (%s)" % (fus, gene, sideLabel(side)),
                "Fused to: " + ", ".join(moLinks),
                "Entries: %s in %s publications" % (summ["entryCount"], summ["refCount"]),
                "Diseases: " + summ["diseaseTop"]]
            if ampCount[fus]:
                mo.append("Amplified in %d entries" % ampCount[fus])
            rows.append([chrom, str(start), str(end), name, "0", strand, str(start), str(end),
                sideColor(side), fus, geneLabel, sideLabel(side), ",".join(links),
                summ["entryCount"], summ["refCount"], str(ampCount[fus]), summ["groups"],
                summ["diseases"], summ["pmids"], summ["_jsonEntries"], "<br>".join(mo)])
    writeBed(rows, outFname)
    return len(byFusion), fusOk, len(rows)

def makeGenes(mbca, refs, dis, mapper, outFname):
    """ write the BED of rearranged (GENE+) and amplified (+GENE) genes, one feature per gene and
    kind. Return (gene/kind pairs in input, features written). """
    byKey = defaultdict(list)
    for r in mbca:
        for item in parseGeneField(r["GeneShort"]):
            if item[0] != "gene":
                continue
            _, gene, rearr, amp = item
            if rearr:
                byKey[(gene, "Rearranged")].append(Entry(r, refs, dis))
            if amp:
                byKey[(gene, "Amplified")].append(Entry(r, refs, dis))
    rows = []
    for (gene, kind) in sorted(byKey):
        found = mapper.find(gene)
        if found is None:
            warn("gene entry skipped, gene has no coordinates")
            continue
        approved, (chrom, start, end, strand) = found
        name = gene + "+" if kind == "Rearranged" else "+" + gene
        summ = entrySummary(byKey[(gene, kind)])
        geneLabel = gene if gene == approved else "%s (HGNC: %s)" % (gene, approved)
        what = "rearranged, partner unknown" if kind == "Rearranged" else "amplified"
        mo = ["<b>%s</b>, %s" % (name, what),
            "Entries: %s in %s publications" % (summ["entryCount"], summ["refCount"]),
            "Diseases: " + summ["diseaseTop"]]
        color = ORANGE if kind == "Rearranged" else PURPLE
        rows.append([chrom, str(start), str(end), name, "0", strand, str(start), str(end), color,
            geneLabel, kind, summ["entryCount"], summ["refCount"], summ["groups"],
            summ["diseases"], summ["pmids"], summ["_jsonEntries"], "<br>".join(mo)])
    writeBed(rows, outFname)
    return len(byKey), len(rows)

def readChromSizes(fname):
    sizes = {}
    for line in open(fname):
        c, s = line.split()
        sizes[c] = int(s)
    return sizes

def makeCnv(inDir, refs, dis, chromSizes, outFname):
    """ one feature per CytoConverter gain or loss segment. Return (input rows, written). """
    cases = {(r["RefNo"], r["CaseNo"]): r for r in readTable(os.path.join(inDir, "CYTOGEN.TXT.DATA"))}
    karys = {(r["RefNo"], r["CaseNo"], r["InvNo"]): r
        for r in readTable(os.path.join(inDir, "CYTOVAL.TXT.DATA"))}
    rows = []
    cnv = readTable(os.path.join(inDir, "CYTOCONVERTED.TXT.DATA"))
    for r in cnv:
        chrom, start, end = r["Chr"], int(r["Start"]), int(r["End"])
        if chrom not in chromSizes:
            warn("CNV skipped, unknown chromosome")
            continue
        if end > chromSizes[chrom]:
            # a few rows end at the length of another chromosome, e.g. chr14 0-181538259 (chr5),
            # an error in CytoConverter, so the segment cannot be trusted
            warn("CNV skipped, end beyond chromosome end")
            continue
        if start >= end:
            warn("CNV skipped, empty")
            continue
        kind = r["Type"]
        if kind not in ("Gain", "Loss"):
            warn("CNV skipped, type not Gain or Loss")
            continue
        refNo, caseNo, invNo, clone = r["RefNo"], r["CaseNo"], r["InvNo"], r["Clone"]
        case = cases.get((refNo, caseNo))
        if case is None:
            warn("CNV case not in CYTOGEN, no disease")
            case = {"Morph": "", "Topo": "", "Sex": "", "Age": ""}
        abbrev, pmid = refs.get(refNo, ("", ""))
        k = karys.get((refNo, caseNo, invNo))
        kary = ""
        if k is None:
            warn("CNV investigation not in CYTOVAL, no karyotype")
        else:
            kary = k["CytoConvInput"] or karyotype(k)
        disease = dis.label(case["Morph"], case["Topo"]) if case["Morph"] else ""
        group = dis.group(case["Morph"]) if case["Morph"] else "Unknown"
        name = "%s/%s/%s/%s" % (refNo, caseNo, invNo, clone)
        sex = {"M": "male", "F": "female"}.get(case["Sex"], "")
        mo = ["<b>%s</b>, %s" % (kind, disease),
            "%s, case %s, investigation %s, clone %s" % (abbrev, caseNo, invNo, clone)]
        color = BLUE if kind == "Gain" else VERMILLION
        rows.append([chrom, str(start), str(end), name, "0", ".", str(start), str(end), color,
            kind, group, disease, abbrev, pmid, caseNo, invNo, clone, sex, case["Age"],
            kary, "<br>".join(mo)])
    rows.sort(key=lambda r: (r[0], int(r[1])))
    writeBed(rows, outFname)
    return len(cnv), len(rows)

def readBands(inDir, cytoBandFile):
    """ return dict band (e.g. 9q34) -> (chrom, start, end). p10 and q10, the centromere
    breakpoints, are the acen bands of the browser's cytoBand table. """
    bands = {}
    for r in readTable(os.path.join(inDir, "CYTOBANDS_HG38.TXT.DATA")):
        bands[r["cytoband_name"]] = (r["chromosome"], int(r["hg38_start"]), int(r["hg38_stop"]))
    for line in open(cytoBandFile):
        chrom, start, end, name, stain = line.rstrip("\n").split("\t")
        if stain == "acen":
            band = chrom.replace("chr", "") + name[0] + "10"
            bands.setdefault(band, (chrom, int(start), int(end)))
    return bands

def makeRecurrent(inDir, dis, chromSizes, bands, outFname):
    """ structural aberrations: one feature per aberration and band. Numerical aberrations: one
    feature per aberration, whole chromosome. Return (input rows, written). """
    recab = readTable(os.path.join(inDir, "RECAB.TXT.DATA"))
    # aberration -> band -> list of rows
    byAbn = defaultdict(lambda: defaultdict(list))
    for r in recab:
        band = r["Chromosome"] + r["Arm"] + r["Band"]
        byAbn[r["Abnormality"]][band].append(r)
    rows = []
    for abn in sorted(byAbn):
        bandRows = byAbn[abn]
        parts = []
        for band in sorted(bandRows):
            if band not in bands:
                warn("recurrent aberration band without coordinates, skipped")
                continue
            chrom, start, end = bands[band]
            parts.append((abn + "." + band, band, chrom, start, end))
        for name, band, chrom, start, end in parts:
            rs = bandRows[band]
            # the band rows of one aberration repeat the same morphology/topography rows
            byDis = OrderedDict()
            genes = set()
            types = set()
            for r in rs:
                byDis[(r["Morph"], r["Topo"])] = int(r["TotalCases"])
                for g in r["Gene"].split(","):
                    if g.strip():
                        genes.add(g.strip())
                types.add(r["Type"])
            if len(types) != 1:
                warn("recurrent aberration with both balanced and unbalanced type")
            kind = "Balanced" if "B" in types else "Unbalanced"
            total = sum(byDis.values())
            disCounts = Counter({dis.label(m, t): c for (m, t), c in byDis.items()})
            groups = sorted(set(dis.group(m) for m, t in byDis))
            tab = jsonTable(["Disease", "Cases"], [[d, str(c)] for d, c in disCounts.most_common()])
            others = [p for p in parts if p[0] != name]
            links, moLinks = [], []
            for oName, oBand, oChrom, oStart, oEnd in others:
                q = partnerQuery(oChrom, oStart, oEnd, oName)
                links.append(q + "|" + oBand)
                moLinks.append('<a href="hgTracks?position=%s">%s</a>' % (q.replace("&", "&amp;"), oBand))
            mo = ["<b>%s</b>, band %s, %s" % (abn, band, kind.lower()),
                "Cases: %d, %s" % (total, topCounts(disCounts, 3))]
            if moLinks:
                mo.append("Other bands: " + ", ".join(moLinks))
            if genes:
                mo.append("Genes: " + shorten(", ".join(sorted(genes)), 200))
            color = BLUE if kind == "Balanced" else ORANGE
            rows.append([chrom, str(start), str(end), name, "0", ".", str(start), str(end),
                color, abn, band, kind, str(total), ",".join(groups), ",".join(links),
                ",".join(sorted(genes)), tab, "<br>".join(mo)])

    recabnum = readTable(os.path.join(inDir, "RECABNUM.TXT.DATA"))
    byNum = defaultdict(list)
    for r in recabnum:
        byNum[(r["Chromosome"], r["Abnormality"])].append(r)
    for (chromNum, abn) in sorted(byNum):
        chrom = "chr" + chromNum
        if chrom not in chromSizes:
            warn("numerical aberration on unknown chromosome, skipped")
            continue
        rs = byNum[(chromNum, abn)]
        byDis = OrderedDict(((r["Morph"], r["Topo"]), int(r["TotalCases"])) for r in rs)
        total = sum(byDis.values())
        disCounts = Counter({dis.label(m, t): c for (m, t), c in byDis.items()})
        groups = sorted(set(dis.group(m) for m, t in byDis))
        tab = jsonTable(["Disease", "Cases"], [[d, str(c)] for d, c in disCounts.most_common()])
        kind = "Numerical gain" if abn.startswith("+") else "Numerical loss"
        mo = ["<b>%s</b>, %s" % (abn, kind.lower()),
            "Cases: %d, %s" % (total, topCounts(disCounts, 3))]
        color = GREEN if abn.startswith("+") else VERMILLION
        end = chromSizes[chrom]
        rows.append([chrom, "0", str(end), abn, "0", ".", "0", str(end), color, abn,
            chromNum, kind, str(total), ",".join(groups), "", "", tab, "<br>".join(mo)])
    rows.sort(key=lambda r: (r[0], int(r[1])))
    writeBed(rows, outFname)
    return len(recab), len(recabnum), len(rows)

def writeBed(rows, fname):
    with open(fname, "w") as ofh:
        for r in rows:
            for v in r:
                if "\t" in v or "\n" in v:
                    sys.exit("tab or newline in field: %s" % r)
            ofh.write("\t".join(r) + "\n")

def main():
    parser = argparse.ArgumentParser(description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("inDir", help="directory with the unzipped *.TXT.DATA files")
    parser.add_argument("outDir", help="directory for the BED files")
    parser.add_argument("--hgnc", default="/gbdb/hg38/hgnc/hgnc.bb")
    parser.add_argument("--chromSizes", default="/hive/data/genomes/hg38/chrom.sizes")
    parser.add_argument("--cytoBand", required=True,
        help="hg38 cytoBand table as tab-sep chrom, start, end, name, gieStain")
    args = parser.parse_args()

    dis = Diseases(args.inDir)
    refs = readRefs(args.inDir)
    mapper = GeneMapper(args.hgnc)
    chromSizes = readChromSizes(args.chromSizes)
    mbca = readTable(os.path.join(args.inDir, "MBCA.TXT.DATA"))
    out = lambda f: os.path.join(args.outDir, f)

    fusIn, fusOk, fusFeat = makeFusions(mbca, refs, dis, mapper, out("mitelmanFusions.bed"))
    print("Fusions: %d distinct in MBCA (%d rows), %d placed, %d features" %
        (fusIn, len(mbca), fusOk, fusFeat))
    genesIn, genesFeat = makeGenes(mbca, refs, dis, mapper, out("mitelmanGenes.bed"))
    print("Rearranged/amplified genes: %d gene/kind pairs, %d features" % (genesIn, genesFeat))
    cnvIn, cnvOut = makeCnv(args.inDir, refs, dis, chromSizes, out("mitelmanCnv.bed"))
    print("CNV: %d CYTOCONVERTED rows, %d features" % (cnvIn, cnvOut))
    bands = readBands(args.inDir, args.cytoBand)
    recIn, numIn, recOut = makeRecurrent(args.inDir, dis, chromSizes, bands,
        out("mitelmanRecurrent.bed"))
    print("Recurrent: %d RECAB rows, %d RECABNUM rows, %d features" % (recIn, numIn, recOut))

    for (old, new), n in sorted(mapper.changed.items()):
        print("symbol %s placed as HGNC %s (%d times)" % (old, new, n), file=sys.stderr)
    for sym, n in sorted(mapper.missing.items()):
        print("WARNING: no coordinates for symbol %s (%d times)" % (sym, n), file=sys.stderr)
    for msg, n in sorted(warnCounts.items()):
        print("WARNING: %s: %d" % (msg, n), file=sys.stderr)

main()
