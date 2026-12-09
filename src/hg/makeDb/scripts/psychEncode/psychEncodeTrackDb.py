#!/usr/bin/env python3
"""Convert the trackDb.txt of the Weng lab PsychENCODE track hub
(https://users.wenglab.org/phanh/PsychENCODE/hub.txt) into a native hg38 trackDb .ra file.

- The three hub superTracks (PsychENCODE Phase I, II, III) are dropped. Their seven composites
  become children of the native superTrack psychEncode, which is written by hand in psychEncode.ra.
- Track names are prefixed with the composite name and reduced to [A-Za-z0-9_].
- Files under PASSTHROUGH_DIRS are not mirrored and keep a https URL to the Weng lab server, all
  others point to /gbdb/hg38/psychEncode/, with the same layout as the hub minus the data/ prefix.
- Settings that are the same for all subtracks are moved to the composite.

usage: psychEncodeTrackDb.py hubTrackDb.txt out.ra mirrorFileList.txt
"""
import io
import os
import re
import sys
from collections import OrderedDict

HUBURL = "https://users.wenglab.org/phanh/PsychENCODE/hg38/"
GBDB = "/gbdb/hg38/psychEncode/"

# the Mukamel 2024 methylation files are 13 TB, they stay on the Weng lab server
PASSTHROUGH_DIRS = ["data/Mukamel_2024/"]

# number of subtracks that are switched on by default in each composite, in hub order
DEFAULT_ON = 4

HUB_SUPERTRACKS = {"PsychENCODE-PEC1-tracks", "PsychENCODE-PEC2-tracks", "PsychENCODE-PEC3-tracks"}

# hub composite -> (native name, shortLabel, longLabel)
COMPOSITES = OrderedDict([
    ("bulk-RNA-seq-signal", ("psychEncodeBulkRna", "PEC1 Bulk RNA-seq",
        "PsychENCODE Phase I: Signal from Individual Bulk RNA-seq Experiments")),
    ("ChIP-seq-signal-peaks", ("psychEncodeChip", "PEC1 ChIP-seq",
        "PsychENCODE Phase I Capstone: Peaks and Signal from Individual ChIP-seq Experiments")),
    ("bulk-ATAC-seq-signal-peaks", ("psychEncodeBulkAtac", "PEC1 Bulk ATAC-seq",
        "PsychENCODE Phase I Capstone: Peaks and Signal from Individual Bulk ATAC-seq Experiments")),
    ("snRNA-pseudobulk-signal", ("psychEncodeSnRna", "PEC2 snRNA-seq",
        "PsychENCODE Phase II: Signal from Pseudobulks of snRNA-seq Experiments")),
    ("snATAC-pseudobulk-signal-peaks", ("psychEncodeSnAtac", "PEC2 snATAC-seq",
        "PsychENCODE Phase II: Signal and Peaks from Pseudobulks of snATAC-seq Experiments")),
    ("Mukamel-2024-methylation-level3-tracks", ("psychEncodeAgingMeth", "PEC2 Aging Methyl",
        "PsychENCODE Phase II: Single-cell DNA Methylation in Human Brain Aging (Mukamel Lab 2024)")),
    ("brainome-UCSD-tracks", ("psychEncodeBrainome", "PEC3 Brain hmC Dev",
        "PsychENCODE Phase III: Cell Type-specific Brain Hydroxymethylation, Histone and RNA-seq in Development")),
])

# errors in the hub trackDb, keyed on (hub track, setting): (wrong value, correct value)
# Applied only while the hub still has the wrong value.
CORRECTIONS = {
    ("ChIP-seq-signal-peaks", "filterComposite"): ("dimA dimB dimC imD dimE dimF dimG dimH",
                                                  "dimA dimB dimC dimD dimE dimF dimG dimH"),
}

# hgTracks supports at most 9 subGroups per composite (SUBGROUP_MAX in hg/lib/hui.c), the hub
# has 11 for ChIP-seq and 10 for ATAC-seq. (On the hub, subGroup10 and 11 are silently ignored.)
# Remove these groups: specimenID is not used as a dimension, ethnicity is the least useful filter.
DROP_SUBGROUPS = {
    "ChIP-seq-signal-peaks": {"specimenID", "ethnicity"},
    "bulk-ATAC-seq-signal-peaks": {"specimenID"},
}
MAX_SUBGROUPS = 9

# maximum size of one output .ra file, see writeParts()
PART_SIZE = 2000000

# composite-level settings copied from the hub
COMP_KEEP = ["type", "subGroup", "dimensions", "sortOrder", "filterComposite"]
# subtrack settings copied from the hub. autoScale and maxHeightPixels are the same for all
# subtracks and go to the composite instead (checked below)
SUB_KEEP = ["shortLabel", "longLabel", "subGroups", "type", "bigDataUrl", "visibility",
            "negateValues", "color"]
