#!/usr/bin/env python3
"""Export the public (RR) trackDb of UCSC native assemblies as one track hub.

For every assembly, reads <db>.trackDb from the public MySQL server, keeps only
tracks whose data is a single binary-indexed file (bigDataUrl, or a bbi table
with a fileName column), drops everything with a tableBrowser restriction (own
or inherited from a parent), rewrites /gbdb/ paths to hgdownload URLs, drops
tracks whose /gbdb file is not on hgdownload, removes containers that end up
empty, and writes:

  outDir/hub.txt, outDir/genomes.txt
  outDir/<db>/trackDb.txt, outDir/<db>/groups.txt, outDir/<db>/html/<trackName>.html
  outDir/hubExtended.txt, outDir/genomesExtended.txt, outDir/<db>/trackDbExtended.txt
                         the largest top-level tracks of an assembly, so trackDb.txt stays
                         below --maxSize MB
  outDir/<db>/hub.txt, outDir/<db>/genomes.txt (and hubExtended.txt, genomesExtended.txt)
                         the same two hubs for a single assembly
  outDir/problems.tsv    tracks dropped because something looks broken
  outDir/restricted.tsv  tracks dropped because of tableBrowser off/noGenome
  outDir/urls.tsv        every bigDataUrl written, for a link check

The files are built in a temporary subdirectory of outDir and moved over at the end.
outDir may contain other files: the names this script wrote are kept in
outDir/.ottoHubber.files, and only those are replaced or removed. If a name it is about to
write already exists and is not in that list, it stops without changing anything (--force).

usage: trackDbToHub.py [-d hg38,mm39 | --all] [--force] [-v] outDir
"""

import argparse, hashlib, io, os, re, shutil, subprocess, sys, collections, urllib.parse
from concurrent.futures import ThreadPoolExecutor

MYSQL = ["mysql", "--no-defaults", "-h", "genome-mysql.soe.ucsc.edu", "-u", "genome",
         "-A", "-N", "--batch"]
HGDOWNLOAD = "https://hgdownload.soe.ucsc.edu"
RSYNC = "rsync://hgdownload.soe.ucsc.edu"

COLS = ("tableName shortLabel type longLabel visibility priority colorR colorG colorB "
        "altColorR altColorG altColorB useScore private restrictCount restrictList url "
        "html grp canPack settings").split()
VIS = {"0": "hide", "1": "dense", "2": "full", "3": "pack", "4": "squish"}
RESTRICTED_TB = {"off", "noGenome", "tbNoGenome"}
# types whose data can live in a table with a fileName column instead of bigDataUrl
BBI_TABLE_TYPES = ("bigWig", "bigBed", "bigGenePred", "bigBarChart", "bigInteract", "bigLolly",
                   "bigNarrowPeak", "bigPsl", "bigChain", "bigMaf", "bigDbSnp", "bigRmsk",
                   "vcfTabix", "vcfPhasedTrio", "bam", "hic", "bigMethyl")
# track types that work in hubs (trackHub.c)
HUB_TYPES = {"bam", "bigBarChart", "bigBed", "bigChain", "bigDbSnp", "bigGenePred", "bigInteract", "bigLolly",
             "bigMaf", "bigMethyl", "bigNarrowPeak", "bigPsl", "bigRmsk", "bigWig", "halSnake",
             "hic", "longTabix", "vcfPhasedTrio", "vcfTabix"}
# settings that only make sense for native tracks
DROP_SETTINGS = {"tableBrowser", "noGenomeReason", "trackHandler", "html", "table",
                 "restrictList", "cartVersion"}

def mysqlRows(db, query):
    raw = subprocess.run(MYSQL + [db, "-e", query], check=True, capture_output=True).stdout
    rows = []
    # split bytes, not text: splitlines() would also split on \r and on U+0085
    for line in raw.split(b"\n"):
        if not line:
            continue
        try:
            text = line.decode("utf-8")
        except UnicodeDecodeError:
            # ~35 old html pages (hg16-hg19, mm9, mm10, ce2) are Windows-1252, e.g. "M\xfcller"
            text = line.decode("cp1252", errors="replace")
        rows.append(text.split("\t"))
    return rows

