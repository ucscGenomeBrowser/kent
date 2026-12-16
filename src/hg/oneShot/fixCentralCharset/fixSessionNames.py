#!/usr/bin/env python3
"""Convert namedSessionDb.userName and sessionName from windows-1252 to UTF-8, refs #38874.

Both columns hold cgiEncodeFull() text, e.g. Majken%20Siersb%E6k, so they are always ASCII and
the latin1 test of fixCentralCharset.sh never matches them.  A name whose escapes do not decode
to UTF-8 is read as windows-1252 (as MySQL's latin1 does), converted and escaped again, here to
Majken%20Siersb%C3%A6k, the name that login looks for once gbMembers is converted.  Old links
with the windows-1252 form still work: cartLoadUserSessionExt() tries the converted name too.

Rows are left alone and listed when the new name is longer than the column, or when the new
key is already taken, e.g. when the user has the same session name in both forms, or when a
name fills its column and ends in a byte that may be a cut-off UTF-8 character.

Usage: fixSessionNames.py hgcentral        - only show what would change
       fixSessionNames.py hgcentral sql    - also print the UPDATE statements to stdout,
                                             the report goes to stderr
fixCentralCharset.sh runs these statements together with its own under one table lock.
"""

import re
import subprocess
import sys

USER_MAX = 32       # namedSessionDb.userName varchar(32)
NAME_MAX = 255      # namedSessionDb.sessionName varchar(255)

# code points of windows-1252 bytes 0x80-0x9F, None where unassigned (then the byte's own value)
CP1252_HIGH = [0x20ac, None, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
               0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, None, 0x017d, None,
               None, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
               0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, None, 0x017e, 0x0178]

SAFE = re.compile(rb'[A-Za-z0-9._]')
ESCAPE = re.compile(r'%([0-9A-Fa-f]{2})')


def hgsql(db, query):
    """Run query, return the rows as lists of strings."""
    out = subprocess.run(["hgsql", "-N", "-B", db, "-e", query], check=True,
                         capture_output=True).stdout.decode("ascii")
    return [line.split("\t") for line in out.splitlines()]


def decodeFull(s):
    """Undo cgiEncodeFull: every %XX is a byte, nothing else is escaped."""
    return ESCAPE.sub(lambda m: chr(int(m.group(1), 16)), s).encode("latin-1")


def encodeFull(b):
    """cgiEncodeFull: keep letters, digits, '.' and '_', write every other byte as %XX."""
    return "".join(chr(c) if SAFE.match(bytes([c])) else "%%%02X" % c for c in b)


class CutOff(Exception):
    """The name may be UTF-8 cut off at the column width, or windows-1252: cannot tell."""


def toUtf8(s, width):
    """Return the UTF-8 form of the cgiEncodeFull name s, or None if it already is UTF-8.
    A name that was cut off at the column width can end in part of an escape or of a UTF-8
    character, e.g. ...%E8%B; such a name raises CutOff and is left alone.  Only a name of
    exactly width characters can be cut off: a shorter one ending in e.g. Jos%E9 is
    windows-1252."""
    cutOff = len(s) == width
    if cutOff:
        s = re.sub(r"%[0-9A-Fa-f]?$", "", s)
    if re.search(r"%(?![0-9A-Fa-f]{2})", s):
        return None
    raw = decodeFull(s)
    try:
        raw.decode("utf-8")
        return None
    except UnicodeDecodeError as e:
        if cutOff and e.reason == "unexpected end of data":
            raise CutOff()
    text = "".join(chr(CP1252_HIGH[c - 0x80] or c) if 0x80 <= c < 0xa0 else chr(c) for c in raw)
    return encodeFull(text.encode("utf-8"))


def main():
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] != "sql"):
        sys.exit(__doc__)
    db = sys.argv[1]
    sql = len(sys.argv) == 3
    report = sys.stderr if sql else sys.stdout

    highEscape = "'%[89A-Fa-f][0-9A-Fa-f]'"
    rows = hgsql(db, "select userName, sessionName from namedSessionDb where userName regexp "
                 + highEscape + " or sessionName regexp " + highEscape)
    keys = set((u, n) for u, n in hgsql(db, "select userName, sessionName from namedSessionDb"))

    changes = []
    tooLong = []
    taken = []
    cutOff = []
    for user, name in rows:
        try:
            newUser = toUtf8(user, USER_MAX) or user
            newName = toUtf8(name, NAME_MAX) or name
        except CutOff:
            cutOff.append((user, name, "?", "?"))
            continue
        if (newUser, newName) == (user, name):
            continue
        if len(newUser) > USER_MAX or len(newName) > NAME_MAX:
            tooLong.append((user, name, newUser, newName))
        elif (newUser, newName) in keys:
            taken.append((user, name, newUser, newName))
        else:
            keys.add((newUser, newName))
            changes.append((user, name, newUser, newName))

    print("namedSessionDb: %d rows to convert, %d too long, %d new name already taken, "
          "%d maybe cut off at column width" % (len(changes), len(tooLong), len(taken),
          len(cutOff)), file=report)
    for label, lst in (("too long", tooLong), ("already taken", taken),
                       ("maybe cut off", cutOff)):
        for user, name, newUser, newName in lst:
            print("  %s, left alone: %s %s -> %s %s" % (label, user, name, newUser, newName),
                  file=report)
    if not sql:
        return
    # every name is cgiEncodeFull text: letters, digits, '.', '_' and '%' only.  IGNORE: a
    # session saved under the new name after the scan above keeps the row as it is.
    for user, name, newUser, newName in changes:
        for s in (user, name, newUser, newName):
            assert re.fullmatch(r"[A-Za-z0-9._%]*", s), s
        print("update ignore namedSessionDb set userName='%s', sessionName='%s' "
              "where userName='%s' and sessionName='%s';" % (newUser, newName, user, name))

if __name__ == "__main__":
    main()