SUB_SHARED = {"autoScale": "on", "maxHeightPixels": "100:32:8"}

def parseStanzas(fname):
    " return list of OrderedDicts setting -> value. Continuation lines are kept with the value "
    stanzas = []
    cur = None
    lines = open(fname).read().split("\n")
    i = 0
    while i < len(lines):
        line = lines[i].strip()
        i += 1
        if line == "" or line.startswith("#"):
            if line == "" and cur:
                stanzas.append(cur)
                cur = None
            continue
        # join continuation lines, keep them as separate lines for readability
        parts = [line]
        while parts[-1].endswith("\\") and i < len(lines):
            parts.append(lines[i].strip())
            i += 1
        key, _, val = parts[0].partition(" ")
        if len(parts) > 1:
            val = val + "\n" + "\n".join("        " + p for p in parts[1:])
        if cur is None:
            cur = OrderedDict()
        assert key not in cur, "duplicate setting %s in stanza %s" % (key, cur.get("track"))
        cur[key] = val.rstrip()
    if cur:
        stanzas.append(cur)
    return stanzas

def safeName(s):
    s = s.replace("+", "Plus")
    return re.sub("[^A-Za-z0-9]+", "_", s).strip("_")

def safeTag(tag):
    """ hgTrackDb requires subGroup tags made of [A-Za-z0-9_-], starting with a letter (hubs do not
    check this). Tags are not shown to the user, only the titles, so a prefix does not matter. """
    tag = re.sub("[^A-Za-z0-9_-]", "_", tag)
    if not tag[0].isalpha():
        tag = "n" + tag
    return tag

def fixSubGroupDef(val):
    " fix the tags in a composite subGroupN value: 'name Title \\n tag=title \\n ...' "
    out = []
    for line in val.split("\n"):
        m = re.match(r"(\s*)([^=\s]+)=(.*)$", line)
        if m:
            line = "%s%s=%s" % (m.group(1), safeTag(m.group(2)), m.group(3))
        out.append(line)
    return "\n".join(out)

def subGroupTags(cst):
    " return dict group name -> dict lowercase tag -> tag, from the composite's subGroupN settings "
    tags = {}
    for key, val in cst.items():
        if re.match(r"subGroup[0-9]+$", key):
            name = val.split()[0]
            tags[name] = {t.lower(): t for t in re.findall(r"(\S+)=", fixSubGroupDef(val))}
    return tags

def fixSubGroups(val, tags, track):
    """ fix the tags in a subtrack subGroups value: 'name=tag name=tag ...'. The hub's subtracks
    often differ in case from the composite's tags (schizophrenia vs Schizophrenia), which hubs
    accept and hgTrackDb -strict does not, so use the composite's spelling. """
    out = []
    for n, t in (x.split("=", 1) for x in val.split()):
        t = safeTag(t)
        assert t.lower() in tags[n], "%s: %s=%s not defined in composite" % (track, n, t)
        out.append("%s=%s" % (n, tags[n][t.lower()]))
    return " ".join(out)

def dropSubGroups(cst, drop):
    " remove subGroups from a composite stanza, renumber the rest and fix the settings that use them "
    groups = [cst.pop(k) for k in list(cst) if re.match(r"subGroup[0-9]+$", k)]
    keep = [g for g in groups if g.split()[0] not in drop]
    assert len(keep) <= MAX_SUBGROUPS, "too many subGroups in %s" % cst["track"]
    # insert renumbered subGroups before 'dimensions', to keep the order of the stanza
    items = list(cst.items())
    cst.clear()
    for key, val in items:
        if key == "dimensions":
            for i, g in enumerate(keep):
                cst["subGroup%d" % (i + 1)] = g
        cst[key] = val
    dims = [d for d in cst["dimensions"].split() if d.split("=")[1] not in drop]
    dropLetters = [d.split("=")[0] for d in cst["dimensions"].split() if d.split("=")[1] in drop]
    cst["dimensions"] = " ".join(dims)
    if "filterComposite" in cst:
        cst["filterComposite"] = " ".join(x for x in cst["filterComposite"].split() if x not in dropLetters)
    cst["sortOrder"] = " ".join(x for x in cst["sortOrder"].split() if x.split("=")[0] not in drop)

