#!/usr/bin/env python3
"""urlCommandCatalog.py - the registry of Genome Browser URL parameters.

Refs #37923.  Sibling of cartTrackVarCatalog.py (#37838), which does the same
job for track-scoped cart variables.  This one covers what can go on a CGI URL.

The distinction the tree does not currently record anywhere, and the reason
this file exists:

  action    a one-shot command.  It asks the CGI to do something, is consumed,
            and is gone on the next request.  hideTracks=1 is an action.
  setting   a cart variable that happens to be settable from the URL.  It is
            written to the user's session and stays there, for months, until
            something overwrites it.  pix=300 is a setting.

and a third state that falls out of the first two:

  leak      semantically a one-shot command, but nothing excludes or removes
            it, so it lands in the user's session anyway.  cartExclude() at
            hg/lib/cart.c:1800 is the only thing that keeps a CGI variable out
            of the saved cart, so any command not named in its CGI's
            excludeVars[] and not cartRemove()d is silently persisted.
            startTutorial=true is one: it turns the tutorial on, then follows
            the user around.  These are defects rather than design, and naming
            them is half the point of this catalog.  --reconcile audits the
            claim mechanically, so the list cannot rot.

The public help page (goldenPath/help/customTrackText.html, the optParams
anchor) lists both kinds in one undifferentiated bullet list, which is why
users cannot tell that hideTracks evaporates and pix does not.  Of everything
documented there, only hideTracks and ignoreCookie are actions.  Everything
else persists.

A command reaches a CGI by one of three routes, all harvested by
harvestUrlCommands.py next door:

  1. named in that CGI's char *excludeVars[], so cartNew() will not persist it
  2. read directly with cgiOptionalString()/cgiVarExists(), bypassing the cart
  3. read from the cart and then cartRemove()d after use

Route 2 is the one that causes bugs.  A value read straight from CGI while the
surrounding code reads the cart gives two different answers for the same
question; see the hideTracks note below.

Verification status.  Every row carries verified=True only if its kind and
persistence were confirmed by reading the call site the row cites during
curation.  Rows inferred from excludeVars membership alone are verified=False.
--check reports how many public rows are still unverified, because the
generated page must not go live until that number is zero: a wrong persistence
column is worse than the ambiguous page we have now.

Usage:
    urlCommandCatalog.py --json out.json
    urlCommandCatalog.py --html out.html
    urlCommandCatalog.py --check         # counts and consistency checks
    urlCommandCatalog.py --reconcile     # diff the catalog against the tree
    urlCommandCatalog.py --reconcile --verbose        # ... with the full diff
    urlCommandCatalog.py --update-baseline            # accept new tree names

--reconcile is the mode meant for a nightly cron: it prints nothing and exits 0
when nothing has changed, and exits 1 with a list when somebody has added a CGI
parameter nobody has classified, or when the leak audit's answer has moved.

The catalog covers the parameters a user can put on a browser URL, but the
harvester sees every cgiOptionalString() in the tree, which is form fields,
debug switches and the arguments of small utility CGIs as well.  The names in
that gap are recorded in BASELINE_FILE next to this script rather than argued
with one at a time: reconcile complains only about a name in neither the catalog
nor the baseline, so what it reports is what arrived since the baseline was
last accepted.  When the new names really are out of scope, add them with
--update-baseline and commit the file, which puts the decision in the git log
where it can be read later.
"""

import argparse
import collections
import html
import json
import os
import sys

# Tree names deliberately outside the catalog's scope.  See the docstring.
BASELINE_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                             "urlNamesNotCataloged.txt")

# Floor on how many names a working scan finds; well under the real count.  See
# the check in reconcile().
MIN_TREE_NAMES = 300

# ---------------------------------------------------------------------------
# helpers
# ---------------------------------------------------------------------------

def c(name, kind, src, value="1", persists=False, public=False, note=None,
      verified=False, alias=None, deprecated=False, members=None,
      nocart=False, leaks=False, droppedBy=None, partialDrop=None):
    """One catalog entry.

    name       the CGI parameter name as typed on the URL
    kind       "action" (one-shot) or "setting" (persists in the cart)
    src        the file that reads it; the line is found at print time, see
               cited_at()
    value      value syntax, for the docs
    persists   True if it is written to the cart and kept
    public     True if it is meant for users and belongs on the help page
    verified   True if kind/persists were confirmed by reading src
    alias      another name that does the same thing
    members    for a prefix family, the individual names under it
    nocart     the owning CGI keeps no cart at all, so nothing can persist and
               the persistence audit should not expect an excludeVars entry
    leaks      semantically one-shot, but nothing excludes or removes it, so it
               is written into the user's session anyway.  This is a defect,
               not a design: see the leak discussion in the module docstring
    droppedBy  file:line of an indirect cartRemove, where the name is passed
               into a helper rather than removed literally, so the audit
               cannot see it
    partialDrop the reverse of droppedBy: there is a literal cartRemove, but it
               is on a code path that does not set the variable, so the name
               still reaches the cart by the path that does.  Say which remove
               and which path.  The audit keys on the name alone and cannot
               tell one path from another, so without this a true leaks=True
               reads as stale and the nightly never goes quiet
    """
    d = {"name": name, "kind": kind, "src": src, "value": value,
         "persists": persists, "public": public, "verified": verified}
    if nocart:
        d["nocart"] = True
    if leaks:
        d["leaks"] = True
    if droppedBy:
        d["droppedBy"] = droppedBy
    if partialDrop:
        d["partialDrop"] = partialDrop
    if note:
        d["note"] = note
    if alias:
        d["alias"] = alias
    if deprecated:
        d["deprecated"] = True
    if members:
        d["members"] = members
    return d


# ---------------------------------------------------------------------------
# how the URL is read at all
# ---------------------------------------------------------------------------

MECHANISMS = {
    "excludeVars": {
        "what": "Named in the CGI's char *excludeVars[] array, so cartNew() "
                "loads it for this request and refuses to write it back.",
        "src": "hg/lib/cart.c:cartNew",
    },
    "directCgi": {
        "what": "Read with cgiOptionalString() or cgiVarExists(), which never "
                "consults the cart at all.  Invisible to anyone reading the "
                "cart machinery, and the source of the read-two-ways bugs.",
        "src": "src/lib/cheapcgi.c",
    },
    "cartRemove": {
        "what": "Arrives through the cart like ordinary state, then is deleted "
                "after use.  Transient in effect, indistinguishable from real "
                "cart state until you spot the removal.",
        "src": "hg/lib/cart.c:cartRemove",
    },
}

BOUNDARY = (
    "Anything not listed here that you put on a URL is an ordinary cart "
    "variable: it is written to the user's session and kept. That includes "
    "every per-track variable, which has its own catalog under #37838. The "
    "settings section below covers only the ones the help page advertises as "
    "URL parameters, because those are the ones users mistake for actions."
)


# ---------------------------------------------------------------------------
# GLOBAL: handled by the cart itself, so they work on any CGI
# ---------------------------------------------------------------------------

GLOBAL = {
    "what": "Handled in hg/lib/cart.c and hg/lib/web.c rather than in any one "
            "CGI, so they work on every CGI in the tree.",
    "cmds": [
        c("hgsid", "setting", "hg/lib/cart.c", value="<n>",
          persists=True, public=True, verified=True,
          note="Attach to an existing session id instead of the cookie's. It "
               "is written back at cart.c:1289 because it is the session's own "
               "identity, not a user preference. Best left out of a shared "
               "link: it points at one person's session."),
        c("ignoreCookie", "action", "hg/lib/cart.c",
          public=True, verified=True,
          note="Start from browser defaults, ignoring the user's cookie cart. "
               "Changes made afterwards still stick to their session, so this "
               "gives a clean first view, not a sandbox."),
        c("formMethod", "setting", "hg/lib/cart.c", value="GET|POST",
          persists=True, public=True, verified=True,
          note="Method of the main form on most CGI pages, read through "
               "cartFormMethod(), which accepts only GET or POST and otherwise "
               "uses that page's own default.  mirrorManual.html tells mirror "
               "admins to set formMethod=GET.  Kept in the cart."),
        c("redirect", "action", "hg/lib/cart.c", value="<host>",
          verified=True, leaks=True,
          note="Geo-mirror override, written back out as a cookie. Only "
               "meaningful when geoMirrorEnabled()."),
        c("_dumpCart", "action", "hg/lib/cart.c", value="<ms>",
          verified=True, leaks=True,
          note="Write the whole cart to a trash file named by elapsed page "
               "time. Debugging aid that stays in the session once used."),
        c("_dumpToLog", "action", "hg/lib/cart.c", value="<msg>",
          verified=True, leaks=True,
          note="Drop a marker line into the Apache error log."),
        c("verbose", "action", "hg/lib/cart.c", value="<n>",
          verified=True, leaks=True,
          note="Verbosity level for verbose() output."),
        c("ajax", "action", "hg/lib/cart.c",
          verified=True,
          note="Suppress page framing and one-time init so the response can be "
               "spliced into an existing page."),
        c("apiKey", "action", "hg/lib/cart.c", value="<key>",
          verified=True, leaks=True,
          note="API authentication. Worth noting that it lands in the stored "
               "cart, unlike token below, which is explicitly cleaned out at "
               "cart.c:1805."),
        c("noCookie", "action", "hg/lib/cart.c",
          verified=True,
          note="Sent by the Table Browser's 'Download with curl' commands.  With "
               "hg.conf tableBrowserCurl on, an hgTables download request with "
               "noCookie=1 and no hguid cookie skips the captcha "
               "(tableBrowserCaptchaSkip()), gets no cookie back and creates no "
               "userDb row, so it cannot be used to pass the captcha elsewhere.  "
               "Without a valid hgsid it must not use a hub or custom track.  "
               "hgTables excludes it from the cart.  refs #33415"),
        c("token", "action", "hg/lib/cart.c", value="<tok>",
          verified=True, note="Login token. Removed from the cart deliberately."),
        c("captcha", "action", "hg/lib/cart.c", value="<s>",
          verified=True, leaks=True,
          note="Suppresses the bot check on user id lookup."),
        c("jsh_pageVertPos", "action", "hg/lib/jsHelper.c", value="<n>",
          verified=True, leaks=True,
          note="Restore vertical scroll position after a form round trip."),
        c("action", "action", "hg/lib/web.c", value="<verb>", leaks=True,
          note="Generic dispatch used by a few of the older pages."),
    ],
}


# ---------------------------------------------------------------------------
# SESSIONS: also cart-level, so also available on any CGI
# ---------------------------------------------------------------------------

