#!/usr/bin/env python3
"""Convert the HumCFS fragile sites to an hg38 bed9+ file.

HumCFS (Kumar et al. 2019) gives a cytoband and coordinates for each of its 125 sites. The
paper says hg38, but the coordinates are mostly hg19 cytoband boundaries (chromosome ends are the
hg19 lengths) and contain typos, and the BED download disagrees with the website for 10 sites.
So the positions are rebuilt here:
- by default, a site gets the hg38 extent of its cytoband name, the way the paper defines sites
  that were not cloned at the molecular level
- a site whose coordinates are not cytoband boundaries (literature coordinates) and overlap its
  stated band in hg19 keeps them, lifted from hg19 to hg38
- band names that are invalid or contradict HGNC and the HumCFS coordinates are fixed with
  the table BANDFIX below

Input is the per-gene tables of the HumCFS website (browse_*.html, one row per site and gene),
which hold every site with its cytoband, inducer and frequency.
usage: humcfsToBed.py <origDir> <hg19CytoBand> <hg38CytoBand> <hg19ToHg38.chain> <out.bed>
cytoBand files: chrom, start, end, name, without the empty-name rows.
"""

import collections
import os
import re
import subprocess
import sys
import tempfile

# site -> (band given by HumCFS, corrected band, reason). Applied only while HumCFS still
# has the wrong band, so a fixed HumCFS release passes through unchanged.
BANDFIX = {
    "FRA2F": ("2p21.3", "2q21.3", "p/q swapped; HGNC and the HumCFS coordinates have 2q21.3"),
    "FRA2G": ("2p31", "2q31", "p/q swapped; HGNC and the HumCFS coordinates have 2q31"),
    "FRA3D": ("3p25", "3q25", "p/q swapped; HGNC and the HumCFS coordinates have 3q25"),
    "FRA4B": ("4p12", "4q12", "p/q swapped; HGNC and the HumCFS coordinates have 4q12"),
    "FRA7G": ("7p31.2", "7q31.2", "p/q swapped; HGNC and the HumCFS coordinates have 7q31.2"),
    "FRA7H": ("7p32.3", "7q32.3", "p/q swapped; HGNC and the HumCFS coordinates have 7q32.3"),
    "FRA2L": ("2q22.3", "2p11.2", "HumCFS band copied from FRA2K; the HumCFS coordinates are 2p11.2"),
}

COLORS = {"Rare": "255,0,0", "Common": "0,0,255"}

# hg19 chromosome sizes: HumCFS uses them as the end of the last band
HG19SIZES = "/hive/data/genomes/hg19/chrom.sizes"

def parseSites(origDir):
    " return dict name -> dict with chrom, start, end (as given), band, inducer, frequency "
    sites = {}
    for freq in ["Common", "Rare", "NA"]:
        text = open(os.path.join(origDir, "browse_%s.html" % freq), errors="replace").read()
        for row in re.findall(r"<tr[^>]*>(.*?)</tr>", text, re.S):
            cells = [re.sub(r"<[^>]+>", "", c).strip() for c in re.findall(r"<td[^>]*>(.*?)</td>", row, re.S)]
            if len(cells) < 7 or not cells[0].startswith("Humcfs"):
                continue
            chromNum, name, loc, band, inducer, frequency = cells[1:7]
            start, end = [int(x) for x in loc.split("-")]
            site = dict(chrom="chr" + chromNum.replace("chromosome", ""), start=start, end=end,
                        loc=loc, band=band, inducer=inducer, frequency=frequency)
            # FRA21A is listed with six slightly different end coordinates (16400000-16400005);
            # keep the first, they are the same band
            if name in sites:
                old = sites[name]
                if (old["band"], old["inducer"], old["frequency"]) != (band, inducer, frequency):
                    sys.exit("conflicting rows for %s" % name)
                continue
            sites[name] = site
    return sites

def readCytoBand(fname):
    bands = collections.defaultdict(list)
    for line in open(fname):
        chrom, start, end, name = line.split()
        bands[chrom].append((int(start), int(end), name))
    return bands

def bandExtent(bands, chrom, band):
    " return (start, end) of a band name and all its sub-bands, e.g. q23.3 covers q23.31-q23.33 "
    hits = [(s, e) for s, e, n in bands[chrom]
            if n == band or (n.startswith(band) and (n[len(band)] == "." or "." in band))]
    if not hits:
        return None
    return min(h[0] for h in hits), max(h[1] for h in hits)

