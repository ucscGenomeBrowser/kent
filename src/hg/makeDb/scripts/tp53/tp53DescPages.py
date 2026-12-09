#!/usr/bin/env python3
"""
Write one description page per top-level track of the TP53 VCEP hub.

tp53.html in the hub directory is the master and stays the full page with every track
(it is the hub's descriptionUrl). Each track's own sections are wrapped in

    <!-- BEGIN TRACK <trackId> "<label>" --> ... <!-- END TRACK <trackId> -->

and its Track list entry is <li id="list-<trackId>">. For each track this script writes
desc/<trackId>.html: the master without the other tracks' sections, with the sentence
between <!-- THIS-PAGE --> and <!-- /THIS-PAGE --> replaced and the track's list entry
marked. Everything outside the track sections (intro, Track list, How to use this hub,
methods, data sources, references) is the same on every page. Each top-level track's
html setting in trackDb points at ../desc/<trackId>.

Run after every edit of tp53.html.

Usage: tp53DescPages.py [--hubDir DIR]
"""

import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tp53FuncLib as lib

BLOCK_RE = re.compile(
    r'<!-- BEGIN TRACK (\w+) "([^"]+)" -->\n?(.*?)<!-- END TRACK \1 -->\n?', re.S)
THIS_PAGE_RE = re.compile(r'(<!-- THIS-PAGE -->)(.*?)(<!-- /THIS-PAGE -->)', re.S)


def page_for(master, track_id, label):
    """The master page cut down to one track."""
    page = BLOCK_RE.sub(lambda m: m.group(0) if m.group(1) == track_id else "", master)
    sentence = ("This page describes the <b>{}</b> track. Click any other track in the browser "
                "to open its page.".format(label))
    page, n = THIS_PAGE_RE.subn(lambda m: m.group(1) + sentence + m.group(3), page)
    if n != 1:
        sys.exit("tp53.html: expected exactly one THIS-PAGE marker, found {}".format(n))
    item = '<li id="list-{}">'.format(track_id)
    if page.count(item) != 1:
        sys.exit("tp53.html: no single Track list entry {}".format(item))
    end = page.index("</li>", page.index(item))
    return page[:end] + " <i>(this page)</i>" + page[end:]


def check_links(page, track_id):
    """Warn about in-page links whose target is not on this page."""
    targets = set(re.findall(r'\bid="([^"]+)"', page)) | set(re.findall(r'\bname="([^"]+)"',
                                                                         page))
    for anchor in re.findall(r'href="#([^"]+)"', page):
        if anchor not in targets:
            print("warning: {}: link to #{} has no target on this page".format(
                track_id, anchor))


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--hubDir", default=lib.HUB_DIR)
    args = p.parse_args()
    with open(os.path.join(args.hubDir, "tp53.html")) as f:
        master = f.read()
    blocks = BLOCK_RE.findall(master)
    if not blocks:
        sys.exit("tp53.html: no BEGIN TRACK sections found")
    check_links(master, "tp53.html")
    desc_dir = os.path.join(args.hubDir, "desc")
    os.makedirs(desc_dir, exist_ok=True)
    for track_id, label, _body in blocks:
        page = page_for(master, track_id, label)
        check_links(page, track_id)
        out = os.path.join(desc_dir, track_id + ".html")
        with open(out, "w") as f:
            f.write(page)
        print("wrote {}".format(out))


if __name__ == "__main__":
    main()