SESSIONS = {
    "what": "Session loading is handled inside cartNew(), which means these "
            "work on any CGI and not just hgSession. This is how a shared "
            "session link works.",
    "cmds": [
        c("hgS_doOtherUser", "action", "hg/lib/cart.c", value="submit",
          public=True, verified=True, droppedBy="hg/lib/cart.c:713",
          note="Load a named session belonging to another user. Pair with "
               "hgS_otherUserName and hgS_otherUserSessionName."),
        c("hgS_otherUserName", "action", "hg/lib/cart.c", value="<user>",
          public=True, verified=True, note="Session owner."),
        c("hgS_otherUserSessionName", "action", "hg/lib/cart.c",
          value="<name>", public=True, verified=True,
          note="Session name. Only the action variable is removed after the "
               "load, so this and hgS_otherUserName stay in the live cart on "
               "purpose: the session-load note and the recommended track set "
               "panel read them.  They no longer reach a saved session: since "
               "f60a8267953 (2026-10-12) setAsideSessionJustLoadedMarker() in "
               "hgSession.c takes both out while a named session or a local "
               "file is written and puts them back after.  Sessions saved "
               "before that still hold them."),
        c("hgS_merge", "action", "hg/lib/cart.c",
          verified=True,
          note="Merge the loaded session into the current cart instead of "
               "replacing it."),
        c("hgS_doLoadUrl", "action", "hg/lib/cart.c", value="submit",
          public=True, verified=True, droppedBy="hg/lib/cart.c:1335",
          note="Load session settings from a URL. Pair with hgS_loadUrlName."),
        c("hgS_showRecentViews", "action", "hg/hgTracks/hgTracks.c",
          value="1", verified=True,
          note="Open the Recent Browser Views dialog.  The My Data menu link "
               "(hg/lib/web.c) sends it, and hgTracks removes it as soon as it "
               "is read.  Does nothing unless the hg.conf gate "
               "recentSessions.enable is on."),
        c("hgS_loadUrlName", "action", "hg/lib/cart.c", value="<url>",
          public=True, verified=True, leaks=True,
          note="URL of a saved session settings file. Stays in the session "
               "after the load."),
        # hgSession's three Save-form inputs.  They are form fields, not
        # commands anybody would type on a URL, and the first two sat in
        # urlNamesNotCataloged.txt on that reading until the sessions were
        # counted: they are in almost every saved session there is.  A form
        # field that persists is the same defect as a leaking command, so they
        # are described here rather than accepted as out of scope.
        c("hgS_newSessionName", "action", "hg/hgSession/hgSession.c",
          value="<name>", verified=True, leaks=True,
          partialDrop="cartRemove at hgSession.c:1070 and 1113 covers "
                      "doSaveSessionJson and doRenameSessionJson.  The Save "
                      "form itself does not remove it, and hgSession.c:1063 "
                      "says so in a comment: the sticky cart value would "
                      "otherwise shadow the requested name.  In 6400 of 6607 "
                      "saved sessions.",
          note="Name to save the current session under."),
        c("hgS_newSessionShare", "action", "hg/hgSession/hgSession.c",
          value="1", verified=True, leaks=True,
          partialDrop="cartRemove at hgSession.c:1071, 2414 and 2444 covers "
                      "the JSON endpoints only, not the Save form.  In 6398 "
                      "of 6607 saved sessions.",
          note="Whether the saved session may be shared with others."),
        c("hgS_newSessionDescription", "action",
          "hg/hgSession/hgSession.c", value="<text>", verified=True,
          leaks=True,
          partialDrop="cartRemove at hgSession.c:2547 covers "
                      "doDescribeSessionJson, the AJAX endpoint added with the "
                      "opt-in Sessions page at 9f8d33c8b2b.  doSessionChange "
                      "reads the same variable out of the cart at "
                      "hgSession.c:1833 and never removes it, and it is in "
                      "neither hgSession's excludeVars[] nor doSaveSessionJson's "
                      "cleanup beside its two siblings.  In 165 of 6607 saved "
                      "sessions, 41 of them carrying text the user typed.",
          note="Free-text description for a saved session.  Read from the "
               "request by the JSON endpoint and from the cart by the form "
               "path, which is why it appears both here and in the cart."),
        # The "Share a link" dialog's three request parameters.  All three are
        # read with cgi* and cartRemove'd in the handler, so none of them
        # persists.  hgS_shareAnon sat in urlNamesNotCataloged.txt on the
        # reading that it was internal state, which its cgiBoolean read
        # contradicts; it is described here beside the two that arrived with it.
        c("hgS_shareAnon", "action", "hg/hgSession/hgSession.c",
          verified=True,
          note="Save under the reserved anonymous user \"l\" with a "
               "server-generated token name instead of under the logged-in "
               "user, which is what makes a short /s/l/<token> link.  Implied "
               "when nobody is logged in, so it is only needed to ask for an "
               "anonymous link while logged in.  Removed at "
               "hgSession.c:1107."),
        c("hgS_failIfExists", "action", "hg/hgSession/hgSession.c",
          verified=True,
          note="Answer {\"exists\": true} instead of overwriting a session "
               "the logged-in user already has under the requested name, so "
               "the Share dialog can warn before clobbering one.  Removed at "
               "hgSession.c:1108."),
        c("hgS_snapshotType", "action", "hg/hgSession/hgSession.c",
          value="<type>", verified=True,
          note="Save a lightweight snapshot session holding only one "
               "feature's declared cart variables (hg/lib/snapshotSession.c) "
               "rather than the whole cart, e.g. blat.  The stored name is "
               "forced to the \"__\" snapshot prefix so a token cannot "
               "collide with a real session name, a type no snapshotTypeFind "
               "knows is refused, and so is a save whose required cart "
               "variables are not there yet, rather than minting a link that "
               "would reopen to nothing.  Removed at hgSession.c:1109."),
        # The marker cartNew leaves behind after a full session load, so the
        # next hgTracks page can say what was opened.  It is written by the
        # code rather than typed, but it is an ordinary cart variable, so a
        # request can supply it, which is why it is described here rather than
        # accepted as internal state.  That was the mistake made with
        # hgS_shareAnon above.
        c("hgS_sessionJustLoaded", "action", "hg/hgTracks/hgTracks.c",
          value="on", verified=True,
          note="Set by cartNew at hg/lib/cart.c:973 on a full session load and "
               "not on a merge, and consumed by showSessionLoadNotice on the "
               "next hgTracks page, which removes it so the note is shown "
               "once.  Supplying it on a URL replays the note, and nothing "
               "else: the text is built from hgS_otherUserName and "
               "hgS_otherUserSessionName, which stay in the cart after a load, "
               "and the note is suppressed anyway when a recommended track set "
               "is active.  The hg.conf knob sessionLoadNotice turns the whole "
               "note off.  A trackImgOnly render returns before the remove, so "
               "the marker survives an image-only request and is consumed by "
               "the next full page."),
        # The two mirror endpoints are answered in main() before cartNew, so
        # they are hgSession commands that never meet a cart.  They are
        # described rather than listed in the hgS_* family below because that
        # is the part worth knowing: a node asking for a session list must not
        # create a userDb and sessionDb row here.
        c("hgS_doSessionListJson", "action", "hg/hgSession/hgSession.c",
          verified=True, nocart=True,
          note="Answer this user's saved sessions as JSON.  Read with "
               "cgiOptionalString in main() before the cart exists, and the "
               "CGI exits straight after answering, so a request from another "
               "mirror node makes no cart and no hgcentral row.  hgSession "
               "builds this URL itself at hgSession.c:2628 when it fans out to "
               "the other nodes."),
        c("hgS_doMirrorSessions", "action", "hg/hgSession/hgSession.c",
          verified=True, nocart=True,
          note="Ask this server for the sessions saved on our other servers: "
               "it sends hgS_doSessionListJson to each node, reads the "
               "answers, and returns the combined list as JSON.  Called by "
               "hg/js/hgSession.js:769 for the new Sessions page.  Read "
               "before the cart exists as well, because the fan-out waits on "
               "other servers long enough that it should not hold a cart "
               "open."),
        c("hgS_openCopy", "action", "hg/lib/cart.c", value="<hgsid>",
          verified=True,
          note="Open a copy from this web browser's list of recent browser "
               "views in the request's own hgsid (cartOpenCopy()).  Sent by "
               "the Open buttons of My Data > Restore Previous Session "
               "(hgTracks.js).  Only a copy on the browser's own list is "
               "opened.  cartRemove()d as soon as it is read.  refs #30031"),
        c("hgS_recentViewsJson", "action", "hg/hgSession/hgSession.c",
          verified=True,
          note="Answer the list of recent browser views as JSON, so "
               "hgTracks.js can open the Restore Previous Session dialog "
               "without a reload.  An empty list unless recentSessions.enable "
               "is on.  cartRemove()d before answering.  refs #30031"),
        c("hgS_*", "action", "hg/hgSession/hgSession.h", value="<varies>",
          note="hgSession's own command family. All transient.",
          members=["hgS_doNewSession", "hgS_doSaveLocal", "hgS_doLoadLocal",
                   "hgS_doMainPage", "hgS_doSessionDetail",
                   "hgS_doSessionChange", "hgS_doReSaveSession",
                   "hgS_doSaveSessionJson", "hgS_doRenameSessionJson",
                   "hgS_doAnonName",
                   "hgS_load_*", "hgS_delete_*", "hgS_edit_*", "hgS_share_*",
                   "hgS_gallery_*", "hgS_showDownload_*",
                   "hgS_makeDownload_*", "hgS_doDownload_*", "hgS_cancel"]),
    ],
}


# ---------------------------------------------------------------------------
# hgTracks: navigation
# ---------------------------------------------------------------------------

HGTRACKS_NAV = {
    "what": "The zoom and scroll buttons. These are form button names rather "
            "than anything a user would type, and #37923 proposes collapsing "
            "them behind one hgt.nav= command while keeping every old name "
            "working. The dispatch is a 22-way else-if chain.",
    "cmds": [
        c("hgt.left1", "action", "hg/hgTracks/hgTracks.c", verified=True,
          note="Scroll left, 10% of the window."),
        c("hgt.left2", "action", "hg/hgTracks/hgTracks.c", verified=True,
          note="Scroll left, half a window."),
        c("hgt.left3", "action", "hg/hgTracks/hgTracks.c", verified=True,
          note="Scroll left, a full window."),
        c("hgt.right1", "action", "hg/hgTracks/hgTracks.c",
          verified=True, note="Scroll right, 10%."),
        c("hgt.right2", "action", "hg/hgTracks/hgTracks.c",
          verified=True, note="Scroll right, half a window."),
        c("hgt.right3", "action", "hg/hgTracks/hgTracks.c",
          verified=True, note="Scroll right, a full window."),
        c("hgt.in1", "action", "hg/hgTracks/hgTracks.c", verified=True,
          note="Zoom in 1.5x."),
        c("hgt.in2", "action", "hg/hgTracks/hgTracks.c", verified=True,
          note="Zoom in 3x."),
        c("hgt.in3", "action", "hg/hgTracks/hgTracks.c", verified=True,
          note="Zoom in 10x."),
        c("hgt.inBase", "action", "hg/hgTracks/hgTracks.c",
          verified=True, note="Zoom all the way in to base level."),
        c("hgt.out1", "action", "hg/hgTracks/hgTracks.c", verified=True,
          note="Zoom out 1.5x."),
        c("hgt.out2", "action", "hg/hgTracks/hgTracks.c", verified=True,
          note="Zoom out 3x."),
        c("hgt.out3", "action", "hg/hgTracks/hgTracks.c", verified=True,
          note="Zoom out 10x."),
        c("hgt.out4", "action", "hg/hgTracks/hgTracks.c", verified=True,
          note="Zoom out 100x."),
        c("hgt.dinkLL", "action", "hg/hgTracks/hgTracks.c",
          verified=True, note="Nudge the left edge left by the dink amount."),
        c("hgt.dinkLR", "action", "hg/hgTracks/hgTracks.c",
          verified=True, note="Nudge the left edge right."),
        c("hgt.dinkRL", "action", "hg/hgTracks/hgTracks.c",
          verified=True, note="Nudge the right edge left."),
        c("hgt.dinkRR", "action", "hg/hgTracks/hgTracks.c",
          verified=True, note="Nudge the right edge right."),
        c("hgt.toggleRevCmplDisp", "action", "hg/hgTracks/hgTracks.c",
          public=True, verified=True,
          note="Flip to the reverse complement strand."),
        c("hgt.nextItem", "action", "hg/hgTracks/hgTracks.c",
          value="<track>", verified=True, leaks=True,
          note="Jump to the next item in the named track."),
        c("hgt.prevItem", "action", "hg/hgTracks/hgTracks.c",
          value="<track>", verified=True, leaks=True,
          note="Jump to the previous item in the named track."),
        c("hgt.jump", "action", "hg/hgTracks/hgTracks.c",
          note="The go button next to the position box."),
        c("hgt.refresh", "action", "hg/hgTracks/hgTracks.c",
          note="Plain redraw."),
        c("position", "setting", "hg/hgTracks/hgTracks.c",
          value="<chrom>:<start>-<end>", persists=True, public=True,
          verified=True,
          note="Persists: it is where the user's session is parked. The "
               "special value lastDbPos restores the last position seen on "
               "this assembly."),
    ],
}


# ---------------------------------------------------------------------------
# hgTracks: which tracks are showing
# ---------------------------------------------------------------------------

HGTRACKS_TRACKSET = {
    "what": "Commands that change the visible track set as a whole. Note that "
            "these are actions while the per-track visibility they interact "
            "with persists, which is where the help page's warning about "
            "conflicting cart variables comes from.",
    "cmds": [
        c("hideTracks", "action", "hg/hgTracks/hgTracks.c",
          public=True, verified=True,
          note="Hide everything, then apply whatever per-track visibility is "
               "also on the URL. Read straight from CGI here while the code "
               "around it reads the cart, so the two disagree; #37923 calls "
               "this out as a bug to fix, not a feature to preserve."),
        c("hgt.reset", "action", "hg/hgTracks/hgTracks.c",
          public=True, verified=True,
          note="Reset to this assembly's default track set."),
        c("hgt.hideAll", "action", "hg/hgTracks/hgTracks.c",
          public=True, verified=True, note="Hide every track."),
        c("hgt.hideHub", "action", "hg/hgTracks/hgTracks.c", value="hub_<id>",
          verified=True,
          note="Hide every track of one connected track hub (the groups named "
               "hub_<id> and hub_<id>_*).  The link at the end of the image "
               "height limit and fetch timeout warnings, when "
               "browser.heightCapBeforeFetch is on.  In excludeVars.  refs #38918"),
        c("hgt.defaultImgOrder", "action", "hg/hgTracks/hgTracks.c",
          verified=True, leaks=True, note="Restore the default vertical track order."),
        c("hgt.visAllFromCt", "action", "hg/hgTracks/hgTracks.c",
          note="Set visibility for all custom tracks at once."),
        c("hgt.collapseGroups", "action", "hg/hgTracks/hgTracks.c",
          note="Collapse every track group in the track controls."),
        c("hgt.expandGroups", "action", "hg/hgTracks/hgTracks.c",
          note="Expand every track group."),
        c("hgt.tui", "action", "hg/hgTracks/hgTracks.c",
          note="Jump to the track's configuration page."),
        c("rtsLoad", "action", "hg/hgTracks/hgTracks.c", value="<name>",
          verified=True,
          note="Load a Recommended Track Set by name. Removed from the cart "
               "after use."),
        c("sortExp", "action", "hg/hgTracks/hgTracks.c", value="<track>",
          verified=True, note="Sort the named track by expression score."),
        c("sortSim", "action", "hg/hgTracks/hgTracks.c", value="<track>",
          verified=True, note="Sort the named track by similarity."),
    ],
}


# ---------------------------------------------------------------------------
# hgTracks: image and output mode
# ---------------------------------------------------------------------------

HGTRACKS_IMAGE = {
    "what": "What kind of response hgTracks sends back. Several of these exist "
            "for the browser's own AJAX calls rather than for people.",
    "cmds": [
        c("hgt.psOutput", "action", "hg/hgTracks/hgTracks.c", value="on",
          public=True, verified=True,
          note="Render to PostScript and hand back a PDF. This is what the "
               "PDF/PS link does."),
        c("hgt.contentType", "action", "hg/hgTracks/hgTracks.c",
          value="html|<mime>", verified=True,
          note="Override the Content-Type of the reply."),
        c("hgt.trackImgOnly", "action", "hg/hgTracks/hgTracks.c",
          note="Return just the track image and its map, no page around it. "
               "Used by drag-scroll and by track reordering."),
        c("hgt.ideogramToo", "action", "hg/hgTracks/hgTracks.c",
          note="With trackImgOnly, include the chromosome ideogram."),
        c("hgt.trackNameFilter", "action", "hg/hgTracks/hgTracks.c",
          value="<track>",
          note="Draw only the named track. Used when one track is refreshed "
               "on its own."),
        c("hgt.imageV1", "action", "hg/hgTracks/hgTracks.c",
          verified=True,
          note="Fall back to the pre-drag-scroll single image. Candidate for "
               "removal if nothing still asks for it."),
        c("hgt.internal", "action", "hg/hgTracks/hgTracks.c",
          note="Internal-only rendering flag."),
        c("hideControls", "action", "hg/hgTracks/hgTracks.c",
          note="Draw the image with no surrounding controls."),
        c("hgt.setWidth", "action", "hg/hgTracks/hgTracks.c", value="<n>",
          note="Set the image width for this request."),
        c("hgt.positionInput", "action", "hg/hgTracks/hgTracks.c",
          note="Which position box variant submitted the form."),
        c("dirty", "action", "hg/hgTracks/hgTracks.c",
          note="Legacy form-state marker."),
    ],
}