def isBandBoundary(x, chrom, hg19Sizes):
    " HumCFS band coordinates are multiples of 100 kb, +1 for 1-based starts, or the hg19 chrom end "
    return x % 100000 in (0, 1) or x == hg19Sizes[chrom]

def liftOver(regions, chain):
    " lift name -> (chrom, start, end) from hg19 to hg38, require one piece per region "
    with tempfile.TemporaryDirectory() as tmp:
        inBed, outBed, unmapped = [os.path.join(tmp, f) for f in ["in.bed", "out.bed", "unmapped"]]
        with open(inBed, "w") as f:
            for name, (chrom, start, end) in regions.items():
                f.write("%s\t%d\t%d\t%s\n" % (chrom, start, end, name))
        subprocess.run(["liftOver", "-minMatch=0.9", inBed, chain, outBed, unmapped], check=True,
                       stderr=subprocess.DEVNULL)
        lifted = {}
        for line in open(outBed):
            chrom, start, end, name = line.split()
            if name in lifted:
                sys.exit("liftOver split %s into several pieces" % name)
            lifted[name] = (chrom, int(start), int(end))
    missing = set(regions) - set(lifted)
    if missing:
        sys.exit("liftOver failed for %s" % ", ".join(sorted(missing)))
    return lifted

def main():
    if len(sys.argv) != 6:
        sys.exit(__doc__)
    origDir, hg19BandFile, hg38BandFile, chain, outFile = sys.argv[1:]
    sites = parseSites(origDir)
    hg19Bands = readCytoBand(hg19BandFile)
    hg38Bands = readCytoBand(hg38BandFile)
    hg19Sizes = {l.split()[0]: int(l.split()[1]) for l in open(HG19SIZES)}

    toLift = {}
    for name, s in sites.items():
        armBand = re.sub(r"^[0-9XY]+", "", s["band"])
        s["note"] = ""
        if name in BANDFIX and BANDFIX[name][0] == s["band"]:
            fixed, reason = BANDFIX[name][1:]
            s["note"] = "Cytoband %s changed to %s: %s" % (s["band"], fixed, reason)
            armBand = re.sub(r"^[0-9XY]+", "", fixed)
            s["usedBand"] = fixed
        else:
            s["usedBand"] = s["band"]
        s["armBand"] = armBand
        precise = not (isBandBoundary(s["start"], s["chrom"], hg19Sizes) and isBandBoundary(s["end"], s["chrom"], hg19Sizes))
        hg19Ext = bandExtent(hg19Bands, s["chrom"], armBand)
        if hg19Ext is None:
            sys.exit("%s: band %s not found in hg19" % (name, s["usedBand"]))
        if precise and s["start"] < s["end"] and s["start"] < hg19Ext[1] and s["end"] > hg19Ext[0]:
            toLift[name] = (s["chrom"], s["start"] - 1, s["end"])
        elif precise:
            if s["start"] >= s["end"]:
                problem = "HumCFS coordinates end before they start"
            else:
                problem = "HumCFS coordinates are outside of band %s" % s["usedBand"]
            s["note"] = (s["note"] + "; " if s["note"] else "") + problem + ", the band was used"

    lifted = liftOver(toLift, chain)

    rows = []
    counts = collections.Counter()
    for name, s in sites.items():
        if name in lifted:
            chrom, start, end = lifted[name]
            posSource = "literature coordinates lifted from hg19"
        else:
            ext = bandExtent(hg38Bands, s["chrom"], s["armBand"])
            if ext is None:
                sys.exit("%s: band %s not found in hg38" % (name, s["usedBand"]))
            chrom, (start, end) = s["chrom"], ext
            posSource = "cytoband"
        counts[posSource] += 1
        if s["note"]:
            counts["corrected or noted"] += 1
        rows.append((chrom, start, end, name, 0, ".", start, end, COLORS[s["frequency"]],
                     s["usedBand"], s["frequency"], s["inducer"], posSource, s["band"],
                     "%s:%s" % (s["chrom"], s["loc"]), s["note"]))

    rows.sort(key=lambda r: (r[0], r[1], r[2]))
    with open(outFile, "w") as out:
        for r in rows:
            out.write("\t".join(str(x) for x in r) + "\n")
    print("sites: %d; %s" % (len(rows), ", ".join("%s: %d" % kv for kv in sorted(counts.items()))))

if __name__ == "__main__":
    main()