def unescape(s):
    """Undo mysql --batch escaping of \\n, \\t, \\\\ ."""
    return re.sub(r"\\(.)", lambda m: {"n": "\n", "t": "\t", "0": "\0"}.get(m.group(1), m.group(1)), s)

def parseSettings(blob):
    """ra blob -> ordered list of [key, value]"""
    kv = []
    for line in blob.split("\n"):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        k, _, v = line.partition(" ")
        kv.append([k, v.strip()])
    return kv

class Track:
    def __init__(self, row):
        self.row = dict(zip(COLS, (unescape(x) for x in row)))
        self.name = self.row["tableName"]
        self.settings = parseSettings(self.row["settings"])
        self.parent = None
        self.children = []
        self.keep = False

    def get(self, key, default=None):
        for k, v in self.settings:
            if k == key:
                return v
        return default

    def set(self, key, val):
        for kv in self.settings:
            if kv[0] == key:
                kv[1] = val
                return
        self.settings.append([key, val])

    def type(self):
        return (self.get("type") or self.row["type"]).split()

    def isContainer(self):
        if self.get("compositeTrack", "off") != "off" or self.get("superTrack", "").startswith("on"):
            return True
        return self.get("view") is not None or self.get("container") is not None or bool(self.children)

    def tbRestricted(self):
        tb = self.get("tableBrowser")
        return tb is not None and tb.split()[0] in RESTRICTED_TB

def parentName(t):
    p = t.get("parent")
    if p:
        return p.split()[0]
    st = t.get("superTrack")
    if st and not st.startswith("on"):
        return st.split()[0]
    return None

def gbdbFiles(db):
    """ set of file paths under hgdownload's gbdb/<db>/, from one rsync listing """
    # check=True: an empty list after a failed rsync would silently drop every /gbdb track
    out = subprocess.run(["rsync", "-r", "--list-only", "%s/gbdb/%s/" % (RSYNC, db)],
                         check=True, capture_output=True, text=True).stdout
    files = set()
    for l in out.splitlines():
        parts = l.split(None, 4)
        if len(parts) == 5 and not l.startswith("d"):
            files.add(parts[4])
    return files

class GbdbChecker:
    """Which /gbdb/<db>/... files exist on hgdownload. Not thread-safe across dbs
    sharing a checker, so each assembly gets its own."""
    def __init__(self):
        self.lists = {}

    def exists(self, path):
        m = re.match(r"/gbdb/([^/]+)/(.*)$", path)
        if not m:
            return False
        db, rel = m.groups()
        if db not in self.lists:
            self.lists[db] = gbdbFiles(db)
        return rel in self.lists[db]

def fixPath(val, db):
    """ /gbdb/... -> hgdownload URL; leave anything else alone """
    val = val.replace("$D", db)
    if val.startswith("/gbdb/"):
        # some file names contain a literal '%20' (fantom5), quote() turns that into %2520
        return HGDOWNLOAD + urllib.parse.quote(val, safe="/")
    return val

def lookupBbiTables(db, tableFor):
    """ track -> table for bbi-in-table tracks. Returns table -> (rowCount, fileName) """
    existing = {r[0] for r in mysqlRows(db, "show tables")}
    res = {}
    tables = sorted(set(t for t in tableFor.values() if t in existing))
    # few queries per assembly, not two per table: the public server should not see
    # thousands of logins per run. Find the column first, so that a mysql error aborts
    # instead of looking like a table without fileName.
    withFile = {r[0] for r in mysqlRows("information_schema",
                "select table_name from columns where table_schema='%s' and column_name='fileName'"
                % db)}
    for table in tables:
        if table not in withFile:
            res[table] = (-1, None)
    tables = [t for t in tables if t in withFile]
    for i in range(0, len(tables), 500):
        chunk = tables[i:i + 500]
        query = " union all ".join("select '%s', count(*), max(fileName) from `%s`" % (t, t)
                                   for t in chunk)
        for table, count, fileName in mysqlRows(db, query):
            res[table] = (int(count), fileName)
    return res, existing