# ---------------------------------------------------------------------------
# hgTracks: transient, arriving through the cart and deleted after use
# ---------------------------------------------------------------------------

HGTRACKS_TRANSIENT = {
    "what": "These ride in as ordinary cart variables and are removed once "
            "acted on, so they behave as actions even though nothing in "
            "excludeVars says so. Route 3 in the mechanisms above.",
    "cmds": [
        c("addHighlight", "action", "hg/hgTracks/hgTracks.c:cartRemove",
          value="<db>.<chrom>:<start>-<end>#<color>", public=True,
          verified=True,
          note="Add a highlight without discarding the highlights already "
               "there. This is the difference between it and highlight=, "
               "which replaces the whole set."),
        c("findNearest", "action", "hg/hgTracks/hgTracks.c:cartRemove",
          verified=True,
          note="Snap the view to the nearest item when a search lands between "
               "features."),
        c("ss", "action", "hg/hgTracks/hgTracks.c:cartRemove",
          value="<blatResults>", verified=True,
          note="Hand-off of a BLAT result set from hgBlat into the browser."),
        c("hgTracksConfigPage", "action", "hg/hgTracks/hgTracks.c:cartRemove",
          verified=True, note="Open the main configuration page."),
        c("hgTracksConfigMultiRegionPage", "action",
          "hg/hgTracks/hgTracks.c:cartRemove", verified=True,
          note="Open the multi-region configuration dialog."),
        c("chromInfoPage", "action", "hg/hgTracks/hgTracks.c:cartRemove",
          verified=True, note="Show the chromosome list page."),
        c("nonVirtPosition", "action", "hg/hgTracks/hgTracks.c:cartRemove",
          verified=True,
          note="Real-chromosome position carried alongside a virtual one in "
               "multi-region mode."),
        c("nonVirtHighlight", "action", "hg/hgTracks/hgTracks.c:cartRemove",
          verified=True, note="Same idea for highlights."),
        c("multiRegionsBedInput", "action",
          "hg/hgTracks/hgTracks.c:cartRemove", value="<bed>", verified=True,
          note="Multi-region definition pasted in as BED text."),
        c("virtShortDesc", "action", "hg/hgTracks/hgTracks.c:cartRemove",
          verified=True, note="Label for the current virtual chromosome."),
        c("hgt.convertChromToVirtChrom", "action",
          "hg/hgTracks/hgTracks.c:cartRemove", verified=True,
          note="Translate a real position into virtual coordinates."),
        c("emGeneTable", "action", "hg/hgTracks/hgTracks.c:cartRemove",
          verified=True, note="Gene table chosen by an external tool hand-off."),
        c("gvDisclaimer", "action", "hg/hgTracks/hgTracks.c:cartRemove",
          verified=True, note="Acknowledge the variant-data disclaimer."),
    ],
}


# ---------------------------------------------------------------------------
# hgTracks: track search
# ---------------------------------------------------------------------------

TRACK_SEARCH = {
    "what": "The track search page, whose variables are declared centrally in "
            "hg/inc/search.h and excluded by hgTracks.",
    "cmds": [
        c("hgt_tSearch", "action", "hg/inc/search.h", value="<term>",
          verified=True, note="Search tracks in the current assembly."),
        c("hgt_tsPage", "action", "hg/inc/search.h", value="<n>",
          verified=True, note="Result page number."),
        c("hgt_tsAddRow", "action", "hg/inc/search.h", verified=True,
          note="Add a metadata criterion row to the search form."),
        c("hgt_tsDelRow", "action", "hg/inc/search.h", verified=True,
          note="Remove a criterion row."),
        c("hgt_tsEmbed", "action", "hg/hgTracks/searchTracks.c", verified=True,
          note="Draw the track search page for the Advanced Search tab of "
               "the Find Tracks dialog (hg.conf trackFinder), which loads it "
               "in an iframe from trackSearchFacets.js.  The page hides the "
               "menu bar and leaves out its two Cancel buttons, and result "
               "links open in the top window.  The search form carries it on as a hidden "
               "variable.  In hgTracks' excludeVars.  refs #33217"),
        c("hgt.suggest", "action", "hg/hgTracks/hgTracks.c", value="<term>",
          note="Gene-name autocomplete hand-off."),
        c("hgt.suggestTrack", "action", "hg/hgTracks/hgTracks.c",
          value="<track>", note="Track the suggestion came from."),
    ],
}


# ---------------------------------------------------------------------------
# hgTracks: My Annotations
# ---------------------------------------------------------------------------

MY_ANNOTATIONS = {
    "what": "My Annotations (hg.conf doMyVariants): requests from its dialog, "
            "its track manager and its download links.  Most are JSON "
            "endpoints answered in mainMain.c before the cart shell runs.  "
            "Those handlers write the cart back only after a project is "
            "created or deleted, and they remove the request's own "
            "variables first.  The write token myVarToken is in the "
            "baseline: only a POST is accepted with it, and only the "
            "user's own pages have it.  myVarShare and myVarShareCmd are "
            "in hgTracks: everything else.",
    "cmds": [
        c("myVarAddAnnotation", "action", "hg/hgTracks/hgTracks.c",
          verified=True,
          note="Open the create-annotation dialog when the page loads.  The "
               "hgTrackUi page of a user with no annotations links here.  "
               "In hgTracks' excludeVars.  refs #33808"),
        c("myVarManageTracks", "action", "hg/hgTracks/hgTracks.c",
          verified=True,
          note="Open the track manager when the page loads.  The hgTrackUi "
               "page of a track with nothing on this assembly links here.  "
               "In hgTracks' excludeVars.  refs #33808"),
        c("myVarSearchTerm", "action", "hg/hgTracks/hgTracks.c",
          value="<term>", verified=True,
          note="The term the position box searched for, sent by its Search "
               "button so hgTracks can offer to save it as an annotation.  "
               "Coordinates alone are ignored.  In hgTracks' excludeVars.  "
               "refs #33808"),
        c("myVarProjectCmd", "action", "hg/hgTracks/mainMain.c",
          value="getProjects|createProject|renameProject|deleteProject|getItem",
          verified=True, leaks=True,
          partialDrop="cartRemove at myVariantsTrack.c:2988 and 3044 covers "
                      "createProject and deleteProject, the two commands that "
                      "write the cart.  With doMyVariants off the request "
                      "reaches an ordinary hgTracks page, and nothing removes "
                      "it there.",
          note="JSON track manager command, answered by "
               "myVariantsProjectApiHandler() (myVariantsTrack.c).  All but "
               "getProjects and getItem need a POST with myVarToken.  getItem "
               "takes track and itemId and returns one annotation, for a "
               "right-click copy.  refs #33808"),
        c("itemId", "action", "hg/hgTracks/myVariantsTrack.c",
          value="<n>", verified=True, leaks=True,
          partialDrop="Nothing removes it.  getItem answers without saving "
                      "the cart, so it is stored only when it reaches an "
                      "ordinary hgTracks page, as with doMyVariants off.",
          note="Annotation id for myVarProjectCmd=getItem.  refs #33808"),
        c("myVarLabel", "action", "hg/hgTracks/myVariantsTrack.c",
          value="<text>", verified=True, leaks=True,
          partialDrop="cartRemove at myVariantsTrack.c:2989 covers "
                      "createProject only.  A URL that carries it without "
                      "myVarProjectCmd, or with doMyVariants off, reaches an "
                      "ordinary hgTracks page, and nothing removes it there.",
          note="Name for myVarProjectCmd=createProject or renameProject.  "
               "refs #33808"),
        c("projectId", "action", "hg/hgTracks/myVariantsTrack.c",
          value="<n>", verified=True, leaks=True,
          partialDrop="cartRemove at myVariantsTrack.c:3045 covers "
                      "deleteProject only.  A URL that carries it without "
                      "myVarProjectCmd, or with doMyVariants off, reaches an "
                      "ordinary hgTracks page, and nothing removes it there.",
          note="Project for myVarProjectCmd=renameProject or deleteProject, "
               "and for myVarShareCmd when no track is named.  refs #33808"),
        c("person", "action", "hg/hgTracks/myVariantsTrack.c",
          value="<login>", verified=True, leaks=True,
          partialDrop="Nothing removes it.  The share API answers without "
                      "saving the cart, so it is stored only when it reaches an "
                      "ordinary hgTracks page, as with doMyVariants off.",
          note="Login to add, change or take off a shared track's list, for "
               "myVarShareCmd=setPerson or removePerson.  refs #33808"),
        c("restricted", "action", "hg/hgTracks/myVariantsTrack.c",
          value="0|1", verified=True, leaks=True,
          partialDrop="Nothing removes it.  The share API answers without "
                      "saving the cart, so it is stored only when it reaches an "
                      "ordinary hgTracks page, as with doMyVariants off.",
          note="For myVarShareCmd=setGeneralAccess: 1 means only the people on "
               "the list may open the share link.  refs #33808"),
        c("myVarLastProject", "setting", "hg/hgTracks/myVariantsTrack.c",
          value="<n>", persists=True, verified=True,
          note="Id of the project the user last saved into or created.  The "
               "dialog opens on it, and the quick-add paths, which show no "
               "dialog, save into it.  Set by the server; removed when that "
               "project is deleted.  refs #33808"),
        c("myVarResolveInput", "action", "hg/hgTracks/mainMain.c",
          value="<term>", verified=True, leaks=True,
          note="JSON lookup for the dialog: resolve an HGVS term, position or "
               "gene symbol and return the fields to fill in.  Read-only, "
               "needs a login and db.  Leaks as myVarDownload does.  "
               "refs #33808"),
        c("myVarDownload", "action", "hg/hgTracks/mainMain.c",
          value="assembly|all", verified=True, leaks=True,
          note="Download the signed-in user's annotations, for the db in the "
               "request or for every assembly.  The links are built by the "
               "track settings page (hgTrackUi.c) and the right-click menu "
               "(hgTracks.js).  The endpoint exits without saving the cart.  "
               "But nothing excludes the name, so it is stored when it "
               "reaches an ordinary hgTracks page, which happens when "
               "doMyVariants is off.  Adding it to hgTracks' excludeVars "
               "would end that.  refs #33808"),
        c("myVarSep", "action", "hg/hgTracks/myVariantsTrack.c",
          value="tab|csv", verified=True, leaks=True,
          note="Field separator for myVarDownload.  Default tab.  Leaks as "
               "myVarDownload does, and also on a URL without myVarDownload.  "
               "refs #33808"),
        c("myVarDownloadTrack", "action", "hg/hgTracks/myVariantsTrack.c",
          value="<track>", verified=True, leaks=True,
          note="Limit myVarDownload to this one track.  Leaks as "
               "myVarDownload does, and also on a URL without myVarDownload.  "
               "refs #33808"),
    ],
}


# ---------------------------------------------------------------------------
# hgTracks: everything else
# ---------------------------------------------------------------------------

HGTRACKS_MISC = {
    "what": "Odds and ends, several of them tied to features that are gated "
            "off or effectively retired. Good candidates for the deletion "
            "pass in #37923.",
    "cmds": [
        c("hgt.redirectTool", "action", "hg/hgTracks/mainMain.c",
          value="<tool>", verified=True, leaks=True,
          note="Hand the current view off to an external tool."),
        c("hgGenomeClick", "action", "hg/hgTracks/hgTracks.c",
          verified=True, leaks=True, note="Arrived from hgGenome."),
        c("startTutorial", "action", "hg/hgTracks/hgTracks.c",
          value="true", public=True, verified=True, leaks=True,
          note="Open the browser with the interactive tutorial running."),
        c("startClinical", "action", "hg/hgTracks/hgTracks.c",
          value="true", verified=True, leaks=True, note="Clinical tutorial variant."),
        c("startCustomTutorial", "action", "hg/hgTracks/hgTracks.c",
          leaks=True, note="Custom tutorial variant."),
        c("dumpTracks", "action", "hg/hgTracks/hgTracks.c",
          note="Debug dump of the track list. Retirement candidate."),
        c("ctTest", "action", "hg/hgTracks/hgTracks.c",
          note="Custom track test hook. Retirement candidate."),
        c("myVarShare", "action", "hg/hgTracks/hgTracks.c",
          note="myVariants sharing, gated behind the doMyVariants hg.conf "
               "flag. Retirement candidate if that flag is off everywhere."),
        c("myVarShareCmd", "action", "hg/hgTracks/mainMain.c",
          value="<cmd>", verified=True, leaks=True,
          note="myVariants share API command, same gating: getShare, "
               "createShare, setGeneralAccess, setPerson, removePerson, "
               "revokeShare."),
        c("pubsFilterExtId", "action", "hg/hgTracks/pubsTracks.c",
          value="<id>", verified=True, leaks=True,
          note="Restrict the publications track to one article."),
        c("measureTiming", "setting", "hg/hgGateway/hgGateway.c",
          persists=True, public=True, verified=True,
          note="Persists. Adds per-track timing to the page. Commonly pasted "
               "onto a URL for debugging and then forgotten, which is exactly "
               "the confusion this catalog is meant to remove."),
    ],
}


# ---------------------------------------------------------------------------
# loading data by URL
# ---------------------------------------------------------------------------