def writeParts(text, outRa):
    """ The kent repo does not accept files over 2.2 MB (pre-commit hook), so write the stanzas
    into out1.ra, out2.ra, ... of at most PART_SIZE bytes each, split between stanzas, and make
    out.ra a list of includes. """
    header = "# generated by kent/src/hg/makeDb/scripts/psychEncode/psychEncodeTrackDb.py, do not edit\n\n"
    parts = [""]
    for stanza in text.split("\n\n"):
        if not stanza.strip():
            continue
        stanza += "\n\n"
        if parts[-1] and len(parts[-1]) + len(stanza) > PART_SIZE:
            parts.append("")
        parts[-1] += stanza
    base = outRa[:-len(".ra")]
    names = []
    for i, part in enumerate(parts):
        fname = "%s%d.ra" % (base, i + 1)
        with open(fname, "w") as ofh:
            ofh.write(header + part)
        names.append(os.path.basename(fname))
    with open(outRa, "w") as ofh:
        ofh.write(header)
        for name in names:
            ofh.write("include %s\n" % name)
    print("wrote %s and %d parts" % (outRa, len(parts)))

def main():
    hubTdb, outRa, outList = sys.argv[1:]
    stanzas = parseStanzas(hubTdb)

    comps = OrderedDict()   # hub composite name -> stanza
    subs = OrderedDict((c, []) for c in COMPOSITES)
    for st in stanzas:
        name = st["track"]
        if name in HUB_SUPERTRACKS:
            continue
        if name in COMPOSITES:
            comps[name] = st
        else:
            subs[st["parent"]].append(st)
    assert set(comps) == set(COMPOSITES), "hub composites changed: %s" % list(comps)

    seenNames = set()
    mirrorFiles = []
    seenFiles = set()
    passCount = 0
    out = io.StringIO()
    for prio, (hubComp, (compName, shortLabel, longLabel)) in enumerate(COMPOSITES.items()):
        cst = comps[hubComp]
        out.write("track %s\n" % compName)
        out.write("parent psychEncode\n")
        out.write("compositeTrack on\n")
        out.write("shortLabel %s\n" % shortLabel)
        out.write("longLabel %s\n" % longLabel)
        out.write("visibility hide\n")
        out.write("priority %d\n" % (prio + 1))
        for key, val in SUB_SHARED.items():
            out.write("%s %s\n" % (key, val))
        for key, val in list(cst.items()):
            fix = CORRECTIONS.get((hubComp, key))
            if fix and val == fix[0]:
                print("corrected %s %s" % (hubComp, key))
                cst[key] = fix[1]
        drop = DROP_SUBGROUPS.get(hubComp, set())
        dropSubGroups(cst, drop)
        for key, val in cst.items():
            if not any(key.startswith(k) for k in COMP_KEEP):
                continue
            if re.match(r"subGroup[0-9]+$", key):
                val = fixSubGroupDef(val)
            out.write("%s %s\n" % (key, val))
        out.write("\n")
        tags = subGroupTags(cst)

        for i, st in enumerate(subs[hubComp]):
            for key, val in SUB_SHARED.items():
                assert st.get(key) == val, "%s: %s is not %s" % (st["track"], key, val)
            name = compName + "_" + safeName(st["track"])
            assert name not in seenNames, "duplicate track name " + name
            seenNames.add(name)
            onOff = "on" if i < DEFAULT_ON else "off"
            out.write("    track %s\n" % name)
            out.write("    parent %s %s\n" % (compName, onOff))
            for key in SUB_KEEP:
                if key not in st:
                    continue
                val = st[key]
                if key == "type" and val == cst["type"]:
                    continue
                if key == "visibility" and val == "full":
                    continue
                if key == "subGroups":
                    val = " ".join(x for x in val.split() if x.split("=")[0] not in drop)
                    val = fixSubGroups(val, tags, st["track"])
                if key == "bigDataUrl":
                    assert not val.startswith("http"), "absolute URL in hub: " + val
                    if any(val.startswith(d) for d in PASSTHROUGH_DIRS):
                        val = HUBURL + val
                        passCount += 1
                    else:
                        if val not in seenFiles:
                            mirrorFiles.append(val)
                            seenFiles.add(val)
                        val = GBDB + re.sub("/+", "/", val[len("data/"):])
                out.write("    %s %s\n" % (key, val))
            # negative values are drawn in altColor, which defaults to a pale shade of color
            if st.get("negateValues") == "on" and "color" in st:
                out.write("    altColor %s\n" % st["color"])
            out.write("\n")
        print("%s: %d subtracks" % (compName, len(subs[hubComp])))
    writeParts(out.getvalue(), outRa)

    with open(outList, "w") as ofh:
        for f in mirrorFiles:
            ofh.write(f + "\n")
    print("%d subtracks, %d files to mirror, %d subtracks keep the hub URL"
          % (len(seenNames), len(mirrorFiles), passCount))

main()