def processDb(db, outDir, maxTrackDbSize):
    """ export one assembly. Returns (db, nStanzas, stats, problems, restricted, urls) """
    stats = collections.Counter()
    problems, restrictedList, urls = [], [], []
    tracks = collections.OrderedDict()
    # old assemblies have older trackDb schemas: select what exists, default the rest to ""
    have = {r[0] for r in mysqlRows(db, "describe trackDb")}
    sel = ", ".join(c if c in have else "''" for c in COLS)
    for row in mysqlRows(db, "select %s from trackDb" % sel):
        t = Track(row)
        tracks[t.name] = t
    stats["trackDb rows"] = len(tracks)

    for t in tracks.values():
        p = parentName(t)
        if p and p in tracks:
            t.parent = tracks[p]
            tracks[p].children.append(t)

    # bbi tables: leaf tracks with a big* type but no bigDataUrl -> look up fileName
    tableFor = {}
    for t in tracks.values():
        typ = t.type()
        if not t.children and not t.get("bigDataUrl") and typ and typ[0] in BBI_TABLE_TYPES:
            tableFor[t.name] = t.get("table", t.name).split()[0]
    if tableFor:
        info, existing = lookupBbiTables(db, tableFor)
        for tName, table in tableFor.items():
            t = tracks[tName]
            if table not in existing:
                t.problem = ("bbi table missing", table)
            elif info[table][0] == 1:
                t.set("bigDataUrl", info[table][1])
                stats["bbi table -> bigDataUrl"] += 1
            elif info[table][0] == -1:
                t.problem = ("bbi table has no fileName column", table)
            else:
                t.problem = ("bbi table has %d rows (one file per chrom?)" % info[table][0], table)

    gbdb = GbdbChecker()

    def restricted(t):
        while t:
            if t.tbRestricted():
                return True
            t = t.parent
        return False

    for t in tracks.values():
        if t.children or t.isContainer():
            continue
        typ = t.type()
        typ0 = typ[0] if typ else ""
        if restricted(t):
            stats["drop: tableBrowser restricted"] += 1
            restrictedList.append((db, t.name, typ0, t.row["shortLabel"]))
            continue
        if getattr(t, "problem", None):
            stats["drop: " + t.problem[0].split(" (")[0]] += 1
            problems.append((db, t.name, typ0, t.problem[0], t.problem[1]))
            continue
        url = t.get("bigDataUrl")
        if not url:
            stats["drop: no bigDataUrl"] += 1
            continue
        if typ0 not in HUB_TYPES:
            stats["drop: type not allowed in hubs"] += 1
            problems.append((db, t.name, typ0, "type not allowed in hubs", url))
            continue
        url = url.replace("$D", db)
        if url.startswith("/gbdb/"):
            if not gbdb.exists(url):
                stats["drop: gbdb file not on hgdownload"] += 1
                problems.append((db, t.name, typ0, "file not on hgdownload", url))
                continue
        elif not re.match(r"(https?|ftp)://", url):
            stats["drop: bigDataUrl not /gbdb or URL"] += 1
            problems.append((db, t.name, typ0, "bigDataUrl neither /gbdb nor URL", url))
            continue
        t.keep = True
        stats["keep leaf"] += 1

    # containers: keep if any kept descendant (and not restricted themselves)
    def markUp(t):
        if t.children:
            k = any([markUp(c) for c in t.children])
            t.keep = k and not restricted(t)
            if t.keep:
                stats["keep container"] += 1
        return t.keep
    for t in tracks.values():
        if t.parent is None:
            markUp(t)

    if not stats["keep leaf"]:
        return db, 0, stats, problems, restrictedList, urls

    dbDir = os.path.join(outDir, db)
    htmlDir = os.path.join(dbDir, "html")
    os.makedirs(htmlDir, exist_ok=True)
    htmlWritten = {}   # md5 of page -> file name without .html
    htmlNames = set()
    nOut = 0
    f = None   # emit() writes to the current top-level track's buffer
    # parents before children: hub trackDb wants that
    def emit(t, indent):
        nonlocal nOut
        if not t.keep:
            return
        r = t.row
        out = collections.OrderedDict()
        out["track"] = t.name
        for k, v in t.settings:
            if k in DROP_SETTINGS or k == "track":
                continue
            if v.startswith("/gbdb/"):
                v = fixPath(v, db)
            out[k] = v
        out.setdefault("type", r["type"])
        out.setdefault("shortLabel", r["shortLabel"])
        out.setdefault("longLabel", r["longLabel"])
        if "visibility" not in out and r["visibility"] in VIS:
            out["visibility"] = VIS[r["visibility"]]
        out.setdefault("priority", r["priority"])
        # only top-level tracks get a group, subtracks inherit it (drop their own, which
        # may differ from the container's in native trackDb)
        if t.parent is None and r["grp"]:
            out["group"] = r["grp"]
        elif t.parent is not None:
            out.pop("group", None)
        if "color" not in out and (r["colorR"], r["colorG"], r["colorB"]) != ("0", "0", "0"):
            out["color"] = "%s,%s,%s" % (r["colorR"], r["colorG"], r["colorB"])
        if r["url"] and "url" not in out:
            out["url"] = r["url"]
        html = r["html"].strip()
        if html:
            # one file per distinct page, named after the first track that uses it.
            # Parents come first, so subtracks that share their container's page
            # point to the container's file.
            h = hashlib.md5(html.encode()).hexdigest()
            if h not in htmlWritten:
                base = re.sub(r"[^A-Za-z0-9._-]", "_", t.name)
                if base in htmlNames:   # only possible after the substitution above
                    base += "_" + h[:8]
                htmlNames.add(base)
                with open(os.path.join(htmlDir, base + ".html"), "w") as hf:
                    hf.write(html + "\n")
                htmlWritten[h] = base
            out["html"] = "html/%s.html" % htmlWritten[h]
        if "bigDataUrl" in out:
            urls.append((db, t.name, out["bigDataUrl"]))
        pad = "    " * indent
        for k, v in out.items():
            if v != "":  # superTracks have an empty type, hubCheck rejects that
                f.write("%s%s %s\n" % (pad, k, v))
        f.write("\n")
        nOut += 1
        for c in sorted(t.children, key=lambda c: float(c.row["priority"] or 0)):
            emit(c, indent + 1)
    roots = [t for t in tracks.values() if t.parent is None]
    chunks = []   # (top-level track, its stanzas and those of all its children)
    for t in sorted(roots, key=lambda t: (t.row["grp"], float(t.row["priority"] or 0))):
        f = io.StringIO()
        emit(t, 0)
        if f.getvalue():
            chunks.append((t.name, f.getvalue()))
    # hub viewers like IGV read trackDb.txt as a whole: move the largest top-level tracks
    # (ENCODE4 Regulation, FANTOM5...) to trackDbExtended.txt, a second hub, until it is small
    large = set()
    size = sum(len(c) for _, c in chunks)
    for name, c in sorted(chunks, key=lambda x: -len(x[1])):
        if size <= maxTrackDbSize:
            break
        large.add(name)
        size -= len(c)
    with open(os.path.join(dbDir, "trackDb.txt"), "w") as out:
        out.write("".join(c for n, c in chunks if n not in large))
    if large:
        with open(os.path.join(dbDir, "trackDbExtended.txt"), "w") as out:
            out.write("".join(c for n, c in chunks if n in large))
    stats["large top-level tracks"] = len(large)
    stats["html files"] = len(htmlWritten)
    writeGroups(db, dbDir)
    return db, nOut, stats, problems, restrictedList, urls