DATA_LOADING = {
    "what": "Attaching custom tracks and hubs. All of these are consumed and "
            "dropped, but their effect (the attached hub or track) persists in "
            "the session, which is a distinction worth spelling out on the "
            "help page.",
    "cmds": [
        c("hubUrl", "action", "hg/inc/hubConnect.h", value="<url>",
          public=True, verified=True,
          note="Attach a track or assembly hub. Repeatable: several hubUrl= "
               "on one URL attach several hubs."),
        c("hubClear", "action", "hg/inc/hubConnect.h", value="<url>",
          public=True, verified=True,
          note="Detach any hub already attached at that URL, then attach it "
               "fresh. The way to make a link that does not accumulate hubs."),
        c("hgt.customText", "action", "hg/inc/customTrack.h",
          value="<url>|<text>", public=True, verified=True,
          note="Load a custom track, either inline or from a URL."),
        c("hgct_customText", "action", "hg/inc/customTrack.h",
          value="<url>|<text>", alias="hgt.customText", deprecated=True,
          verified=True,
          note="Same thing under a second name. Both keep working; document "
               "hgt.customText only."),
        c("hgt.customFile", "action", "hg/inc/customTrack.h",
          value="<upload>", verified=True, note="File-upload form variant."),
        c("hgct_docText", "action", "hg/inc/customTrack.h", value="<html>",
          verified=True, leaks=True, note="Description page HTML for a custom track."),
        c("hgct_docFile", "action", "hg/inc/customTrack.h",
          value="<upload>", verified=True, leaks=True, note="Same as a file upload."),
        c("hubCheckUrl", "action", "hg/inc/hubConnect.h", value="<url>",
          verified=True, note="Run hubCheck against a hub and show the report."),
        c("validateHubUrl", "action", "hg/hgHubConnect/hgHubConnect.c",
          value="<url>", verified=True, leaks=True, note="Hub validation entry point."),
        c("hgHubConnect.remakeTrackHub", "action", "hg/inc/hubConnect.h",
          value="on", verified=True,
          note="Force the hub's track list to be rebuilt rather than reused."),
        c("hgHub_do_*", "action", "hg/inc/hubConnect.h", value="<varies>",
          note="hgHubConnect's command family.",
          members=["hgHub_do_clear", "hgHub_do_refresh", "hgHub_do_search",
                   "hgHub_do_deleteSearch", "hgHub_do_filter",
                   "hgHub_do_disconnect", "hgHub_do_firstDb",
                   "hgHub_do_decorateDb", "hgHub_do_redirect",
                   "hgHub_do_hubCheck"]),
    ],
}


# ---------------------------------------------------------------------------
# the assembly the URL is talking about
# ---------------------------------------------------------------------------

ASSEMBLY = {
    "what": "Which genome the rest of the URL applies to. All of these persist: "
            "they are the user's current assembly, not a one-off.",
    "cmds": [
        c("db", "setting", "hg/lib/web.c", value="<db>", persists=True,
          public=True, verified=True,
          note="Assembly, e.g. hg38. The one parameter almost every link "
               "should carry."),
        c("org", "setting", "hg/lib/web.c", value="<organism>",
          persists=True, public=True, verified=True, note="Organism name."),
        c("clade", "setting", "hg/lib/web.c", value="<clade>",
          persists=True, public=True, verified=True, note="Clade."),
        c("genome", "setting", "hg/lib/web.c", value="<genome>",
          persists=True, public=True, verified=True,
          note="Assembly hub genome name, for a hub that supplies its own "
               "assembly."),
        c("singleSearch", "action", "hg/lib/hgFind.c", value="<term>",
          verified=True, note="Run one search and go straight to the result."),
    ],
}


# ---------------------------------------------------------------------------
# settings the help page advertises as URL parameters
# ---------------------------------------------------------------------------

SETTINGS_ON_URL = {
    "what": "These are ordinary cart variables. They are in this catalog "
            "because the help page lists them next to the actions above with "
            "no hint that they persist, which is the specific confusion "
            "#37923 exists to fix. Setting one from a link changes that "
            "user's session until something changes it back.",
    "cmds": [
        c("pix", "setting", "hg/hgTracks/hgTracks.c", value="<n>",
          persists=True, public=True, verified=True,
          note="Image width in pixels."),
        c("textSize", "setting", "hg/hgTracks/hgTracks.c", value="<n>",
          persists=True, public=True, verified=True, note="Font size."),
        c("guidelines", "setting", "hg/hgTracks/hgTracks.c", value="on|off",
          persists=True, public=True, verified=True,
          note="The vertical blue guide lines."),
        c("ruler", "setting", "hg/hgTracks/hgTracks.c", value="hide",
          persists=True, public=True, verified=True,
          note="Hide the base position ruler."),
        c("pinnedTrack", "setting", "hg/hgTracks/hgTracks.c", value="<track>",
          persists=True, verified=True,
          note="The one track whose image row stays at the top of the window "
               "while the page scrolls, set by the right-click \"Pin this "
               "track\" item (hgTracks.js rightClick.setPinnedTrack()).  Only "
               "read when hg.conf pinTrackMenu is on."),
        c("highlight", "setting", "hg/hgTracks/hgTracks.c",
          value="<db>.<chrom>:<start>-<end>#<color>|...", persists=True,
          public=True, verified=True,
          note="Replace the highlight set. Use addHighlight to add to it "
               "instead. Colons, hashes and pipes need URL encoding."),
        c("hgFind.matches", "setting", "hg/hgTracks/hgTracks.c",
          value="<name>,<name>", persists=True, public=True, verified=True,
          note="Outline these items by name."),
        c("hgt.labelWidth", "setting", "hg/hgTracks/hgTracks.c", value="<n>",
          persists=True, public=True, verified=True,
          note="Width of the left label area, in characters. The hgt. prefix "
               "makes this look like an action; it is not."),
        c("hgt.oligoMatch", "setting", "hg/hgTracks/hgTracks.c", value="<dna>",
          persists=True, public=True, verified=True,
          note="Pattern for the Short Match track. Pair with "
               "oligoMatch=pack to make the track visible."),
        c("hgt.baseShowPos", "setting", "hg/hgTracks/hgTracks.c",
          persists=True, verified=True,
          note="Show the full position in the base track."),
        c("hgt.baseShowAsm", "setting", "hg/hgTracks/hgTracks.c",
          persists=True, verified=True,
          note="Show assembly name in the base track."),
        c("udcTimeout", "setting", "hg/lib/hui.c", value="<seconds>",
          persists=True, verified=True,
          note="How long to wait on a remote data file."),
        c("virtModeType", "setting", "hg/hgTracks/hgTracks.c",
          value="<mode>", persists=True, verified=True,
          note="Multi-region display mode."),
        c("mrBigGeneTrack", "setting", "hg/hgTracks/hgTracks.c",
          value="<track>", persists=True, verified=True,
          note="bigGenePred track whose transcripts the multi-region modes maneExons and "
               "maneGenes lay out, set by the new multi-region dialog (hg.conf "
               "multiRegionNewUi).  Default and fallback: mane.  refs #38830"),
        c("mrTrack", "setting", "hg/hgTracks/hgTracks.c",
          value="<track>", persists=True, verified=True,
          note="Track whose items the multi-region mode trackItems lays out: a bigBed "
               "family track (native, hub or custom) or a table of items (native, or a "
               "custom track in customTrash).  hg.conf multiRegionNewUi.  refs #38830"),
        c("mrExonNumbers", "setting", "hg/hgTracks/hgTracks.c",
          value="0|1", persists=True, verified=True,
          note="Number the exons in a row above the ruler in the multi-region exon views "
               "(maneExons, exonMostly, singleTrans), default on.  hg.conf "
               "multiRegionNewUi.  refs #38830"),
        c("mrRegionLabels", "setting", "hg/hgTracks/hgTracks.c",
          value="0|1", persists=True, verified=True,
          note="Label each region in a row above the ruler with its BED name and position "
               "in the multi-region modes customUrl and trackItems, default on.  hg.conf "
               "multiRegionNewUi.  refs #38830"),
        c("mrLastMode", "setting", "hg/hgTracks/hgTracks.c",
          value="<mode>", persists=True, verified=True,
          note="The last multi-region mode (a virtModeType), written by hgTracks while in "
               "it.  In the normal view the multi-region dialog opens with it.  hg.conf "
               "multiRegionNewUi.  refs #38830"),
        c("mrTrackPadding", "setting", "hg/hgTracks/hgTracks.c",
          value="<bases>", persists=True, verified=True,
          note="Bases kept on each side of every item in trackItems.  refs #38830"),
        c("hgt.mrTrackSearch", "action", "hg/hgTracks/mainMain.c",
          value="<words>", verified=True,
          note="JSON track search of the multi-region dialog's track menu: the tracks "
               "trackItems can use whose labels contain all words, at most 200.  The "
               "cart is read, not saved.  refs #38830"),
        c("hgt.mrGeneTracks", "action", "hg/hgTracks/mainMain.c",
          value="1", verified=True,
          note="JSON gene track menu of the multi-region dialog: the genePred and "
               "bigGenePred tracks (bigGenePred also from hubs, e.g. hs1) and the quick "
               "picks.  The cart is read, not saved.  refs #38830"),
        c("hgt.mrTranscripts", "action", "hg/hgTracks/mainMain.c",
          value="<track>", verified=True,
          note="JSON transcript menu of the multi-region dialog: the transcripts of the "
               "gene track that overlap hgt.mrPos, at most 500.  refs #38830"),
        c("hgt.mrPos", "action", "hg/hgTracks/config.c",
          value="<chrom:start-end>", verified=True,
          note="Position for hgt.mrTranscripts.  refs #38830"),
        c("multiRegionsBedUrl", "setting", "hg/hgTracks/hgTracks.c",
          value="<url>", persists=True, public=True, verified=True,
          note="Multi-region definition fetched from a URL."),
        c("<track>", "setting", "hg/hgTracks/hgTracks.c",
          value="full|pack|squish|dense|hide", persists=True, public=True,
          verified=True,
          note="Per-track visibility, the most-used URL parameter of all. For "
               "a custom track the name is the generated ct_name_#### form."),
        c("<track>_imgOrd", "setting", "hg/hgTracks/imageV2.c", value="<n>",
          persists=True, public=True, verified=True,
          note="Vertical row order. Needs a value for every visible track to "
               "behave predictably."),
        c("<track>_sel", "setting", "hg/lib/hui.c", value="1",
          persists=True, public=True, verified=True,
          note="Tick a member of a container so it can draw."),
        c("<track>_hideKids", "setting", "hg/hgTracks/hgTracks.c",
          value="1", persists=True, public=True, verified=True,
          note="Collapse a container and hide its children."),
        c("<track>.heightPer", "setting", "hg/inc/wiggle.h", value="<n>",
          persists=True, public=True, verified=True,
          note="Track height in pixels."),
    ],
}


# ---------------------------------------------------------------------------
# other CGIs
# ---------------------------------------------------------------------------

OTHER_CGIS = {
    "hgTables": {
        "what": "The Table Browser. Its whole command family shares the "
                "hgta_do prefix and is stripped from the cart in one call at "
                "hgTables.c:1737, so every member is an action.",
        "cmds": [
            c("hgta_do*", "action", "hg/hgTables/hgTables.c",
              value="<varies>", verified=True,
              note="cartRemovePrefix(cart, hgtaDo) removes the lot after "
                   "dispatch. About 50 members.",
              members=["hgta_doMainPage", "hgta_doTopSubmit",
                       "hgta_doSummaryStats", "hgta_doSchema",
                       "hgta_doSchemaTable", "hgta_doSchemaDb",
                       "hgta_doPasteIdentifiers", "hgta_doPastedIdentiers",
                       "hgta_doClearPasteIdentifierText",
                       "hgta_doUploadIdentifiers", "hgta_doClearIdentifiers",
                       "hgta_doFilterPage", "hgta_doFilterSubmit",
                       "hgta_doFilterMore", "hgta_doClearFilter",
                       "hgta_doIntersectPage", "hgta_doIntersectSubmit",
                       "hgta_doIntersectMore", "hgta_doClearIntersect",
                       "hgta_doCorrelatePage", "hgta_doCorrelateSubmit",
                       "hgta_doCorrelateMore", "hgta_doClearCorrelate",
                       "hgta_doClearContinueCorrelate",
                       "hgta_doSubtrackMergePage",
                       "hgta_doSubtrackMergeSubmit",
                       "hgta_doClearSubtrackMerge", "hgta_doValueHistogram",
                       "hgta_doValueRange", "hgta_doPrintSelectedFields",
                       "hgta_doGalaxySelectedFields",
                       "hgta_doSelectFieldsMore",
                       "hgta_doClearAllField.*", "hgta_doSetAllField.*",
                       "hgta_doGenePredSequence", "hgta_doGenomicDna",
                       "hgta_doGetBed", "hgta_doGetCustomTrackGb",
                       "hgta_doGetCustomTrackTb",
                       "hgta_doGetCustomTrackFile",
                       "hgta_doRemoveCustomTrack", "hgta_doGalaxyQuery",
                       "hgta_doGreatOutput", "hgta_doGreatQuery",
                       "hgta_doGsLogin", "hgta_doLookupPosition",
                       "hgta_doMetaData", "hgta_doSetUserRegions",
                       "hgta_doSubmitUserRegions", "hgta_doClearUserRegions",
                       "hgta_doClearSetUserRegionsText", "hgta_doPal",
                       "hgta_palOut", "hgta_doTest", "hgta_doTableList",
                       "hgta_doTableListQuery", "hgta_doCurl",
                       "hgta_doCurl.*"]),
            c("hgta_table", "setting", "hg/hgTables/hgTables.c", value="<table>",
              persists=True, verified=True,
              note="Selected table on the Table Browser main page.  Also read by "
                   "tableBrowserCaptchaSkip() in hg/lib/cart.c, for its log line "
                   "and to refuse custom tracks (ct_) without an hgsid."),
            c("hgta_track", "setting", "hg/hgTables/hgTables.c",
              value="<track>", persists=True, public=True, verified=True,
              note="Selected track on the Table Browser main page.  A link "
                   "that names a track and no group (e.g. hgta_track=$track on "
                   "a track description page) opens that track's own group."),
            c("hgta_group", "setting", "hg/hgTables/mainPage.c", value="<group>",
              verified=True,
              note="Selected group on the Table Browser main page.  allTracks and "
                   "allTables are special values."),
            c("hgta_metaStatus", "action", "hg/hgTables/hgTables.c",
              verified=True, note="Metadata page state, removed after use."),
            c("hgta_metaVersion", "action", "hg/hgTables/hgTables.c",
              verified=True),
            c("hgta_metaDatabases", "action", "hg/hgTables/hgTables.c",
              verified=True),
            c("hgta_metaTables", "action", "hg/hgTables/hgTables.c",
              verified=True),
            c("fbQual", "action", "hg/lib/featureBits.c",
              value="<qualifier>", verified=True, leaks=True,
              note="featureBits region qualifier for the output options page."),
            c("fbUpBases", "action", "hg/lib/featureBits.c", value="<n>",
              verified=True, leaks=True),
            c("fbDownBases", "action", "hg/lib/featureBits.c",
              value="<n>", verified=True, leaks=True),
            c("fbExonBases", "action", "hg/lib/featureBits.c",
              value="<n>", verified=True, leaks=True),
            c("fbIntronBases", "action", "hg/lib/featureBits.c",
              value="<n>", verified=True, leaks=True),
        ],
    },
    "hgc": {
        "what": "The details page. Its command is the value of g=, which "
                "selects among a long list of handlers, so g is a dispatch "
                "key rather than a boolean.",
        "cmds": [
            c("g", "action", "hg/hgc/hgc.c", value="<track>|<htcVerb>",
              public=True, verified=True,
              note="Which handler runs. A track name shows that track's item "
                   "details; the htc* and get* verbs are internal pages such "
                   "as getDna and htcGeneMrna."),
            c("i", "action", "hg/hgc/hgc.c", value="<item>",
              public=True, verified=True, note="Item name."),
            c("i2", "action", "hg/hgc/hgc.c", value="<item>", leaks=True,
              note="Second item, for paired features."),
            c("aliTable", "action", "hg/hgc/hgc.c", value="<table>",
              verified=True, note="Alignment table to pull the alignment from."),
            c("aliTrack", "action", "hg/hgc/hgc.c", value="<track>",
              verified=True,
              note="Track hgc was called on, put on the alignment links by "
                   "aliTrackParam() at hgc.c:7291.  aliTable above is the table "
                   "name from the assembly the alignments came from, and that "
                   "name usually exists on the assembly being viewed too, so it "
                   "cannot tell a quickLifted alignment track from a native one; "
                   "this can.  Read with cartUsualString and looked up in "
                   "trackHash.  Added with the quickLift alignment details pages, "
                   "refs #38249."),
            c("addp", "action", "hg/hgc/hgc.c", verified=True,
              note="Protein-alignment flag."),
            c("pred", "action", "hg/hgc/hgc.c", value="<table>",
              verified=True, note="Gene prediction table."),
            c("quickLiftCcds", "action", "hg/hgc/hgc.c", verified=True,
              note="quickLift CCDS hand-off."),
            c("doGetBed", "action", "hg/hgc/hgc.c", verified=True, leaks=True,
              note="Return the feature as BED."),
            c("oldFonts", "action", "hg/hgc/barChartClick.c",
              verified=True, leaks=True,
              note="Draw bar chart details with the pre-FreeType fonts, added "
                   "so QA could compare. Retirement candidate."),
            c("hgSeq.maskRepeats", "action", "hg/hgc/hgc.c", verified=False, leaks=True,
              note="Mask repeats in retrieved sequence."),
            c("hgSeq.revComp", "setting", "hg/hgc/hgc.c", value="on",
              persists=True, verified=True,
              note="Get DNA shows the reverse complement. A checkbox: any value, "
                   "\"off\" included, reads as on, and boolshad.hgSeq.revComp "
                   "without it reads as off. With mrSpaceDna it turns each "
                   "region's record over instead."),
            c("mrSpaceDna", "action", "hg/hgc/hgc.c",
              value="<chain name>:<seq>:<start>-<end>", verified=True,
              note="Sent by hgTracks.js View DNA in a multi-region space: the "
                   "space's chain and the window on its synthetic sequence, "
                   "start 0-based. Get DNA then gives one record per region on "
                   "screen, in the strand it is drawn in, rather than the span "
                   "from the first region to the last. In hgc's excludeVars."),
        ],
    },
    "hgTrackUi": {
        "what": "The track configuration page.",
        "cmds": [
            c("g", "action", "hg/hgTrackUi/hgTrackUi.c", value="<track>",
              public=True, verified=True,
              note="Which track's settings page to show."),
            c("track", "action", "hg/hgTrackUi/hgTrackUi.c",
              value="<track>", verified=True, note="Alternate spelling of g."),
            c("fileUrl", "action", "hg/hgTrackUi/hgTrackUi.c",
              value="<url>", verified=True,
              note="Configure a track straight from a data file URL."),
            c("sourceDb", "action", "hg/hgTrackUi/hgTrackUi.c",
              value="<db>", verified=True, note="Assembly the track came from."),
            c("snp125Defaults_coloring", "action",
              "hg/hgTrackUi/hgTrackUi.c", value="Set+defaults",
              verified=True, leaks=True,
              note="The \"Set defaults\" button under the SNP colouring "
                   "section.  snp125ResetColorVarsIfNecessary reads it with "
                   "cgiOptionalString, not from the cart, and says in a "
                   "comment that this is deliberate: only a click in this "
                   "request should clear the colour variables.  But nothing "
                   "then keeps the click out of the session.  It is not in "
                   "hgTrackUi's excludeVars, and would be unreachable there "
                   "even if it were listed, because that array has a stray "
                   "NULL in the middle (hgTrackUi.c:4718) which ends it "
                   "early.  Found in one saved session and four live carts, "
                   "which is harmless in itself: the reset only fires when "
                   "the value arrives on the request, so a stored copy does "
                   "nothing.  Cataloged because a one-shot command that "
                   "persists is the same defect whatever its blast radius.  "
                   "The name looks track-scoped and is not: the prefix is "
                   "the fixed string snp125Defaults."),
        ],
    },
    "hgCustom": {
        "what": "The custom track management page.",
        "cmds": [
            c("hgct_doRemoveCustomTrack", "action",
              "hg/inc/customTrack.h", verified=True,
              note="Delete the selected custom track."),
            c("hgct_table", "action", "hg/inc/customTrack.h",
              value="<table>", verified=True, note="Which custom track."),
            c("hgct_updatedTable", "action", "hg/inc/customTrack.h",
              value="<table>", verified=True, leaks=True),
            c("op", "action", "hg/hgCustom/hgCustom.c", value="<verb>",
              verified=True, leaks=True, note="Which operation the page should perform."),
            c("SubmitFile", "action", "hg/hgCustom/hgCustom.c",
              verified=True, note="Upload button."),
            c("ContinueWithWarn", "action", "hg/hgCustom/hgCustom.c",
              verified=True, note="Proceed despite parse warnings."),
        ],
    },
    "hgConvert / hgLiftOver": {
        "what": "Coordinate conversion between assemblies.",
        "cmds": [
            c("hglft_doConvert", "action", "hg/hgConvert/hgConvert.c",
              verified=True, note="Run the conversion."),
            c("hglft_toDb", "action", "hg/hgConvert/hgConvert.c",
              value="<db>", verified=True, leaks=True, note="Destination assembly."),
            c("hglft_toOrg", "action", "hg/hgConvert/hgConvert.c",
              value="<organism>", verified=True, leaks=True),
            c("hglft_userData", "action", "hg/hgLiftOver/hgLiftOver.c",
              value="<text>", verified=True, note="Pasted coordinates."),
            c("hglft_dataFile", "action", "hg/hgLiftOver/hgLiftOver.c",
              value="<upload>", verified=True),
            c("hglft_errorHelp", "action", "hg/hgLiftOver/hgLiftOver.c",
              verified=True, note="Show the error help text."),
        ],
    },
    "hgBlat / hgPcr": {
        "what": "Sequence alignment and primer search.",
        "cmds": [
            c("userSeq", "action", "hg/hgBlat/hgBlat.c", value="<seq>",
              public=True, verified=True, note="Query sequence."),
            c("type", "action", "hg/hgBlat/hgBlat.c", value="<queryType>",
              verified=True, note="Query type, e.g. DNA or protein."),
            c("seqFile", "action", "hg/hgBlat/hgBlat.c",
              value="<upload>", verified=True),
            c("Lucky", "action", "hg/hgBlat/hgBlat.c", verified=True,
              note="Jump straight to the best hit."),
            c("Clear", "action", "hg/hgBlat/hgBlat.c", verified=True),
            c("showPage", "action", "hg/hgBlat/hgBlat.c", verified=True),
            c("changeInfo", "action", "hg/hgBlat/hgBlat.c",
              verified=True),
            c("blatNewPage", "setting", "hg/hgBlat/hgBlat.c", value="0|1",
              persists=True, verified=True,
              note="Which results page to draw: the classic hyperlink list or "
                   "the sortable table.  A preference on purpose, so the "
                   "choice sticks for later searches, and hgBlat carries it "
                   "across a session load (hgBlat.c:2679).  hgc reads it too, "
                   "to match the alignment display (hgc.c:9234)."),
            c("blatReopen", "action", "hg/hgBlat/hgBlat.c",
              verified=True,
              note="Re-render the results already in the cart, rather than "
                   "running a new search.  How the banner and the table's "
                   "'Old BLAT result page' link switch format without "
                   "resubmitting the query."),
            c("blatCt", "action", "hg/hgBlat/hgBlat.c", value="<track>",
              verified=True,
              note="Rebuild the results table from one BLAT results custom "
                   "track of this cart, by its name.  The 'Back to BLAT "
                   "results' link on that track's hgc item page and the "
                   "hgTracks right-click menu send it.  Only a track tagged "
                   "blatResult=on whose bigDataUrl is a trash or session-data "
                   "file is used.  In hgBlat's excludeVars."),
            c("blatCtPsl", "action", "hg/hgBlat/hgBlat.c", value="<file>",
              verified=True,
              note="Like blatCt, but finds the BLAT results track by the "
                   "base name of its search's .pslx (the track's blatPsl "
                   "setting, without the suffix), which a rename keeps, "
                   "while the track id in blatCt changes with the name.  "
                   "Wins over blatCt.  hgc's 'Back to BLAT results' link "
                   "sends both, and hgBlat.js adds it to the address bar of "
                   "a page reopened from the track.  Letters, digits and '_' "
                   "only.  In hgBlat's excludeVars."),
            c("blatPslId", "action", "hg/hgBlat/hgBlat.c", value="<file>",
              verified=True, leaks=True,
              note="Half of the stable shareable link: with blatFaId, rebuild "
                   "the table straight from the named trash .pslx and .fa, "
                   "with no session and no sessionData behind it.  Both must "
                   "be present or the normal search flow runs.  One-shot by "
                   "intent, but hgBlat's excludeVars (hgBlat.c:3077) lists "
                   "the older u and s share parameters and not these two, so "
                   "the trash file names are written into the user's session."),
            c("blatFaId", "action", "hg/hgBlat/hgBlat.c", value="<file>",
              verified=True, leaks=True,
              note="The .fa half of the blatPslId share link.  Leaks for the "
                   "same reason."),
            c("blatMin", "action", "hg/hgBlat/hgBlat.c", value="<n>",
              verified=True,
              note="The search's minimum score in the blatPslId share link, "
                   "copied to blatMinMatch, since the reader's cart has none.  "
                   "In hgBlat's excludeVars."),
            c("blatDeleteCt", "action", "hg/hgBlat/hgBlat.c",
              value="<track>", verified=True,
              note="Delete this BLAT results track (hgBlat.js 'Delete track').  "
                   "Needs blatCtDb.  In excludeVars."),
            c("blatRenameCt", "action", "hg/hgBlat/hgBlat.c",
              value="<track>", verified=True,
              note="Rename this BLAT results track to blatCtLabel / "
                   "blatCtDescription ('Rename BLAT Track').  Needs blatCtDb.  "
                   "In excludeVars."),
            c("blatCtLabel", "action", "hg/hgBlat/hgBlat.c", value="<text>",
              verified=True, note="New name for blatRenameCt."),
            c("blatCtDescription", "action", "hg/hgBlat/hgBlat.c",
              value="<text>", verified=True,
              note="New description for blatRenameCt."),
            c("blatCtDb", "action", "hg/hgBlat/hgBlat.c", value="<db>",
              verified=True,
              note="Assembly of the track for blatDeleteCt and blatRenameCt, "
                   "since the cart's assembly may have changed in another "
                   "tab.  Read before getDbAndGenome, so it is not stored."),
            c("blatBuildDb", "action", "hg/hgc/hgc.c", value="<db>",
              verified=True,
              note="Sent by hgBlat to hgc's buildBigPsl: build the results "
                   "track for the assembly of the search, and put the cart's "
                   "db back afterwards.  In hgc's excludeVars."),
            c("blatTrackMin", "action", "hg/hgc/hgc.c", value="<n>",
              verified=True,
              note="Sent by hgBlat to hgc's buildBigPsl: the search's minimum "
                   "score, set as the track's filter.match, so the track hides "
                   "the hits the results table hides.  In hgc's excludeVars."),
            c("wp_f", "action", "hg/hgPcr/hgPcr.c", value="<primer>",
              public=True, verified=True, note="Forward primer."),
            c("wp_r", "action", "hg/hgPcr/hgPcr.c", value="<primer>",
              public=True, verified=True, note="Reverse primer."),
            c("wp_showPage", "action", "hg/hgPcr/hgPcr.c", verified=True),
        ],
    },
    "hgGateway / hgSearch / hgChooseDb": {
        "what": "The gateway and search pages, which share a cartJson command "
                "channel.",
        "cmds": [
            c("hggw_term", "action", "hg/hgGateway/hgGateway.c",
              value="<term>", verified=True,
              note="Species or assembly search term for the gateway's "
                   "autocomplete.  Read before the cart is loaded, to keep the "
                   "lookup fast, and in hgGateway's excludeVars.  Spelled "
                   "SEARCH_TERM in the source, which is why this row used to "
                   "say hgt_tSearch: that name is the track search's, and a "
                   "pooled #define table answered for both."),
            c("hgcd_term", "action", "hg/hgChooseDb/hgChooseDb.c",
              value="<term>", verified=True,
              note="The same search term on hgChooseDb, which spells its own "
                   "SEARCH_TERM differently.  In that CGI's excludeVars."),
            c("cjCmd", "action", "hg/inc/cartJson.h", value="<json>",
              verified=True,
              note="cartJson command channel, used by the page's own AJAX."),
            c("search", "action", "hg/hgSearch/hgSearch.c", value="<term>",
              public=True, verified=True, leaks=True,
              note="Search term for the search results page."),
        ],
    },
    "hgIntegrator / hgVai": {
        "what": "Data Integrator and Variant Annotation Integrator.",
        "cmds": [
            c("hgi_doQuery", "action", "hg/hgIntegrator/hgIntegrator.c",
              verified=True, note="Run the integrator query."),
            c("hgva_startQuery", "action", "hg/hgVai/hgVai.c",
              verified=True, note="Run the annotation query."),
        ],
    },
    "hgCollection": {
        "what": "The track collection builder.",
        "cmds": [
            c("cmd", "action", "hg/hgCollection/hgCollection.c",
              value="<verb>", verified=True, note="Which operation to run."),
            c("track", "action", "hg/hgCollection/hgCollection.c",
              value="<track>", verified=True),
            c("collection", "action", "hg/hgCollection/hgCollection.c",
              value="<name>", verified=True),
            c("jsonp", "action", "hg/hgCollection/hgCollection.c",
              value="<callback>", verified=True,
              note="JSONP callback name for the AJAX replies."),
        ],
    },
    "hgApi": {
        "what": "The older internal JSON helper, distinct from hubApi.",
        "cmds": [
            c("cmd", "action", "hg/hgApi/hgApi.c", value="<verb>",
              verified=True, note="Which query to answer."),
            c("track", "action", "hg/hgApi/hgApi.c", value="<track>",
              verified=True),
            c("table", "action", "hg/hgApi/hgApi.c", value="<table>",
              verified=True),
            c("name", "action", "hg/hgApi/hgApi.c", value="<name>",
              verified=True),
            c("chrom", "action", "hg/hgApi/hgApi.c", value="<chrom>",
              verified=True),
            c("num", "action", "hg/hgApi/hgApi.c", value="<n>",
              verified=True),
            c("var", "action", "hg/hgApi/hgApi.c", value="<var>",
              verified=True),
            c("offset", "action", "hg/hgApi/hgApi.c", value="<n>",
              verified=True, leaks=True),
            c("symbol", "action", "hg/hgApi/hgApi.c", value="<sym>",
              verified=True, leaks=True),
            c("fileSearch", "action", "hg/hgApi/hgApi.c", verified=True),
            c("showShortLabel", "action", "hg/hgApi/hgApi.c",
              verified=True),
            c("showLongLabel", "action", "hg/hgApi/hgApi.c",
              verified=True),
        ],
    },
    "hgLogin": {
        "what": "Sign-in.  Unusual in that most of these are not typed by a "
                "user or emitted by us: they arrive on a redirect from an "
                "external identity provider, or from a signed link in a "
                "message we mailed.  So the values are attacker-reachable by "
                "construction, and each one's authorization is checked in the "
                "code rather than assumed from the fact that it is on our "
                "URL.  The whole family is live only where the mirror has "
                "configured it: login.oauth.providers for the social ones, "
                "login.emailLink for the mail ones.",
        "cmds": [
            c("provider", "action", "hg/hgLogin/hgLogin.c",
              value="<name>", verified=True,
              note="Which configured provider to start a social login with, "
                   "in oauthStart.  Refused unless oauthProviderEnabled(), so "
                   "an unknown name cannot start a redirect."),
            c("code", "action", "hg/hgLogin/hgLogin.c", value="<code>",
              verified=True,
              note="The provider's authorization code, handed back on its "
                   "redirect and exchanged server-side for the user's "
                   "identity."),
            c("state", "action", "hg/hgLogin/hgLogin.c", value="<nonce>",
              verified=True,
              note="The anti-CSRF nonce, compared against the oauth_state "
                   "cart variable that oauthStart saved and then removes, so "
                   "it is single use."),
            c("oauth_state", "setting", "hg/hgLogin/hgLogin.c",
              value="<nonce>", persists=True, verified=True,
              note="The server's copy of the nonce above, saved by oauthStart "
                   "so it survives the round trip to the provider and removed "
                   "by oauthReturn once it has been used.  hgLogin writes it "
                   "and nothing else does: a copy arriving with the request "
                   "is dropped in dropRequestSuppliedFlowVars before anything "
                   "reads it, so what the check compares against is always "
                   "the value oauthStart stored.  Listed here rather than in "
                   "urlNamesNotCataloged.txt, where it sat until #38037, "
                   "because a cart variable is reachable from a URL by "
                   "default and calling this one out of scope is what hid "
                   "that."),
            c("oauth_provider", "setting", "hg/hgLogin/hgLogin.c",
              value="<name>", persists=True, verified=True,
              note="Which provider the login in flight belongs to, saved by "
                   "oauthStart alongside oauth_state, removed with it, and "
                   "server-owned in the same way.  The dispatcher in doMiddle "
                   "reads it to tell a provider's redirect back to us from "
                   "any other request carrying a code or error parameter."),
            c("error", "action", "hg/hgLogin/hgLogin.c", value="<code>",
              verified=True, leaks=True,
              note="The provider redirected back with an error instead of a "
                   "code, for instance because the user declined.  Shown "
                   "rather than dropped, so the user is not silently sent to "
                   "the signup page.  hgLogin's excludeVars (hgLogin.c:47) "
                   "covers code, state and provider but not this, so a string "
                   "chosen by whoever wrote the redirect is kept in the "
                   "user's session."),
            c("error_description", "action", "hg/hgLogin/hgLogin.c",
              value="<text>", verified=True, leaks=True,
              note="The provider's human-readable error text, printed through "
                   "htmlEncode.  Leaks into the session for the same reason "
                   "as error."),
            c("newEmail", "action", "hg/hgLogin/hgLogin.c",
              value="<email>", verified=True,
              note="The address a change-of-email confirmation link is "
                   "claiming.  Authorized by sig rather than by a login "
                   "cookie, on purpose, so the link works from the new "
                   "mailbox in any browser."),
            c("exp", "action", "hg/hgLogin/hgLogin.c", value="<epoch>",
              verified=True,
              note="When that confirmation link stops working.  Inside the "
                   "signed material, so it cannot be pushed out by editing "
                   "the URL."),
            c("sig", "action", "hg/hgLogin/hgLogin.c", value="<hmac>",
              verified=True,
              note="The signature over user, newEmail and exp that "
                   "authorizes the change.  Checked before anything else in "
                   "the link is trusted."),
            c("recovEmail", "action", "hg/hgLogin/hgLogin.c",
              value="<email>", verified=True,
              note="The recovery address a confirmation link is claiming, on "
                   "the hgLogin.do.confirmRecovEmail path.  The same shape as "
                   "newEmail above, and authorized by the same sig and exp "
                   "pair, so the link works from the new mailbox with no "
                   "login cookie.  The signed material also covers the "
                   "address currently on the account and whether it was "
                   "confirmed, so changing the recovery address retires every "
                   "link outstanding against the old one.  The address is "
                   "written to gbMembers only after the signature checks out "
                   "and spc_email_isvalid accepts it.  hgLogin's excludeVars "
                   "(hgLogin.c:47) lists it, so it does not stay in the "
                   "session."),
        ],
    },
    "smaller CGIs": {
        "what": "One or two commands each.",
        "cmds": [
            c("resource", "action", "hg/hgLinkIn/hgLinkIn.c",
              value="<kind>", public=True, verified=True,
              note="hgLinkIn: what kind of external identifier follows."),
            c("id", "action", "hg/hgLinkIn/hgLinkIn.c", value="<id>",
              public=True, verified=True,
              note="hgLinkIn: the external identifier to resolve."),
            c("ajaxSection", "action", "hg/hgGene/hgGene.h",
              value="<section>", verified=True,
              note="hgGene: render one section of the gene page."),
            c("showAllRef", "action", "hg/hgGene/gad.c", value="Y",
              verified=True, leaks=True, note="hgGene: show all references, not the first few."),
            c("clearCache", "action", "hg/hgFileUi/hgFileUi.c",
              verified=True, note="hgFileUi and hgFileSearch: drop cached metadata."),
            c("noDisplay", "action", "hg/cartDump/cartDump.c",
              verified=True,
              note="cartDump: do the work without printing the cart."),
            c("backgroundExec", "action", "hg/hgSession/hgSession.c",
              value="<cmd>", verified=True,
              note="hgSession: run a long save in the background."),
            c("backgroundProgress", "action", "hg/hgSession/hgSession.c",
              value="<url>", verified=True,
              note="hgSession: poll a background job's progress."),
            c("hgS_sessionDataDbSuffix", "action",
              "hg/hgSession/hgSession.c", value="<suffix>", verified=True),
            c("hgLogin.do.*", "action", "hg/hgLogin/hgLogin.c",
              value="<varies>", note="hgLogin's command family."),
            c("debug", "action", "hg/hgTracks/extTools.c", verified=True,
              note="extTools and a few others: show debugging output."),
            c("prefix", "action", "hg/hgSuggest/hgSuggest.c", value="<text>",
              verified=True, nocart=True,
              note="hgSuggest: gene name prefix to complete. The whole CGI is "
                   "URL-driven and keeps no cart."),
        ],
    },
}