def writeGroups(db, dbDir):
    """ write dbDir/groups.txt with the labels of the groups that the tracks use, from <db>.grp,
    so hub viewers show "Genes and Gene Predictions" instead of "genes" """
    used = set()
    for fname in ("trackDb.txt", "trackDbExtended.txt"):
        path = os.path.join(dbDir, fname)
        if os.path.exists(path):
            with open(path) as f:
                used |= {l.split()[1] for l in f if l.lstrip().startswith("group ")}
    with open(os.path.join(dbDir, "groups.txt"), "w") as f:
        # hs1 has no grp table: use the hg38 labels, the group names are the same
        grpDb = db if mysqlRows(db, "show tables like 'grp'") else "hg38"
        # old assemblies have no defaultIsClosed column
        for row in mysqlRows(grpDb, "select * from grp order by priority"):
            name, label, prio = row[:3]
            closed = row[3] if len(row) > 3 else "0"
            if name in used:
                f.write("name %s\nlabel %s\npriority %s\ndefaultIsClosed %s\n\n"
                        % (name, label, prio, closed if closed not in ("", "NULL") else 0))
                used.discard(name)
        for name in sorted(used):   # group missing from grp: label it with its name
            f.write("name %s\nlabel %s\npriority 100\ndefaultIsClosed 0\n\n" % (name, name))