# ---------------------------------------------------------------------------
# hubApi, which is a REST API rather than a cart CGI
# ---------------------------------------------------------------------------

HUBAPI = {
    "what": "The public REST API at /cgi-bin/hubApi. The endpoint is chosen by "
            "path (/list/..., /getData/..., /search, /findGenome) and these are "
            "its query arguments. No cart is involved, so nothing here "
            "persists. Names come from hg/hubApi/dataApi.h.",
    "cmds": [
        # documented on goldenPath/help/api.html
        c("hubUrl", "action", "hg/hubApi/dataApi.h", value="<url>",
          public=True, verified=True,
          note="Track hub or assembly hub URL."),
        c("genome", "action", "hg/hubApi/dataApi.h", value="<name>",
          public=True, verified=True,
          note="Assembly in the browser or in a hub. With "
               "/list/genarkGenomes it tests whether that genome exists."),
        c("track", "action", "hg/hubApi/dataApi.h", value="<trackName>",
          public=True, verified=True,
          note="Which data track, in a hub or a browser assembly."),
        c("trackLeavesOnly", "action", "hg/hubApi/dataApi.h", value="1",
          public=True, verified=True,
          note="On /list/tracks, list only tracks and omit the container "
               "information."),
        c("chrom", "action", "hg/hubApi/dataApi.h", value="<chrN>",
          public=True, verified=True,
          note="Chromosome, for sequence or track data."),
        c("start", "action", "hg/hubApi/dataApi.h", value="<n>",
          public=True, verified=True,
          note="Start coordinate. Zero-based here, unlike the browser's own "
               "display."),
        c("end", "action", "hg/hubApi/dataApi.h", value="<n>",
          public=True, verified=True, note="End coordinate, one-based."),
        c("revComp", "action", "hg/hubApi/dataApi.h", value="1",
          public=True, verified=True,
          note="On /getData/sequence, return the reverse complement."),
        c("maxItemsOutput", "action", "hg/hubApi/dataApi.h", value="<n>",
          public=True, verified=True,
          note="Cap the number of items returned. Default and maximum are "
               "1,000,000; -1 asks for the maximum."),
        c("format", "action", "hg/hubApi/dataApi.h", value="text",
          public=True, verified=True,
          note="On /list/files, return a plain text listing instead of JSON."),
        c("jsonOutputArrays", "action", "hg/hubApi/dataApi.h", value="1",
          public=True, verified=True,
          note="On /getData/track, return each item as an array rather than "
               "an object."),
        c("search", "action", "hg/hubApi/dataApi.h", value="<term>",
          public=True, verified=True,
          note="On /search, the term to look for. Needs genome= too."),
        c("categories", "action", "hg/hubApi/dataApi.h",
          value="helpDocs|publicHubs|trackDb", public=True, verified=True,
          note="On /search, restrict the search to one category."),
        c("q", "action", "hg/hubApi/dataApi.h", value="<query>",
          public=True, verified=True,
          note="On /findGenome, the assembly search string. Supports +term, "
               "-term and trailing wildcards."),
        c("statsOnly", "action", "hg/hubApi/dataApi.h", value="1",
          public=True, verified=True,
          note="On /findGenome, return counts rather than the matches."),
        c("browser", "action", "hg/hubApi/dataApi.h", value="<value>",
          public=True, verified=True,
          note="On /findGenome, restrict by whether a browser exists."),
        c("year", "action", "hg/hubApi/dataApi.h", value="<yyyy>",
          public=True, verified=True,
          note="On /findGenome, restrict to assemblies from one year."),
        c("category", "action", "hg/hubApi/dataApi.h",
          value="reference|representative", public=True, verified=True,
          note="On /findGenome, restrict by NCBI assembly category."),
        c("status", "action", "hg/hubApi/dataApi.h",
          value="reference|representative", public=True, verified=True,
          note="On /findGenome, restrict by NCBI assembly status."),
        c("level", "action", "hg/hubApi/dataApi.h",
          value="complete|chromosome|scaffold|contig", public=True,
          verified=True,
          note="On /findGenome, restrict by NCBI assembly level."),

        # present in dataApi.h but absent from the public API help page
        c("skipContext", "action", "hg/hubApi/dataApi.h", value="1",
          note="Not documented on the API help page."),
        c("liftable", "action", "hg/hubApi/dataApi.h", value="1",
          note="Not documented on the API help page."),
        c("fromGenome", "action", "hg/hubApi/dataApi.h", value="<name>",
          note="Lift source assembly. Not documented on the help page."),
        c("toGenome", "action", "hg/hubApi/dataApi.h", value="<name>",
          note="Lift destination assembly. Not documented on the help page."),
        c("filter", "action", "hg/hubApi/dataApi.h", value="<expr>",
          note="Not documented on the API help page."),
        c("fileType", "action", "hg/hubApi/dataApi.h", value="<type>",
          note="Not documented on the API help page."),
        c("userSeq", "action", "hg/hubApi/dataApi.h", value="<seq>",
          note="Not documented on the API help page."),
        c("apiKey", "action", "hg/hubApi/dataApi.h", value="<key>",
          note="Not documented on the API help page."),
        c("asmId", "action", "hg/hubApi/dataApi.h", value="<id>",
          note="Assembly request endpoint, not the public data API."),
        c("name", "action", "hg/hubApi/dataApi.h", value="<name>",
          note="Assembly request endpoint."),
        c("betterName", "action", "hg/hubApi/dataApi.h", value="<name>",
          note="Assembly request endpoint."),
        c("email", "action", "hg/hubApi/dataApi.h", value="<addr>",
          note="Assembly request endpoint."),
        c("comment", "action", "hg/hubApi/dataApi.h", value="<text>",
          note="Assembly request endpoint."),
        c("returnTo", "action", "hg/hubApi/dataApi.h", value="<url>",
          note="Assembly request endpoint."),
        c("requestType", "action", "hg/hubApi/dataApi.h", value="<type>",
          note="ottoRequest relay, used between the Euro and Asia nodes and "
               "the RR rather than by users."),
        c("relaySecret", "action", "hg/hubApi/dataApi.h", value="<secret>",
          note="ottoRequest relay shared secret. Internal."),
    ],
}


# ---------------------------------------------------------------------------
# assembly
# ---------------------------------------------------------------------------

SECTIONS = [
    ("Works on any CGI", GLOBAL),
    ("Sessions", SESSIONS),
    ("Which assembly", ASSEMBLY),
    ("hgTracks: navigation", HGTRACKS_NAV),
    ("hgTracks: which tracks show", HGTRACKS_TRACKSET),
    ("hgTracks: image and output", HGTRACKS_IMAGE),
    ("hgTracks: consumed then dropped", HGTRACKS_TRANSIENT),
    ("hgTracks: track search", TRACK_SEARCH),
    ("hgTracks: My Annotations", MY_ANNOTATIONS),
    ("hgTracks: everything else", HGTRACKS_MISC),
    ("Loading custom tracks and hubs", DATA_LOADING),
    ("Settings the help page calls URL parameters", SETTINGS_ON_URL),
]


def build():
    # hubApi is a REST API with no cart behind it, so none of its arguments can
    # persist and the audit must not expect an excludeVars entry for them.
    for e in HUBAPI["cmds"]:
        e["nocart"] = True
    cat = {
        "ticket": "#37923",
        "mechanisms": MECHANISMS,
        "boundary": BOUNDARY,
        "sections": [{"title": t, "what": s["what"], "cmds": s["cmds"]}
                     for t, s in SECTIONS],
        "otherCgis": {k: v for k, v in OTHER_CGIS.items()},
        "hubApi": HUBAPI,
    }
    return cat


def all_cmds(cat):
    out = []
    for s in cat["sections"]:
        out.extend(s["cmds"])
    for g in cat["otherCgis"].values():
        out.extend(g["cmds"])
    out.extend(cat["hubApi"]["cmds"])
    return out


def counts(cat):
    cmds = all_cmds(cat)
    pub = [e for e in cmds if e["public"]]
    return {
        "total": len(cmds),
        "actions": len([e for e in cmds if e["kind"] == "action"]),
        "settings": len([e for e in cmds if e["kind"] == "setting"]),
        "persists": len([e for e in cmds if e["persists"]]),
        "leaks": len([e for e in cmds if e.get("leaks")]),
        "public": len(pub),
        "publicUnverified": len([e for e in pub if not e["verified"]]),
        "unverified": len([e for e in cmds if not e["verified"]]),
        "deprecated": len([e for e in cmds if e.get("deprecated")]),
        "familyMembers": sum(len(e.get("members", [])) for e in cmds),
        "sections": len(cat["sections"]) + len(cat["otherCgis"]) + 1,
    }


# ---------------------------------------------------------------------------
# checks
# ---------------------------------------------------------------------------

def check(cat, out=sys.stderr):
    """Internal consistency.  Returns a problem count."""
    bad = 0
    cmds = all_cmds(cat)

    for e in cmds:
        if e["kind"] not in ("action", "setting"):
            print("bad kind %r on %s" % (e["kind"], e["name"]), file=out)
            bad += 1
        # an action that persists by design is a contradiction; an action that
        # leaks is a defect we are recording on purpose, so leaks and persists
        # are mutually exclusive
        if e["kind"] == "action" and e["persists"]:
            print("%s is an action but marked persists; did you mean leaks?"
                  % e["name"], file=out)
            bad += 1
        if e.get("leaks") and e["persists"]:
            print("%s cannot both leak and persist by design" % e["name"],
                  file=out)
            bad += 1
        if e.get("leaks") and e["kind"] != "action":
            print("%s is marked leaks but is not an action" % e["name"],
                  file=out)
            bad += 1
        if e["kind"] == "setting" and not e["persists"]:
            print("%s is a setting but not marked persists" % e["name"],
                  file=out)
            bad += 1
        if e["public"] and not e.get("note"):
            print("%s is public but has no description" % e["name"], file=out)
            bad += 1
        if not e["src"]:
            print("%s has no src" % e["name"], file=out)
            bad += 1

    # an alias must point at something real
    names = set(e["name"] for e in cmds)
    for e in cmds:
        if e.get("alias") and e["alias"] not in names:
            print("%s aliases unknown %s" % (e["name"], e["alias"]), file=out)
            bad += 1

    # duplicate names inside one section are a curation slip
    for s in cat["sections"]:
        seen = set()
        for e in s["cmds"]:
            if e["name"] in seen:
                print("duplicate %s in section %r" % (e["name"], s["title"]),
                      file=out)
                bad += 1
            seen.add(e["name"])
    return bad


def read_baseline(path=BASELINE_FILE):
    """The tree names already known to be outside the catalog's scope."""
    names = set()
    try:
        with open(path) as f:
            for line in f:
                line = line.split("#", 1)[0].strip()
                if line:
                    names.add(line)
    except OSError:
        pass                    # no baseline yet: every tree name is new
    return names


def write_baseline(names, sites=None, path=BASELINE_FILE):
    """Write the baseline, annotating each name with the file that reads it.

    The comment carries the file but not the line, so that ordinary edits above
    a read do not rewrite hundreds of lines here and bury the one name that
    actually changed.
    """
    with open(path, "w") as f:
        f.write("""\
# urlNamesNotCataloged.txt - CGI variable names the tree reads that
# urlCommandCatalog.py deliberately does not describe: form fields, debug
# switches, and the arguments of utility CGIs that are not browser URL
# parameters.  Refs #37923.
#
# urlCommandCatalog.py --reconcile complains about any name in neither the
# catalog nor this file, so this is what keeps a nightly run quiet until
# something actually changes.  Regenerate with --update-baseline, then read the
# diff before committing: a name appearing here is a decision that it does not
# belong on a URL, and a name disappearing means its read went away.
#
# The first version of this file was accepted wholesale, as a snapshot of the
# gap on the day reconcile learned to fail.  So a name being in here is not
# evidence that anybody has looked at it; only the ones added since, which
# arrive a few at a time in a reviewable diff, carry that weight.
#
# The comment on each line is the file that reads it, as a hint for whoever
# reviews the next change to this file.  Names under hg/hgTracks, hg/hgc,
# hg/hgTrackUi, hg/hgTables and hg/lib are worth a second look, since those are
# the CGIs whose parameters the catalog is supposed to cover.
""")
        sites = sites or {}
        for n in sorted(names):
            where = sites.get(n, "").rsplit(":", 1)[0]
            if where:
                f.write("%-34s # %s\n" % (n, where))
            else:
                f.write("%s\n" % n)


def tree_names(cat):
    """(tree names, name -> file:line, catalog names, raw harvest, reads).

    reads maps each name to every file:line that reads it, excludeVars[]
    entries left out.  None in place of the tuple means the harvester could
    not be imported.  Shared by reconcile and
    --update-baseline so the two cannot disagree about what counts as a name.
    """
    try:
        import harvestUrlCommands as h
    except ImportError:
        print("harvestUrlCommands.py not importable from here", file=sys.stderr)
        return None
    found, _ = h.harvest()

    # stand-ins that are not literal parameter names, and {ident} names the
    # harvester could not resolve to a literal
    def literal(n):
        return not any(ch in n for ch in "<*") and not n.startswith("{")

    # Which of several reads gets cited has to be a property of the name, not
    # of the order the walk happened to find the files in.  This string is
    # written into urlNamesNotCataloged.txt, and a first-one-wins pick rewrote
    # thirty of its lines whenever the file was regenerated from a different
    # checkout of the same commit, which buries the one name that changed.
    # The file header tells whoever reviews the baseline to look twice at a
    # name read under the CGIs this catalog covers, so when a name is read in
    # several places, one of those wins the citation.
    watched = ("hg/hgTracks/", "hg/hgc/", "hg/hgTrackUi/", "hg/hgTables/",
               "hg/lib/")

    def site_key(src):
        path, _, line = src.rpartition(":")
        return (0 if path.startswith(watched) else 1, path,
                int(line) if line.isdigit() else 0)

    # A name's place in an excludeVars[] array is not a read.  The array sits
    # near the top of its file, so letting it compete made it the lowest line
    # and the citation for every name it lists: hgLogin.c:47 stood in for
    # eight names read hundreds of lines further down.  It is cited only when
    # the scan finds no read at all.
    reads = collections.defaultdict(set)
    for which in ("cgiReads", "cartRemoves"):
        for pairs in found[which].values():
            for name, src in pairs:
                reads[name].add(src)
    site = {}
    for which in found:
        for pairs in found[which].values():
            for name, src in pairs:
                if which == "excludeVars" and name in reads:
                    continue
                if name not in site or site_key(src) < site_key(site[name]):
                    site[name] = src
    reads = {n: sorted(s, key=site_key) for n, s in reads.items()}

    cat_names = set()
    for e in all_cmds(cat):
        cat_names.add(e["name"])
        for m in e.get("members", []):
            cat_names.add(m)

    tree = set(n for n in h.all_names(found) if literal(n))
    return tree, site, cat_names, found, reads


def cited_at(row, reads=None):
    """The row's src, with a line number resolved from the tree if there is one.

    src names a file and not a line, as in hgConfCatalog.py.  A line number is
    derived data, and kept by hand it drifts: by 2026-10-17, 160 of the 238
    rows that carried one pointed at a line that no longer read the name.  The
    harvester finds every read anyway, so the line is looked up here.  A row
    whose file the scan sees no read in, such as one citing the #define in a
    header, keeps the file alone.
    """
    src = row.get("src") or ""
    here = [s for s in (reads or {}).get(row["name"], ())
            if s.rpartition(":")[0] == src]
    if not here:
        return src
    if len(here) == 1:
        return here[0]
    # Several reads in the one file.  Name the first and say how many, rather
    # than pick one and imply it is the read that matters.
    return "%s (%d reads)" % (here[0], len(here))


def moved_citations(cat, reads):
    """Rows whose src is a source file the scan sees no read of the name in.

    Not counted as a problem.  Most of these are deliberate: a row that cites
    the #define in a header (every hubApi argument, in dataApi.h), or a short
    name like track or g that the row's CGI reads in a way the harvester does
    not see while other CGIs read it directly.  --verbose lists them for
    whoever is curating.
    """
    moved = []
    for e in all_cmds(cat):
        src = e.get("src") or ""
        seen = reads.get(e["name"])
        if not src.endswith((".c", ".h")) or not seen:
            continue
        if not any(s.rpartition(":")[0] == src for s in seen):
            moved.append((e["name"], src, seen))
    return moved