def allDbs():
    """ active assemblies in hgcentral.dbDb that have a trackDb table """
    active = [r[0] for r in mysqlRows("hgcentral", "select name from dbDb where active=1 order by orderKey")]
    have = {r[0] for r in mysqlRows("information_schema",
            "select table_schema from tables where table_name='trackDb'")}
    return [d for d in active if d in have]

def writeTsv(path, header, rows):
    with open(path, "w") as f:
        f.write("#" + "\t".join(header) + "\n")
        for r in rows:
            f.write("\t".join(str(x) for x in r) + "\n")

MANIFEST = ".ottoHubber.files"
TOP_FILES = ("genomes.txt", "hub.txt", "genomesExtended.txt", "hubExtended.txt")   # moved last, so they never list a missing assembly

def moveIntoPlace(tmpDir, outDir, force):
    """ move everything from tmpDir to outDir. Each file or directory is swapped with one
    rename, so a reader sees either the old or the new version. Entries that the last run
    wrote and this one did not (assemblies without tracks now) are removed. """
    manifestPath = os.path.join(outDir, MANIFEST)
    old = set()
    if os.path.exists(manifestPath):
        old = set(open(manifestPath).read().split())
    new = sorted(os.listdir(tmpDir), key=lambda e: (e in TOP_FILES, e))
    foreign = [e for e in new if os.path.lexists(os.path.join(outDir, e)) and e not in old]
    if foreign and not force:
        shutil.rmtree(tmpDir)
        sys.exit("%s already has %s, not written by an earlier run. Nothing changed. "
                 "Use --force to replace them." % (outDir, " ".join(foreign)))

    trash = os.path.join(outDir, ".ottoHubber.old.%d" % os.getpid())
    os.makedirs(trash)
    for e in new:
        src, dest = os.path.join(tmpDir, e), os.path.join(outDir, e)
        if os.path.isdir(src) and os.path.lexists(dest):
            os.rename(dest, os.path.join(trash, e))   # a directory cannot replace a directory
        os.replace(src, dest)                         # a file replaces a file atomically
    for e in old - set(new):
        if os.path.lexists(os.path.join(outDir, e)):
            os.rename(os.path.join(outDir, e), os.path.join(trash, e))
    with open(manifestPath + ".tmp", "w") as f:
        f.write("\n".join(new) + "\n")
    os.replace(manifestPath + ".tmp", manifestPath)
    os.rmdir(tmpDir)
    shutil.rmtree(trash)

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-d", "--db", default="hg38", help="comma-separated list of assemblies")
    ap.add_argument("--all", action="store_true", help="all active assemblies with a trackDb table")
    ap.add_argument("-j", "--threads", type=int, default=4)
    ap.add_argument("-v", "--verbose", action="store_true",
                    help="print statistics. Without -v, only errors are printed, for cron")
    ap.add_argument("--maxSize", type=float, default=2,
                    help="MB: move the largest top-level tracks of an assembly to a second hub "
                    "(hubExtended.txt) until its trackDb.txt is at most this size, default %(default)s")
    ap.add_argument("--force", action="store_true",
                    help="replace files in outDir even if an earlier run did not write them")
    ap.add_argument("outDir")
    args = ap.parse_args()
    dbs = allDbs() if args.all else args.db.split(",")
    # build into a temporary subdirectory of outDir and move the files over at the end, so a
    # failed run leaves the old hub alone. outDir may hold other files, so only the files
    # listed in the manifest of the last run are replaced or removed.
    outDir = os.path.abspath(args.outDir.rstrip("/"))
    os.makedirs(outDir, exist_ok=True)
    tmpDir = os.path.join(outDir, ".ottoHubber.tmp.%d" % os.getpid())
    os.makedirs(tmpDir)

    try:
        with ThreadPoolExecutor(args.threads) as ex:
            results = list(ex.map(lambda db: processDb(db, tmpDir, int(args.maxSize * 1e6)), dbs))
    except BaseException:
        shutil.rmtree(tmpDir, ignore_errors=True)   # the old hub stays as it was
        raise

    total = collections.Counter()
    problems, restrictedList, urls, kept = [], [], [], []
    for db, nOut, stats, p, r, u in results:
        total.update(stats)
        problems += p; restrictedList += r; urls += u
        if nOut:
            kept.append(db)
        if args.verbose:
            print("%s\t%d stanzas\t%s" % (db, nOut, dict(stats)), file=sys.stderr)

    hasExtended = [db for db in kept if os.path.exists(os.path.join(tmpDir, db, "trackDbExtended.txt"))]
    label, labelExtended = "UCSC Hosted Annotations (Core)", "UCSC Hosted Annotations (Extended)"
    extendedDesc = ": ENCODE, FANTOM5, and other large collections"
    with open(os.path.join(tmpDir, "hubDescription.html"), "w") as f:
        f.write("<p>Tracks of the UCSC native assemblies that are stored in binary-indexed files, "
                "exported automatically from the UCSC Genome Browser trackDb tables. The largest "
                "track collections, like ENCODE4 Regulation and FANTOM5, are in a separate hub, "
                "hubExtended.txt. hub.txt is the core hub with all other tracks.</p>\n")
    # one hub for all assemblies, a second one for the large collections, and the same two
    # hubs for every single assembly. Not useOneFile: hub viewers read hub.txt for the labels
    # and trackDb.txt only when the tracks are needed.
    def writeHub(dirName, large, dbs, oneDb):
        """ write hub.txt and genomes.txt (or hubExtended.txt, genomesExtended.txt) into dirName """
        sfx = "Extended" if large else ""
        name = "ottoHubber" + (sfx or "Core") + ("_" + dbs[0] if oneDb else "")
        short = labelExtended if large else label
        long = short + (" for " + dbs[0] if oneDb else "") + (extendedDesc if large else "")
        desc = "../hubDescription.html" if oneDb else "hubDescription.html"
        with open(os.path.join(dirName, "hub%s.txt" % sfx), "w") as f:
            f.write("hub %s\nshortLabel %s\nlongLabel %s\ngenomesFile genomes%s.txt\n"
                    "email genome-www@soe.ucsc.edu\ndescriptionUrl %s\n"
                    % (name, short, long, sfx, desc))
        with open(os.path.join(dirName, "genomes%s.txt" % sfx), "w") as f:
            for db in dbs:
                p = "" if oneDb else db + "/"
                f.write("genome %s\ntrackDb %strackDb%s.txt\ngroups %sgroups.txt\n\n"
                        % (db, p, sfx, p))
    writeHub(tmpDir, False, kept, False)
    if hasExtended:
        writeHub(tmpDir, True, hasExtended, False)
    for db in kept:
        writeHub(os.path.join(tmpDir, db), False, [db], True)
        if db in hasExtended:
            writeHub(os.path.join(tmpDir, db), True, [db], True)
    writeTsv(os.path.join(tmpDir, "problems.tsv"), ["db", "track", "type", "problem", "detail"], problems)
    writeTsv(os.path.join(tmpDir, "restricted.tsv"), ["db", "track", "type", "shortLabel"], restrictedList)
    writeTsv(os.path.join(tmpDir, "urls.tsv"), ["db", "track", "bigDataUrl"], urls)

    if not kept:
        shutil.rmtree(tmpDir)
        sys.exit("no assembly has any track left, %s not changed" % outDir)
    moveIntoPlace(tmpDir, outDir, args.force)

    if args.verbose:
        for k, v in sorted(total.items()):
            print("%-40s %d" % (k, v), file=sys.stderr)
        print("%d of %d assemblies have tracks, written to %s" % (len(kept), len(dbs), outDir),
              file=sys.stderr)

if __name__ == "__main__":
    main()