def reconcile(cat, out=sys.stdout, verbose=False):
    """Diff the catalog against what the tree actually says.

    This is the loop the whole design is for: the harvester finds what is
    there, the catalog says what it means, and this reports where they have
    drifted apart.

    Two of those differences mean somebody has to do something:

      1. a name the tree reads that is in neither the catalog nor the baseline,
         which is a parameter that arrived without anybody saying what it is
      2. a disagreement between a persists=False claim and what the tree
         actually excludes or removes, in either direction

    The rest is standing drift.  A catalog name with no read found is usually a
    family stand-in like hgta_do*, and the several hundred tree names outside the
    catalog's scope are in the baseline; both would print identically on every
    run, so they go out only under --verbose.  Silent and 0 means nothing new.
    """
    t = tree_names(cat)
    if t is None:
        return 1
    tree, site, cat_names, found, reads = t

    # A scan that finds almost nothing is a broken scan, not a clean tree, and
    # the difference matters: pointed at the wrong KENT_SRC or an empty clone,
    # everything below would come up empty and report all clear forever.
    if len(tree) < MIN_TREE_NAMES:
        print("only %d names found: expected at least %d, so the scan is "
              "broken rather\nthan the tree being clean.  Check KENT_SRC."
              % (len(tree), MIN_TREE_NAMES), file=out)
        return 1

    baseline = read_baseline()

    only_cat = sorted(n for n in cat_names - tree
                      if not any(ch in n for ch in "<*"))
    new = sorted(tree - cat_names - baseline)
    problems = len(new)

    if verbose:
        print("catalog names      %d" % len(cat_names), file=out)
        print("tree names         %d" % len(tree), file=out)
        print("both               %d" % len(cat_names & tree), file=out)
        print("baseline names     %d" % len(baseline), file=out)
        print("\nin catalog, not found in tree (%d)" % len(only_cat), file=out)
        for n in only_cat:
            print("    %s" % n, file=out)
        known = sorted((tree - cat_names) & baseline)
        print("\nin tree, in the baseline rather than the catalog (%d)"
              % len(known), file=out)
        for n in known:
            print("    %-28s %s" % (n, site.get(n, "")), file=out)

    if new:
        print("\nread by the tree, in neither the catalog nor the baseline "
              "(%d):" % len(new), file=out)
        print("    (describe each in urlCommandCatalog.py if it can go on a "
              "browser URL,\n     otherwise accept it with "
              "--update-baseline)", file=out)
        for n in new:
            print("    %-28s %s" % (n, site.get(n, "")), file=out)

    if verbose:
        moved = moved_citations(cat, reads)
        print("\nsrc names a file the scan sees no read in (%d)" % len(moved),
              file=out)
        for name, src, seen in moved:
            print("    %-28s %s, read at %s"
                  % (name, src, ", ".join(seen[:3])), file=out)

    problems += persistence_audit(cat, found, out=out, verbose=verbose,
                                  reads=reads)
    return problems


def persistence_audit(cat, found, out=sys.stdout, verbose=False,
                      reads=None):
    """Check every persists=False claim against what the tree actually does.

    cartExclude() is the only thing that keeps a CGI variable out of the saved
    cart (hg/lib/cart.c:1800), and cartRemove() is the only thing that takes one
    back out afterwards.  So a parameter persists unless it appears in some
    CGI's excludeVars[] or is explicitly removed.  Anything this flags is a
    parameter that reads like a one-shot command but is quietly being written
    into the user's session, which is the class of bug #37923 is chasing.

    The model is coarser than the tree in one direction: it asks whether a
    cartRemove of the name exists anywhere, not whether it is on the path that
    sets the name.  hgSession's three Save-form inputs are the case that showed
    this up.  Each is removed in one of the JSON endpoints and none of them is
    removed by the form path that actually posts them, so all three sit in
    saved sessions while the audit reads them as dropped.  A row says so with
    partialDrop=, which is the only way to record a leak the audit would
    otherwise call stale on every run.

    Returns the number of disagreements found, either direction, and prints
    them.  The count of leaks already recorded in the catalog is not one: those
    are known and are the finding of #37923, not news.
    """
    dropped = set()
    for which in ("excludeVars", "cartRemoves"):
        for pairs in found[which].values():
            dropped.update(n for n, _ in pairs)

    unclaimed, overclaimed = [], []
    for e in all_cmds(cat):
        if e["persists"] or e.get("nocart") or e.get("droppedBy"):
            continue
        name = e["name"]
        if any(ch in name for ch in "<*"):      # family stand-in, not literal
            continue
        if name not in dropped and not e.get("leaks"):
            unclaimed.append(e)
        elif name in dropped and e.get("leaks") and not e.get("partialDrop"):
            overclaimed.append(e)

    if unclaimed:
        print("\nleaks into the session but not marked leaks=True (%d)"
              % len(unclaimed), file=out)
        print("    (nothing excludes or removes these, so they are being "
              "written into the\n     user's session; mark them leaks=True or "
              "fix the CGI)", file=out)
        for e in unclaimed:
            print("    %-28s %s" % (e["name"], cited_at(e, reads)), file=out)
    if overclaimed:
        print("\nmarked leaks=True but the tree does drop them (%d)"
              % len(overclaimed), file=out)
        print("    (somebody fixed these; drop leaks=True from the catalog "
              "row)", file=out)
        for e in overclaimed:
            print("    %-28s %s" % (e["name"], cited_at(e, reads)), file=out)

    if verbose:
        n_leak = len([e for e in all_cmds(cat) if e.get("leaks")])
        print("\npersistence audit: %d known leaks, %d unrecorded, %d stale"
              % (n_leak, len(unclaimed), len(overclaimed)), file=out)
    return len(unclaimed) + len(overclaimed)


# ---------------------------------------------------------------------------
# HTML rendering
# ---------------------------------------------------------------------------

CSS = """
body { font: 14px/1.5 -apple-system, "Segoe UI", Helvetica, Arial, sans-serif;
       margin: 0; color: #12191f; background: #fff; }
header { background: #14385c; color: #fff; padding: 18px 28px; }
header h1 { margin: 0 0 4px; font-size: 20px; font-weight: 600; }
header p { margin: 0; font-size: 13px; color: #c5d6e8; max-width: 90ch; }
main { max-width: 1080px; margin: 0 auto; padding: 22px 28px 60px; }
h2 { font-size: 17px; margin: 30px 0 6px; padding-bottom: 5px;
     border-bottom: 2px solid #14385c; }
h3 { font-size: 15px; margin: 20px 0 4px; color: #14385c; }
p.what { margin: 4px 0 10px; color: #4a5764; font-size: 13px;
         max-width: 82ch; }
table { border-collapse: collapse; width: 100%; margin: 6px 0 14px;
        font-size: 13px; }
th { text-align: left; background: #eef2f6; padding: 5px 8px;
     border-bottom: 1px solid #c9d3dd; font-weight: 600; }
td { padding: 5px 8px; border-bottom: 1px solid #eceff2;
     vertical-align: top; }
tr:hover td { background: #f7fafd; }
code, .n { font-family: ui-monospace, Menlo, Consolas, monospace;
           font-size: 12.5px; }
.n { font-weight: 600; color: #0b3d62; white-space: nowrap; }
.v { color: #7a3ba8; white-space: nowrap; font-family: ui-monospace, Menlo,
     Consolas, monospace; font-size: 12.5px; }
.src { color: #6b7885; font-size: 11.5px; white-space: nowrap; }
.note { color: #4a5764; font-size: 12.5px; }
.persist { background: #fff8e1; }
.leak { background: #fdf1f1; }
.lk { background: #fbe3e3; color: #8f2b2b; }
.pill { display: inline-block; border-radius: 9px; padding: 1px 8px;
        font-size: 11.5px; margin-right: 5px; }
.act { background: #e6f2ea; color: #1d5c37; }
.set { background: #fdeccd; color: #8a5a09; }
.dep { background: #fbe3e3; color: #8f2b2b; }
.unv { background: #eceff2; color: #6b7885; }
.members { color: #4a5764; font-size: 12px; font-family: ui-monospace, Menlo,
           Consolas, monospace; }
.legend { background: #f7fafd; border: 1px solid #dde5ec; padding: 12px 14px;
          font-size: 13px; margin: 12px 0 4px; }
.legend b { color: #14385c; }
#filter { width: 340px; padding: 6px 9px; font-size: 13px;
          border: 1px solid #b9c4cf; border-radius: 4px; margin: 10px 0; }
.hidden { display: none; }
.warn { background: #fbe3e3; border: 1px solid #e9b8b8; padding: 10px 14px;
        font-size: 13px; margin: 12px 0; color: #7a2020; }
"""


def esc(s):
    return html.escape(str(s), quote=False)


def cmd_rows(cmds, reads=None):
    out = []
    for e in cmds:
        cls = ""
        if e["persists"]:
            cls = ' class="persist"'
        elif e.get("leaks"):
            cls = ' class="leak"'
        bits = []
        if e["kind"] == "action":
            bits.append('<span class="pill act">one-shot</span>')
        else:
            bits.append('<span class="pill set">persists</span>')
        if e.get("leaks"):
            bits.append('<span class="pill lk">leaks into session</span>')
        if e.get("deprecated"):
            bits.append('<span class="pill dep">deprecated</span>')
        if not e["verified"]:
            bits.append('<span class="pill unv">unverified</span>')
        if e.get("alias"):
            bits.append('<span class="note">same as <code>%s</code></span>'
                        % esc(e["alias"]))
        if e.get("note"):
            bits.append('<span class="note">%s</span>' % esc(e["note"]))
        if e.get("members"):
            bits.append('<div class="members">%s</div>'
                        % esc("  ".join(e["members"])))
        out.append(
            "<tr%s><td class='n'>%s</td><td class='v'>%s</td>"
            "<td>%s</td><td class='src'>%s</td></tr>"
            % (cls, esc(e["name"]), esc(e["value"]), " ".join(bits),
               esc(cited_at(e, reads))))
    return "\n".join(out)


def table(cmds, reads=None):
    if not cmds:
        return "<p class='note'>None.</p>"
    return ("<table><tr><th>parameter</th><th>value</th>"
            "<th>what it does</th><th>read at</th></tr>%s</table>"
            % cmd_rows(cmds, reads))


def render_html(cat, reads=None):
    n = counts(cat)
    p = []
    p.append("<title>Genome Browser URL parameters (#37923)</title>")
    p.append("<style>%s</style>" % CSS)
    p.append("<header><h1>Genome Browser URL parameters</h1>"
             "<p>Refs #37923 &mdash; generated from urlCommandCatalog.py, not "
             "hand-edited. %d parameters: %d one-shot commands and %d that "
             "persist in the user's session.</p></header>"
             % (n["total"], n["actions"], n["settings"]))
    p.append("<main>")

    if n["publicUnverified"]:
        p.append("<div class='warn'><b>Not ready to publish.</b> %d of the %d "
                 "public parameters have not had their persistence confirmed "
                 "against the code yet. A wrong persistence column is worse "
                 "than the ambiguous page this replaces, so the public help "
                 "page should keep pointing at the hand-written list until "
                 "this reads zero.</div>" % (n["publicUnverified"], n["public"]))

    p.append("<div class='legend'>"
             "<p><span class='pill act'>one-shot</span> The parameter asks for "
             "something to happen. It is consumed by that one request and is "
             "gone afterwards.</p>"
             "<p><span class='pill set'>persists</span> The parameter sets a "
             "cart variable. It is saved in the user's session and stays until "
             "something changes it. Rows shaded yellow are these.</p>"
             "<p><span class='pill lk'>leaks into session</span> Reads as a "
             "one-shot command, but nothing excludes or removes it, so it is "
             "written into the session anyway. %d of these. They are defects "
             "rather than features, and the audit in --reconcile keeps the "
             "list honest against the code.</p>"
             "<p><span class='pill unv'>unverified</span> The one-shot vs "
             "persists call has not been confirmed against the code yet.</p>"
             "<p>%s</p></div>" % (n["leaks"], esc(cat["boundary"])))

    p.append("<h2>How a parameter reaches a CGI</h2>")
    for key, m in cat["mechanisms"].items():
        p.append("<p class='what'><b>%s.</b> %s <span class='src'>%s</span></p>"
                 % (esc(key), esc(m["what"]), esc(m["src"])))

    p.append("<input id='filter' placeholder='filter parameters...'>")

    for s in cat["sections"]:
        p.append("<h2>%s</h2>" % esc(s["title"]))
        p.append("<p class='what'>%s</p>" % esc(s["what"]))
        p.append(table(s["cmds"], reads))

    p.append("<h2>Other CGIs</h2>")
    for name in sorted(cat["otherCgis"]):
        g = cat["otherCgis"][name]
        p.append("<h3>%s</h3>" % esc(name))
        p.append("<p class='what'>%s</p>" % esc(g["what"]))
        p.append(table(g["cmds"], reads))

    p.append("<h2>hubApi</h2>")
    p.append("<p class='what'>%s</p>" % esc(cat["hubApi"]["what"]))
    p.append(table(cat["hubApi"]["cmds"], reads))

    p.append("</main>")
    p.append("""<script>
document.getElementById('filter').addEventListener('input', function() {
    var q = this.value.toLowerCase();
    document.querySelectorAll('table tr').forEach(function(tr) {
        if (tr.querySelector('th')) return;
        tr.classList.toggle('hidden',
            q && tr.textContent.toLowerCase().indexOf(q) < 0);
    });
});
</script>""")
    return "\n".join(p)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--json")
    ap.add_argument("--html")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--reconcile", action="store_true")
    ap.add_argument("--verbose", action="store_true",
                    help="with --reconcile, also print the standing drift "
                         "that needs no action")
    ap.add_argument("--update-baseline", dest="updateBaseline",
                    action="store_true",
                    help="rewrite %s from the current tree; read the diff "
                         "before committing it"
                         % os.path.basename(BASELINE_FILE))
    args = ap.parse_args()

    cat = build()

    if args.json:
        with open(args.json, "w") as f:
            json.dump(cat, f, indent=1)
        print("wrote %s" % args.json)
    if args.html:
        # The page cites each read to its line, which takes a scan of the
        # tree.  Without the harvester it still writes, citing files alone.
        t = tree_names(cat)
        with open(args.html, "w") as f:
            f.write(render_html(cat, t[4] if t else None))
        print("wrote %s" % args.html)
    if args.updateBaseline:
        t = tree_names(cat)
        if t is None:
            return 1
        tree, site, cat_names, _, _ = t
        was = read_baseline()
        now = tree - cat_names
        write_baseline(now, site)
        print("wrote %s: %d names, %d added, %d dropped"
              % (BASELINE_FILE, len(now), len(now - was), len(was - now)))
        return 0
    if args.reconcile:
        return 1 if reconcile(cat, verbose=args.verbose) else 0
    if args.check or not (args.json or args.html):
        c = counts(cat)
        for k in sorted(c):
            print("%-18s %s" % (k, c[k]))
        bad = check(cat)
        if bad:
            print("%d problems" % bad, file=sys.stderr)
            return 1
        print("catalog ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
