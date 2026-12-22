// hgSession.js - the experimental client-rendered "Saved sessions" page.
//
// An opt-in modern alternative to the classic server-rendered hgSession page, applying hgBlat's
// facelift strategy (#37996): hgSession.c emits the session list and page config as an inline JSON
// global (hgSessionData) into an empty #sessionApp container, and this file builds the UI - a
// save-current-view card, a searchable/sortable DataTable of saved sessions with inline
// Update/Share/Edit/Delete, and an "Advanced…" button that opens a dialog (custom-track backup, a
// load column and a save column).
//
// The inline table actions POST to small JSON endpoints in hgSession.c (hgS_doDeleteJson, etc.) and
// update the table in place.  Navigation actions (load a session, load from URL/file, save to file,
// reset) are ordinary form submits/links against the existing hgSession actions.
//
// Styling: shared house-style components in gbModern.css (.gbPill, .gbCard, .gbModal*, .gbTable,
// .gbBanner, .gbSection), session-specific layout in hgSession.css.

/* global $, hgSessionData, convertTitleTagsToMouseovers, titleTagToMouseover, addMouseover */
/* global htmlEncode, commify, gbShowTimingDialog */

// Cart action variables (must match the hgs* defines in hgSession.h; hgSessionPrefix is "hgS_").
var SESS_ACT = {
    save:      'hgS_doSaveSessionJson',
    rename:    'hgS_doRenameSessionJson',
    del:       'hgS_doDeleteJson',
    share:     'hgS_doShareJson',
    gallery:   'hgS_doGalleryJson',
    overwrite: 'hgS_doOverwriteJson',
    describe:  'hgS_doDescribeJson'
};
var SESS_P = {
    oldName:  'hgS_oldSessionName',
    newName:  'hgS_newSessionName',
    share:    'hgS_newSessionShare',
    descr:    'hgS_newSessionDescription',
    shareAnon:'hgS_shareAnon',
    failIfExists: 'hgS_failIfExists'
};

var sessData = null;   // set in sessionBuild: {config, sessions}
var sessDt = null;     // the DataTable API
var sessSelectMode = false;   // bulk-select (checkbox column) shown?

function sessEnc(s) {
    // HTML-escape via the shared utils.js helper (escapes quotes too, so it is attribute-safe).
    return (typeof htmlEncode === 'function') ? htmlEncode(String(s == null ? '' : s)) : String(s);
}

function sessNum(n) {
    return (typeof commify === 'function') ? commify(n) : String(n);
}

function sessRandomShareName() {
    // Auto-name convention for machine-generated session names: a leading "_" (which marks the name
    // as internally generated, and is kept verbatim by the short-link encoder) followed by 8 URL-safe
    // alphanumeric chars.  This is the single source of the convention: the top-right "Share a link"
    // menu (topLinks.js) and hgSession.c both defer to a name generated here.
    var chars = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789';
    var s = '';
    for (var i = 0; i < 8; i++) {
        s += chars.charAt(Math.floor(Math.random() * chars.length));
    }
    return '_' + s;
}

function sessMbpPos(pos) {
    // Shorten a position to megabases to save horizontal space:
    // "chr7:155799529-155812871" -> "chr7:155.80-155.81 Mbp".  Falls back to the raw string
    // if it doesn't parse.
    var m = /^(.+):([0-9,]+)-([0-9,]+)$/.exec(String(pos));
    if (!m) { return String(pos); }
    var s = parseInt(m[2].replace(/,/g, ''), 10);
    var e = parseInt(m[3].replace(/,/g, ''), 10);
    if (isNaN(s) || isNaN(e)) { return String(pos); }
    return m[1] + ':' + (s / 1e6).toFixed(2) + '-' + (e / 1e6).toFixed(2) + ' Mbp';
}

function sessMsg(text, cls) {
    // Show a transient status line at the top of the app (cls: 'ok' | 'err' | '').
    var el = document.getElementById('sessMsg');
    if (!el) { return; }
    el.className = 'sessMsg' + (cls ? ' ' + cls : '');
    el.innerHTML = text ? sessEnc(text) : '';
}

// ---- AJAX ----------------------------------------------------------------
// Post an action to hgSession and get JSON back.  Always carry the session id so the CGI loads the
// right cart.  onOk(resp) is called for {success:true,...} or {name,url}; onErr(msg) for {error}.

function sessAjax(params, onOk, onErr) {
    var data = $.extend({}, params);
    data[sessData.config.cartVar] = sessData.config.hgsid;
    $.ajax({
        type: 'POST',
        url: 'hgSession',
        data: data,
        dataType: 'json',
        cache: false,
        success: function(resp) {
            if (resp && resp.error) {
                if (onErr) { onErr(resp.error); } else { sessMsg(resp.error, 'err'); }
            } else {
                if (onOk) { onOk(resp); }
            }
        },
        error: function() {
            var m = 'Sorry, that action could not be completed. Please try again.';
            if (onErr) { onErr(m); } else { sessMsg(m, 'err'); }
        }
    });
}

// ---- modal (generic) -----------------------------------------------------
// One reusable overlay lives inside #sessionApp (so the gbModern tokens inherit into it).  Open on
// backdrop click and Esc close, matching hgBlat's modal behavior.

function sessModalEnsure() {
    if (document.getElementById('sessModalBg')) { return; }
    var bg = document.createElement('div');
    bg.id = 'sessModalBg';
    bg.className = 'gbModalBg';
    bg.style.display = 'none';
    bg.innerHTML = '<div class="gbModal" role="dialog" aria-modal="true" id="sessModal"></div>';
    document.getElementById('sessionApp').appendChild(bg);
    $(bg).on('click', function(ev) { if (ev.target === this) { sessModalClose(); } });
    $(document).on('keydown.sessModal', function(ev) {
        var b = document.getElementById('sessModalBg');
        if (b && b.style.display !== 'none' && ev.key === 'Escape') { sessModalClose(); }
    });
}

function sessModalOpen(html) {
    sessModalEnsure();
    document.getElementById('sessModal').innerHTML = html;
    document.getElementById('sessModalBg').style.display = 'flex';
}

function sessModalClose() {
    var bg = document.getElementById('sessModalBg');
    if (bg) { bg.style.display = 'none'; }
}

// A confirmation dialog with Cancel + a primary/danger OK.  opts: {title, bodyHtml, okLabel,
// okClass, onOk}.  bodyHtml is caller-built safe HTML.  The OK button is focused on open so the
// user can confirm with just the Enter key.
function sessConfirm(opts) {
    var okClass = opts.okClass || 'primary';
    sessModalOpen(
        '<div class="gbModalTitle">' + sessEnc(opts.title) + '</div>' +
        '<div class="gbModalText">' + opts.bodyHtml + '</div>' +
        '<div class="gbModalBtns">' +
        '<button type="button" class="gbPill" id="sessCfCancel">Cancel</button>' +
        '<button type="button" class="gbPill ' + okClass + '" id="sessCfOk">' +
        sessEnc(opts.okLabel || 'OK') + '</button></div>');
    $('#sessCfCancel').on('click', sessModalClose);
    $('#sessCfOk').on('click', function() { opts.onOk(); });
    document.getElementById('sessCfOk').focus();
}

// A notice with one button, for something the user has to see before the page reloads underneath
// them and takes the status line with it.  bodyHtml is caller-built safe HTML.
function sessAlert(title, bodyHtml, onOk) {
    sessModalOpen(
        '<div class="gbModalTitle">' + sessEnc(title) + '</div>' +
        '<div class="gbModalText">' + bodyHtml + '</div>' +
        '<div class="gbModalBtns">' +
        '<button type="button" class="gbPill primary" id="sessAlertOk">OK</button></div>');
    $('#sessAlertOk').on('click', function() {
        sessModalClose();
        if (onOk) { onOk(); }
    });
    document.getElementById('sessAlertOk').focus();
}

// ---- session lookup / row helpers ---------------------------------------

function sessByKey(key) {
    // Rows are keyed by uid, not by session name: the table also holds sessions merged in from our
    // other servers, and the same name can exist on more than one of them.
    var list = sessData.sessions;
    for (var i = 0; i < list.length; i++) {
        if (list[i].uid === key) { return list[i]; }
    }
    return null;
}

function sessRowByKey(key) {
    // Return the DataTables row API for the session with this uid, or null.
    var found = null;
    sessDt.rows().every(function() {
        if (this.data().uid === key) { found = this; }
    });
    return found;
}

function sessApplyTooltips() {
    // Runs after every table draw, because DataTables renders rows on demand (page two, a re-sort)
    // and the one-time conversion utils.js does at page load never sees those.  Two jobs:
    //  - give the plain title attributes in the new rows the same styled mouseovers as the rest of
    //    the page, skipping whatever has already been converted;
    //  - hand each info bubble its session description.  The description is the user's own text and
    //    the tooltip is inserted with innerHTML, so it is passed already escaped: markup in a
    //    description then reads as the characters that were typed instead of being parsed as HTML.
    if (typeof titleTagToMouseover !== 'function' || typeof addMouseover !== 'function') { return; }
    var $table = $('#sessionAppTable');
    $table.find('[title]').each(function() {
        if (this.title && this.getAttribute('mouseoverText') === null) { titleTagToMouseover(this); }
    });
    $table.find('span.sessInfo[data-key]').each(function() {
        var row = sessByKey(this.getAttribute('data-key'));
        if (row && row.description) { addMouseover(this, sessEnc(row.description)); }
    });
}

// ---- table cell rendering ------------------------------------------------

// Inline icons (Font Awesome solid paths, embedded as SVG so they do not depend on the site's Font
// Awesome version).  fill:currentColor picks up the button's text/danger color.
var SESS_TRASH_SVG = '<svg class="sessIcon sessTrash" xmlns="http://www.w3.org/2000/svg" viewBox="0 0 448 512"' +
    ' aria-hidden="true"><path fill="currentColor" d="M135.2 17.7L128 32H32C14.3 32 0 46.3 0 64S14.3' +
    ' 96 32 96H416c17.7 0 32-14.3 32-32s-14.3-32-32-32H320l-7.2-14.3C307.4 6.8 296.3 0 284.2 0H163.8' +
    'c-12.1 0-23.2 6.8-28.6 17.7zM416 128H32L53.2 467c1.6 25.3 22.6 45 47.9 45H346.9c25.3 0 46.3-19.7' +
    ' 47.9-45L416 128z"/></svg>';
// Font Awesome "lock" solid path - marks a private (not-shared) session, since sharing is the default.
var SESS_LOCK_SVG = '<svg class="sessLock" xmlns="http://www.w3.org/2000/svg" viewBox="0 0 448 512"' +
    ' aria-hidden="true"><path fill="currentColor" d="M144 144v48H304V144c0-44.2-35.8-80-80-80s-80' +
    ' 35.8-80 80zM80 192V144C80 64.5 144.5 0 224 0s144 64.5 144 144v48h16c35.3 0 64 28.7 64 64V448c0' +
    ' 35.3-28.7 64-64 64H64c-35.3 0-64-28.7-64-64V256c0-35.3 28.7-64 64-64H80z"/></svg>';
// Lucide "share", "pen-line" and "arrow-down-to-line" (stroke icons, ISC license);
// stroke:currentColor like the others.
var SESS_LUCIDE_OPEN = '<svg class="sessIcon sessLucide" xmlns="http://www.w3.org/2000/svg"' +
    ' viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"' +
    ' stroke-linejoin="round" aria-hidden="true">';
var SESS_SHARE_SVG = SESS_LUCIDE_OPEN + '<path d="M12 2v13"/><path d="m16 6-4-4-4 4"/>' +
    '<path d="M4 12v8a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2v-8"/></svg>';
var SESS_EDIT_SVG = SESS_LUCIDE_OPEN + '<path d="M13 21h8"/><path d="M21.174 6.812a1 1 0 0 0' +
    '-3.986-3.987L3.842 16.174a2 2 0 0 0-.5.83l-1.321 4.352a.5.5 0 0 0 .623.622l4.353-1.32a2 2 0 0 0' +
    ' .83-.497z"/></svg>';
var SESS_UPDATE_SVG = SESS_LUCIDE_OPEN + '<path d="M12 17V3"/><path d="m6 11 6 6 6-6"/>' +
    '<path d="M19 21H5"/></svg>';
// Label of an Update button once that session has been updated on this page view.
var SESS_UPDATED_LABEL = '&#10003; Updated';

function sessActionsHtml(row) {
    // Order: Share, Edit, Update (overwrite with the current view), each an icon plus a word, then
    // the icon-only Delete (trash).
    if (row.remote) {
        // A session on another server can only be shown here: sharing, renaming, overwriting and
        // deleting all go through the cart and the session table of the server that holds it. So
        // the one action offered is to go over there, where the full row of buttons is waiting.
        return '<button type="button" class="gbPill" data-act="server" data-key="' +
            sessEnc(row.uid) + '" title="Open your sessions on ' + sessEnc(row.serverTitle || '') +
            ', where this session can be shared, renamed or deleted">Go to ' +
            sessEnc(row.server || 'server') + '</button>';
    }
    var e = sessEnc(row.uid);
    return '<button type="button" class="gbPill sessIconBtn" data-act="share" data-key="' + e + '" ' +
        'title="Copy a shareable link or change who can see this session">' + SESS_SHARE_SVG +
        'Share</button>' +
        '<button type="button" class="gbPill sessIconBtn" data-act="edit" data-key="' + e + '" ' +
        'title="Rename this session or edit its description">' + SESS_EDIT_SVG + 'Edit</button>' +
        '<button type="button" class="gbPill sessIconBtn" data-act="overwrite" data-key="' + e + '" ' +
        'title="Update this session: overwrite it with your current browser view">' +
        (row.justUpdated ? SESS_UPDATED_LABEL : SESS_UPDATE_SVG + 'Update') + '</button>' +
        '<button type="button" class="gbPill danger" data-act="delete" data-key="' + e + '" ' +
        'aria-label="Delete this session" title="Delete this session">' + SESS_TRASH_SVG + '</button>';
}

function sessNameCellHtml(row) {
    var newTab = sessData.config.loadNewTab;
    var html = '<a class="sessNameLink" data-key="' + sessEnc(row.uid) + '" href="' +
        sessEnc(row.shareUrl) + '"' + (newTab ? ' target="_blank"' : '') +
        ' title="Load this session in the Genome Browser' + (newTab ? ', in a new tab' : '') + '">' +
        sessEnc(row.name) + '</a>';
    if (row.description) {
        // No title attribute here: the description is the user's own text and the tooltip machinery
        // in utils.js inserts its text with innerHTML, so a title would have markup in a description
        // parsed as HTML.  sessApplyTooltips() attaches it, escaped, after the row is drawn.
        html += ' <span class="sessInfo" data-key="' + sessEnc(row.uid) + '">&#9432;</span>';
    }
    // Sessions are shared by default; mark only the exceptions: a lock for private, a badge for the
    // public gallery.  A plain shared-by-link session gets no marker.
    if (row.shared === 0) {
        html += ' <span class="sessLockWrap" title="Private — only you can load this session">' +
            SESS_LOCK_SVG + '</span>';
    } else if (row.shared >= 2) {
        html += ' <span class="sessPublic" title="Listed in the Public Sessions gallery">Public</span>';
    }
    return html;
}

// ---- Overwrite -----------------------------------------------------------

function sessDoOverwrite(row) {
    sessAjax(sessActParams(SESS_ACT.overwrite, row), function(resp) {
        row.useCount = resp.useCount;
        if (resp.created) { row.created = resp.created; }
        if (resp.db) { row.db = resp.db; }
        // No status line at the top of the page (#38157: it read oddly, far from where the user
        // clicked); this session's Update button(s) say "Updated" until the page is reloaded.  It
        // stays clickable to update again.  The flag on the row survives redraws (sort, paging).
        row.justUpdated = true;
        var r = sessRowByKey(row.uid);
        if (r) { r.data(row).draw(false); }
        sessModalClose();
        if ($('#sessUpdateNow').attr('data-key') === row.uid) {
            $('#sessUpdateNow').html(SESS_UPDATED_LABEL);
        }
    });
}

function sessOpenOverwrite(row) {
    sessConfirm({
        title: 'Update session',
        bodyHtml: 'Replace the saved session <b>' + sessEnc(row.name) + '</b> with the view you are ' +
            'looking at now? The name and description stay the same; the previously saved view is lost.',
        okLabel: 'Update',
        onOk: function() { sessDoOverwrite(row); }
    });
}

// ---- Delete --------------------------------------------------------------

function sessOpenDelete(row) {
    sessConfirm({
        title: 'Delete session',
        bodyHtml: 'Delete the session <b>' + sessEnc(row.name) + '</b>? This cannot be undone. ' +
            'Any shared links to it will stop working.',
        okLabel: 'Delete',
        okClass: 'danger',
        onOk: function() {
            sessAjax(sessActParams(SESS_ACT.del, row), function() {
                var r = sessRowByKey(row.uid);
                if (r) { r.remove().draw(false); }
                var list = sessData.sessions;
                for (var i = 0; i < list.length; i++) {
                    if (list[i].uid === row.uid) { list.splice(i, 1); break; }
                }
                sessModalClose();   // the row disappearing says enough, no status line (#38157)
            });
        }
    });
}

// ---- Edit (rename + description) ----------------------------------------

function sessOpenEdit(row) {
    var html = '<div class="gbModalTitle">Edit session</div>' +
        '<label class="gbModalLabel" for="sessEditName">Name</label>' +
        '<input id="sessEditName" class="gbModalInput" type="text" maxlength="255">' +
        '<label class="gbModalLabel" for="sessEditDesc">Description ' +
        '(shown in the Public Sessions gallery)</label>' +
        '<textarea id="sessEditDesc" class="gbModalInput" rows="4"></textarea>' +
        '<label class="gbModalLabel" style="font-weight:400;color:inherit;margin-top:12px">' +
        '<input type="checkbox" id="sessEditPrivate"> Only I can load it ' +
        '(others cannot load it, even with the link)</label>' +
        '<div class="gbModalText err" id="sessEditErr" style="display:none"></div>' +
        '<div class="gbModalBtns">' +
        '<button type="button" class="gbPill" id="sessEditCancel">Cancel</button>' +
        '<button type="button" class="gbPill primary" id="sessEditOk">Save</button></div>';
    sessModalOpen(html);
    document.getElementById('sessEditName').value = row.name;
    document.getElementById('sessEditDesc').value = row.description || '';
    document.getElementById('sessEditPrivate').checked = (row.shared === 0);
    document.getElementById('sessEditName').focus();
    $('#sessEditCancel').on('click', sessModalClose);
    $('#sessEditOk').on('click', function() { sessSaveEdit(row); });
}

function sessSaveEdit(row) {
    var newName = document.getElementById('sessEditName').value.trim();
    var newDesc = document.getElementById('sessEditDesc').value;
    if (!newName) {
        var err = document.getElementById('sessEditErr');
        err.style.display = 'block';
        err.innerHTML = sessEnc('Please enter a name.');
        return;
    }
    var descChanged = (newDesc !== (row.description || ''));
    var nameChanged = (newName !== row.name);
    var wantPrivate = document.getElementById('sessEditPrivate').checked;
    var privChanged = (wantPrivate !== (row.shared === 0));

    // Order matters: apply description and privacy while the session still has its OLD name, then
    // rename last (renaming changes the DB key the other endpoints look up by).
    function finish() {
        if (nameChanged) {
            // encName changes on rename; reload for authoritative state.
            window.location.reload();
        } else {
            var r = sessRowByKey(row.uid);
            if (r) { r.data(row).draw(false); }
            sessModalClose();
            sessMsg('Saved changes to “' + row.name + '”.', 'ok');
        }
    }
    function doRename() {
        if (nameChanged) {
            var rp = sessActParams(SESS_ACT.rename, row);
            rp[SESS_P.newName] = newName;
            // A rename moves the public-listing thumbnail, which can fail on its own (a mirror with
            // no ImageMagick); say so before the reload takes the message away.
            sessAjax(rp, function(resp) {
                if (resp && resp.warning) {
                    sessAlert('Session renamed', sessEnc(resp.warning), finish);
                } else { finish(); }
            }, function(m) { sessEditError(m); });
        } else { finish(); }
    }
    function doPriv() {
        if (privChanged) {
            var sp = sessActParams(SESS_ACT.share, row);
            sp[SESS_P.share] = wantPrivate ? 0 : 1;
            sessAjax(sp, function(resp) { row.shared = resp.shared; doRename(); },
                     function(m) { sessEditError(m); });
        } else { doRename(); }
    }
    function doDesc() {
        if (descChanged) {
            var dp = sessActParams(SESS_ACT.describe, row);
            dp[SESS_P.descr] = newDesc;
            sessAjax(dp, function() { row.description = newDesc; doPriv(); },
                     function(m) { sessEditError(m); });
        } else { doPriv(); }
    }
    doDesc();
}

function sessEditError(msg) {
    var err = document.getElementById('sessEditErr');
    if (err) { err.style.display = 'block'; err.innerHTML = sessEnc(msg); }
    else { sessMsg(msg, 'err'); }
}

// ---- Share (copy link + sharing level) ----------------------------------

function sessOpenShare(row) {
    var mailBody = encodeURIComponent('Here is a UCSC Genome Browser session I would like to ' +
        'share with you: ') + encodeURIComponent(row.shareUrl);
    var mailto = 'mailto:?subject=' + encodeURIComponent('UCSC Genome Browser session ' + row.name) +
        '&body=' + mailBody;
    var html = '<div class="gbModalTitle">Share “' + sessEnc(row.name) + '”</div>' +
        '<div class="gbShareBox" style="padding:0;border:0;background:none">' +
        '<input id="sessShareUrl" class="gbShareInput" type="text" readonly>' +
        '<button type="button" class="gbPill" id="sessShareCopy" ' +
        'title="Copy the link to the clipboard">Copy</button>' +
        '<a class="gbPill" id="sessShareEmail" href="' + sessEnc(mailto) + '" ' +
        'title="Compose an email with this link">Email</a></div>' +
        '<div class="gbModalText" style="margin-top:14px">Sessions are loadable by anyone with the ' +
        'link by default; use <b>Edit</b> to make one private.</div>' +
        '<label class="gbModalLabel" style="font-weight:400;color:inherit;font-size:14px">' +
        '<input type="checkbox" id="sessGalleryChk"> List it in the ' +
        '<a href="' + sessEnc(sessData.config.publicSessionsUrl) + '" target="_blank">' +
        'Public Sessions</a> gallery</label>' +
        '<div class="gbModalText err" id="sessShareErr" style="display:none"></div>' +
        '<div class="gbModalBtns">' +
        '<button type="button" class="gbPill primary" id="sessShareClose">Done</button></div>';
    sessModalOpen(html);
    var inp = document.getElementById('sessShareUrl');
    inp.value = row.shareUrl;
    document.getElementById('sessGalleryChk').checked = (row.shared >= 2);
    $('#sessShareClose').on('click', sessModalClose);
    $('#sessShareCopy').on('click', function() {
        inp.focus(); inp.select();
        if (navigator.clipboard) { navigator.clipboard.writeText(row.shareUrl); }
        else { try { document.execCommand('copy'); } catch (e) { /* ignore */ } }
        this.textContent = 'Copied';
    });
    $('#sessGalleryChk').on('change', function() { sessSetGallery(row, this.checked ? 1 : 0); });
}

function sessShareErr(msg) {
    var err = document.getElementById('sessShareErr');
    if (err) { err.style.display = 'block'; err.innerHTML = sessEnc(msg); }
}

function sessAfterSharedChange(row, newShared) {
    row.shared = newShared;
    var g = document.getElementById('sessGalleryChk');
    if (g) { g.checked = (newShared >= 2); }
    var r = sessRowByKey(row.uid);
    if (r) { r.data(row).draw(false); }
}

function sessSetGallery(row, want) {
    var p = sessActParams(SESS_ACT.gallery, row);
    p[SESS_P.share] = want;
    sessAjax(p, function(resp) {
        sessAfterSharedChange(row, resp.shared);
        // The listing itself worked; the picture for it may not have (e.g. a mirror without
        // ImageMagick convert).  Show what the server said rather than a bare success.
        if (resp && resp.warning) { sessShareErr(resp.warning); }
    }, function(m) {
        sessShareErr(m);
        document.getElementById('sessGalleryChk').checked = (row.shared >= 2);
    });
}

// Build the base params for an action on a given session (decoded name; the CGI re-encodes it).
function sessActParams(action, row) {
    var p = {};
    p[action] = '1';
    p[SESS_P.oldName] = row.name;
    return p;
}

// ---- Save current view ---------------------------------------------------

function sessDoSave() {
    var name = document.getElementById('sessSaveName').value.trim();
    if (!name) {
        // Empty name: offer to save under a random internal "_XXXXXXXX" name, after
        // confirming the user really meant to leave it blank.
        var rand = sessRandomShareName();
        sessConfirm({
            title: 'Save without a name?',
            bodyHtml: 'You left the session name empty. Your session will be saved under the ' +
                'randomly generated name <b>' + sessEnc(rand) + '</b>.<br><br>You can also create ' +
                'these quick share links any time from the <b>Share a link</b> option at the top ' +
                'right of every Genome Browser page.',
            okLabel: 'Save session',
            onOk: function() { sessModalClose(); sessDoSaveWithName(rand); }
        });
        return;
    }
    sessDoSaveWithName(name);
}

function sessDoSaveWithName(name) {
    var priv = document.getElementById('sessSavePrivate').checked;
    var descEl = document.getElementById('sessSaveDesc');
    var desc = descEl ? descEl.value.trim() : '';
    var p = {};
    p[SESS_ACT.save] = '1';
    p[SESS_P.newName] = name;
    // Saving under a name you are already using replaces that session's contents, so ask first.
    // With failIfExists set the CGI answers {exists: true} instead of saving, which is how the
    // top-right "Share a link" menu handles the same collision.
    p[SESS_P.failIfExists] = '1';

    // doSaveSessionJson always saves shared-by-link (the default); chain the optional description
    // and, if the user asked for "only I can load it", make it private, then reload to show the row.
    // The session is saved by the time those run, so a failure in one of them has to be reported: a
    // silent reload would leave a session sitting there shared by link, or with no description, and
    // tell the user nothing.
    function reload() { window.location.reload(); }
    function partlySaved(problem) {
        sessAlert('Session saved, with a problem',
                  'Your session <b>' + sessEnc(name) + '</b> was saved, but ' + sessEnc(problem),
                  reload);
    }
    function afterDesc() {
        if (!priv) { reload(); return; }
        var sp = {};
        sp[SESS_ACT.share] = '1';
        sp[SESS_P.oldName] = name;
        sp[SESS_P.share] = 0;
        sessAjax(sp, reload, function(m) {
            partlySaved('it could not be made private, so anyone with the link can still load it. ' +
                        m);
        });
    }
    function afterSave() {
        if (!desc) { afterDesc(); return; }
        var dp = {};
        dp[SESS_ACT.describe] = '1';
        dp[SESS_P.oldName] = name;
        dp[SESS_P.descr] = desc;
        sessAjax(dp, afterDesc, function(m) {
            partlySaved('the description could not be saved. ' + m);
        });
    }
    function replace() {
        // Replace goes through the overwrite endpoint rather than saving again.  A save always
        // writes the session as shared by link, which would take a session out of the public
        // gallery, or make a private one loadable by anyone holding the link.  Overwrite keeps
        // whatever sharing level the session already had, and the chained steps below still apply
        // the description and the "only I can load it" box if the user set them.
        var op = {};
        op[SESS_ACT.overwrite] = '1';
        op[SESS_P.oldName] = name;
        sessAjax(op, afterSave);
    }
    sessAjax(p, function(resp) {
        if (resp && resp.exists) {
            sessConfirm({
                title: 'Replace this session?',
                bodyHtml: 'You already have a session named <b>' + sessEnc(name) + '</b>. Replacing ' +
                    'it points that name at the view you are looking at now, and what the session ' +
                    'held before is gone.' +
                    (priv ? '' : ' Who can load it stays as it is.'),
                okLabel: 'Replace it',
                onOk: function() { sessModalClose(); replace(); }
            });
            return;
        }
        afterSave();
    });
}

// ---- Advanced panel (navigation forms) ----------------------------------

function sessAdvancedHtml(C) {
    var sid = '<input type="hidden" name="' + sessEnc(C.cartVar) + '" value="' + sessEnc(C.hgsid) + '">';
    var loadUser = '';
    if (C.loggedIn) {
        loadUser =
        '<div class="sessAdvItem"><span class="lab">Load another user’s session</span>' +
        '<form class="sessAdvRow" action="hgSession" method="POST">' + sid +
        '<input class="sessAdvInput" type="text" name="hgS_otherUserName" placeholder="User">' +
        '<input class="sessAdvInput" type="text" name="hgS_otherUserSessionName" placeholder="Session name">' +
        '<button type="submit" class="gbPill" name="hgS_doOtherUser" value="submit" ' +
        'title="Load the named session belonging to another user">Load</button></form></div>';
    }
    var loadUrl =
        '<div class="sessAdvItem"><span class="lab">Load settings from a URL</span>' +
        '<form class="sessAdvRow" action="hgSession" method="POST">' + sid +
        '<input class="sessAdvInput" type="text" name="hgS_loadUrlName" placeholder="https://…">' +
        '<button type="submit" class="gbPill" name="hgS_doLoadUrl" value="submit" ' +
        'title="Load browser settings from a session file at this URL">Load</button></form></div>';
    var loadFile =
        '<div class="sessAdvItem"><span class="lab">Load settings from a file</span>' +
        '<form class="sessAdvRow" action="hgSession" method="POST" enctype="multipart/form-data">' + sid +
        '<input class="sessAdvInput" type="file" name="hgS_loadLocalFileName">' +
        '<button type="submit" class="gbPill" name="hgS_doLoadLocal" value="submit" ' +
        'title="Load browser settings from a session file on your computer">Load</button></form></div>';
    var saveFile =
        '<div class="sessAdvItem"><span class="lab">Save settings to a file</span>' +
        '<form class="sessAdvRow" action="hgSession" method="POST">' + sid +
        '<input class="sessAdvInput" type="text" name="hgS_saveLocalFileName" ' +
        'placeholder="File name (blank = show in browser)">' +
        // Always plain text, no gzip choice (#38157: not needed).  Sent explicitly so a gzip
        // chosen earlier on the classic page, still in the cart, is not used.
        '<input type="hidden" name="hgS_saveLocalFileCompress" value="none">' +
        '<button type="submit" class="gbPill" name="hgS_doSaveLocal" value="submit" ' +
        'title="Download the current browser settings as a session file">Save</button></form></div>';
    var other =
        '<div class="sessAdvItem"><span class="lab">Other</span>' +
        '<div class="sessAdvLinks">' +
        '<a href="' + sessEnc(C.resetUrl) + '" ' +
        'title="Reset all browser settings to their defaults">Reset the browser to defaults</a>' +
        '</div></div>';
    // Back up custom tracks - a button again, across the top of the panel above both columns.
    var backup =
        '<div class="sessAdvTop"><form action="hgSession" method="POST">' + sid +
        '<button type="submit" class="gbPill" name="hgS_showDownload_" value="Submit" ' +
        'title="Download your custom tracks as a .tar.gz archive you can reload later">' +
        'Back up custom tracks (.tar.gz)</button></form></div>';

    // Two columns - what you load from, and what you save to - rather than one undifferentiated
    // list; "Other" (reset) belongs to neither, so it spans both underneath.
    return '<div class="gbModalTitle">Advanced</div>' +
        '<div class="sessAdvBody">' +
        backup +
        '<div class="sessAdvCol"><div class="sessAdvColHead">Load</div>' +
        loadUser + loadUrl + loadFile + '</div>' +
        '<div class="sessAdvCol"><div class="sessAdvColHead">Save</div>' + saveFile + '</div>' +
        '<div class="sessAdvOther">' + other + '</div>' +
        '</div>' +
        '<div class="gbModalBtns">' +
        '<button type="button" class="gbPill" id="sessAdvClose">Close</button></div>';
}

// The rarer options open in a dialog from a button, not a collapsible section: a collapsed bar is
// easy to miss and opening it shoves the rest of the page down (#38157).  The "…" says it opens a
// dialog.
function sessAdvancedBarHtml() {
    return '<div class="sessAdvBar">' +
        '<button type="button" class="gbPill" id="sessAdvBtn">Advanced…</button>' +
        '<span class="sessAdvHint">Back up custom tracks, load another user’s session, load from ' +
        'a URL or file, save to a file, reset the browser</span></div>';
}

function sessOpenAdvanced(C) {
    sessModalOpen(sessAdvancedHtml(C));
    $('#sessAdvClose').on('click', sessModalClose);
}

// ---- build the whole page -----------------------------------------------

function sessAccountHtml(C) {
    // The signed-in account line (Signed in as X · Sign out · Change password) now lives in the
    // top-right menu bar, so it is intentionally not rendered here.  Kept commented out so QA can
    // add it back if wanted:
    /*
    if (C.loggedIn) {
        var s = 'Signed in as <b>' + sessEnc(C.userName) + '</b>';
        if (C.logoutUrl) { s += ' · <a href="' + sessEnc(C.logoutUrl) + '">Sign out</a>'; }
        if (C.changePasswordUrl) {
            s += ' · <a href="' + sessEnc(C.changePasswordUrl) + '">Change password</a>';
        }
        return s;
    }
    */
    if (!C.loggedIn && C.loginAvail && C.loginUrl) {
        return 'You are not signed in. <a href="' + sessEnc(C.loginUrl) +
            '">Sign in</a> to save and manage named sessions.';
    }
    return '';
}

function sessSaveCardHtml(C) {
    if (!C.loggedIn) { return ''; }
    // Assembly and position separated by a colon (e.g. "hg38: chr7:1-1,000"); assembly is already
    // the accession for hubs (trackHubSkipHubName on the server).
    var loc = '';
    if (C.db && C.position) { loc = sessEnc(C.db) + ': ' + sessEnc(C.position); }
    else if (C.db) { loc = sessEnc(C.db); }
    else if (C.position) { loc = sessEnc(C.position); }
    if (loc && C.trackCount) {
        loc += ', ' + sessNum(C.trackCount) + ' track' + (C.trackCount === 1 ? '' : 's') + ' shown';
    }
    var what = loc ? '<span class="sessSaveWhat">' + loc + '</span>' : '';
    // Ghost text for the name field is a real generated name, not an explanation of the feature -
    // the info bubble already says what it is.
    var randName = sessEnc(sessRandomShareName());
    // "[sessionName]", not "<sessionName>": the tooltip is inserted via innerHTML (addMouseover in
    // utils.js), so a literal "<...>" is parsed as an (invisible) tag instead of shown as text.
    var nameTip = 'Optional. Leave this blank and your session will be saved under an ' +
        'automatically generated random name, like the one shown here. The session name ' +
        'becomes part of the session’s URL, e.g. https://genome.ucsc.edu/s/' +
        sessEnc(C.userName) + '/[sessionName].';
    var descTip = 'Shown when the session is loaded, in the table below on mouseover, and in ' +
        'the Public Sessions gallery if this session is made public.';
    var privTip = 'To load saved session links later that were marked as private, you will need ' +
        'to be logged in.';
    return '<div class="sessSaveCard">' +
        '<div class="sessSaveHead"><span class="sessSaveTitle">' +
        'Save the current view as a stable session link</span>' + what + '</div>' +
        '<div class="sessSaveRow">' +
        '<div class="sessSaveField">' +
        '<input id="sessSaveName" class="sessSaveInput" type="text" maxlength="255" ' +
        'placeholder="Session name, default ' + randName + '">' +
        '<span class="sessInfo" title="' + nameTip + '">&#9432;</span></div>' +
        // The (i) sits outside the label, so clicking it does not toggle the checkbox.
        '<div class="sessSaveField">' +
        '<label class="sessSaveCheck"><input type="checkbox" id="sessSavePrivate"> ' +
        'Private: only I can load this session</label>' +
        '<span class="sessInfo" title="' + privTip + '">&#9432;</span></div>' +
        '</div>' +
        // Save sits after the description, the last field, so the form reads top to bottom.
        '<div class="sessSaveRow">' +
        '<div class="sessSaveField">' +
        '<input id="sessSaveDesc" class="sessSaveInput" type="text" maxlength="512" ' +
        'placeholder="Description (optional)">' +
        '<span class="sessInfo" title="' + descTip + '">&#9432;</span></div>' +
        '<button type="button" class="gbPill primary" id="sessSaveBtn" ' +
        'title="Save your current browser view as a named session">Save session</button>' +
        '</div>' +
        '</div>';
}

function sessRecentHtml(recent) {
    // A quick shortcut to re-save the session the user most recently used, keeping its name and
    // description.  Hidden when there are no saved sessions.  The button's own mouseover is easy to
    // miss, so a visible (i) bubble carries the same text.
    if (!recent) { return ''; }
    var tip = 'Update this session: overwrite it with the currently active view; keeps the ' +
        'session name and description identical';
    // Styled like the save card's title so the two boxes read as a pair: save a new session /
    // update an existing one.
    return '<div class="sessRecent"><span class="sessSaveTitle">Update and overwrite the most ' +
        'recently used session:</span> <b>' + sessEnc(recent.name) +
        '</b> <span class="sessRecentTime">(' + sessEnc(recent.lastUse) + ')</span> ' +
        '<button type="button" class="gbPill sessIconBtn" id="sessUpdateNow" data-key="' +
        sessEnc(recent.uid) + '" title="' + tip + '">' +
        SESS_UPDATE_SVG + 'Update now</button> <span class="sessInfo" title="' + tip + '">&#9432;</span></div>';
}

function sessScrollToTable() {
    // Arriving from another server's Server column or "Go to" button, on a #sessions link. The
    // browser cannot act on that anchor by itself: the table is built here, long after it has
    // given up looking for the element, so scroll to it once it exists.
    if (window.location.hash !== '#sessions') { return; }
    var el = document.getElementById('sessions');
    if (el) { el.scrollIntoView(); }
}

function sessMirrorLinks(mirrors) {
    // "genome-euro", or "genome-euro or genome-asia", each linking to that server's own hgSession.
    var links = mirrors.map(function(m) {
        return '<a href="' + sessEnc(m.url) + '" target="_blank" title="' + sessEnc(m.title) +
            '">' + sessEnc(m.label) + '</a>';
    });
    return links.length > 1 ?
        links.slice(0, -1).join(', ') + ' or ' + links[links.length - 1] : links[0];
}

function sessMirrorNoteHtml(C) {
    // Placeholder in the table toolbar, filled in by sessMergeMirrors() once the other servers
    // have answered - or not answered.
    return (C.mirrors || []).length ? '<div class="sessMirrorNote"></div>' : '';
}

function sessMirrorStatus(html) {
    var el = document.querySelector('#sessionApp .sessMirrorNote');
    if (el) { el.innerHTML = html; }
}

function sessMergeMirrors() {
    // Each of our servers keeps its own sessions, so the ones saved on the others are fetched
    // after this server's table is already on the screen, and merged into it - every row marked
    // in the Server column with the server it lives on.  One request: our own hgSession is what
    // asks the other nodes, so nothing here depends on cross-origin requests.
    var C = sessData.config;
    var mirrors = C.mirrors || [];
    if (!C.loggedIn || !mirrors.length) { return; }
    sessMirrorStatus('Also looking for your sessions on ' + sessMirrorLinks(mirrors) + '…');
    $.ajax({
        type: 'GET',
        url: 'hgSession',
        data: { hgS_doMirrorSessions: 1 },
        dataType: 'json',
        cache: false,
        success: function(resp) {
            var added = [], failed = [], n = 0;
            (resp.mirrors || []).forEach(function(m) {
                if (!m.sessions) { failed.push(m); return; }
                m.sessions.forEach(function(row) {
                    row.uid = 'R' + (n++);
                    row.remote = true;
                    row.server = m.label;
                    row.serverTitle = m.title;
                    row.serverUrl = m.url;
                    added.push(row);
                });
            });
            if (added.length) {
                sessData.sessions = sessData.sessions.concat(added);
                sessDt.rows.add(added).draw(false);   // keeps the current sort, search and page
            }
            // Only a server that did not answer is worth a word: one that did has its sessions in
            // the table now, named in the Server column.
            sessMirrorStatus(failed.length ?
                'Missing a session? We could not reach ' + sessMirrorLinks(failed) + '.' : '');
        },
        error: function() {
            sessMirrorStatus('Missing a session? We could not reach ' +
                             sessMirrorLinks(mirrors) + '.');
        }
    });
}

function sessTableHtml(C) {
    if (!C.loggedIn) { return ''; }
    // id="sessions" is the anchor a link from one of our other servers arrives on, see
    // sessScrollToTable().
    return '<div class="gbSection" id="sessions">Your saved sessions</div>' +
        '<table id="sessionAppTable" class="gbTable" style="width:100%"></table>';
}

function sessionBuild() {
    sessData = hgSessionData;
    // When the page was loaded with &measureTiming=1 the C side attaches sessData.timing; time the
    // client-side render too so the dialog shows the full server+client picture.
    var tBuildStart = (sessData.timing && window.performance) ? performance.now() : 0;
    var C = sessData.config;
    var app = $('#sessionApp');

    var acctHtml = sessAccountHtml(C);
    // The sign-in line uses the yellow banner style of the "experimental page" note, so a
    // signed-out user does not miss why there is no save form and no session list.
    var intro = '<div class="sessIntro">' +
        '<p>A saved session is a stable link to a Genome Browser view that you can save, load ' +
        'later, share or copy into a manuscript. See the ' +
        '<a href="' + sessEnc(C.helpUrl) + '" target="_blank">Sessions User’s Guide</a> and the ' +
        '<a href="' + sessEnc(C.galleryUrl) + '" target="_blank">Session Gallery</a>.</p>' +
        (acctHtml ? '<p class="gbBanner sessSignIn">' + acctHtml + '</p>' : '') + '</div>';

    // Every row carries the server it lives on; at this point they are all this server's own.
    // The sessions merged in later from the other nodes get theirs in sessMergeMirrors().
    (sessData.sessions || []).forEach(function(s, i) {
        s.uid = 'L' + i;
        s.server = C.thisServer ? C.thisServer.label : '';
        s.serverTitle = C.thisServer ? C.thisServer.title : '';
        s.serverUrl = '';   // this is that server, so the Server cell here is text, not a link
    });

    // The session most recently used (max lastUse: saved, overwritten or opened), for the one-click
    // "Update now".
    // Only this server's own sessions: "Update now" saves through this server's cart.
    var recent = null;
    (sessData.sessions || []).forEach(function(s) {
        if (s.remote) { return; }
        if (!recent || s.lastUseEpoch > recent.lastUseEpoch) { recent = s; }
    });

    app.html(
        intro +
        '<div id="sessMsg" class="sessMsg"></div>' +
        sessSaveCardHtml(C) +
        sessRecentHtml(recent) +
        sessAdvancedBarHtml() +
        sessTableHtml(C)
    );

    // Save current view.  Enter in either the name or the description field saves.
    $('#sessSaveBtn').on('click', sessDoSave);
    $('#sessSaveName, #sessSaveDesc').on('keydown', function(ev) {
        if (ev.key === 'Enter') { ev.preventDefault(); sessDoSave(); }
    });
    // Saving is what most people come here for, so the cursor starts in the name box (only there
    // when signed in).  preventScroll: the box is near the top, do not jump if the page is scrolled.
    var nameBox = document.getElementById('sessSaveName');
    if (nameBox) { nameBox.focus({preventScroll: true}); }

    // One-click overwrite of the most recently used session.
    if (recent) {
        $('#sessUpdateNow').on('click', function() {
            sessConfirm({
                title: 'Update session',
                bodyHtml: 'Overwrite <b>' + sessEnc(recent.name) + '</b> with the view you are ' +
                    'looking at now? The session name and description stay the same.',
                okLabel: 'Update now',
                onOk: function() { sessDoOverwrite(recent); }
            });
        });
    }

    $('#sessAdvBtn').on('click', function() { sessOpenAdvanced(C); });

    // Session table, then the sessions our other servers hold, merged in as they arrive.
    if (C.loggedIn) { sessBuildTable(); sessScrollToTable(); sessMergeMirrors(); }

    if (typeof convertTitleTagsToMouseovers === 'function') { convertTitleTagsToMouseovers(); }
    if (C.loggedIn) { sessApplyTooltips(); }

    // Timing report (only when loaded with &measureTiming=1): a pill that opens the shared dialog.
    if (sessData.timing) {
        var clientRows = [{ label: 'build page (JS)',
                            ms: Math.round(performance.now() - tBuildStart) }];
        var pill = document.createElement('button');
        pill.type = 'button';
        pill.className = 'gbPill';
        pill.id = 'sessTimingBtn';
        pill.innerHTML = '&#9201; Timing';
        pill.title = 'Show where this page spent its time (server and browser)';
        pill.addEventListener('click', function() {
            gbShowTimingDialog(sessData.timing, clientRows);
        });
        var bar = document.querySelector('#sessionApp .sessToolbar') ||
                  document.getElementById('sessionApp');
        bar.appendChild(pill);
        // measureTiming=1 on the URL is an explicit request to see the numbers, so open the dialog
        // right away; the pill stays for reopening it after Close.
        gbShowTimingDialog(sessData.timing, clientRows);
    }
}

// ---- bulk select / delete ------------------------------------------------

function sessToggleSelect() {
    if (sessSelectMode) { sessDeleteSelected(); } else { sessSetSelectMode(true); }
}

function sessSetSelectMode(on) {
    sessSelectMode = on;
    sessDt.column(0).visible(on);   // the leading checkbox column
    var b = document.getElementById('sessSelectBtn');
    var cancel = document.getElementById('sessSelCancelBtn');
    if (cancel) { cancel.style.display = on ? '' : 'none'; }
    if (on) {
        b.textContent = 'Delete all selected';
        b.classList.add('primary');
    } else {
        b.textContent = 'Select';
        b.classList.remove('primary');
        $('#sessionAppTable .sessSelChk, #sessSelAll').prop('checked', false);
    }
}

function sessDeleteSelected() {
    var keys = [];
    $('#sessionAppTable tbody .sessSelChk:checked').each(function() {
        keys.push(this.getAttribute('data-key'));
    });
    if (keys.length === 0) { sessSetSelectMode(false); return; }   // nothing picked: just exit
    sessConfirm({
        title: 'Delete selected sessions',
        bodyHtml: 'Delete <b>' + keys.length + '</b> selected session' +
            (keys.length === 1 ? '' : 's') + '? This cannot be undone.',
        okLabel: 'Delete ' + keys.length,
        okClass: 'danger',
        onOk: function() {
            sessModalClose();
            var remaining = keys.length;
            function done() { if (--remaining === 0) { window.location.reload(); } }
            keys.forEach(function(key) {
                var row = sessByKey(key);
                if (!row) { done(); return; }
                sessAjax(sessActParams(SESS_ACT.del, row), done, done);
            });
        }
    });
}

function sessBuildTable() {
    sessDt = $('#sessionAppTable').DataTable({
        data: sessData.sessions,
        pageLength: 15,
        lengthChange: true,
        lengthMenu: [[15, 50, 100, -1], [15, 50, 100, 'All']],
        order: [[3, 'desc']],   // newest (Created) first by default
        dom: '<"sessToolbar"fl>rt<"sessFoot"ip>',
        language: { searchPlaceholder: 'Search sessions', search: '', lengthMenu: 'Show _MENU_',
                    emptyTable: 'No saved sessions yet.' },
        columns: [
            { title: '<input type="checkbox" id="sessSelAll" title="Select all on this page">',
              className: 'sessSelCol', data: null, orderable: false, searchable: false, visible: false,
              render: function(d, type, row) {
                  if (row.remote) { return ''; }
                  return '<input type="checkbox" class="sessSelChk" data-key="' +
                      sessEnc(row.uid) + '">'; } },
            { title: 'Session', className: 'sessNameCol', data: 'name',
              render: function(d, type, row) {
                  return (type === 'display') ? sessNameCellHtml(row) : row.name; } },
            { title: 'Assembly and Locus', data: 'db',
              render: function(d, type, row) {
                  if (type !== 'display') { return row.db || ''; }
                  var html = sessEnc(row.db || 'n/a');
                  // Region: band, locus (gene) and the position shortened to Mbp, so it all fits.
                  var region = [];
                  if (row.band) { region.push(sessEnc(row.band)); }
                  if (row.locus) { region.push(sessEnc(row.locus)); }
                  if (row.position) { region.push(sessEnc(sessMbpPos(row.position))); }
                  if (region.length) {
                      html += ' <span class="sessPos">' + region.join('&nbsp;&nbsp; ') + '</span>';
                  }
                  return html; } },
            { title: 'Created', data: 'createdEpoch',
              render: function(d, type, row) {
                  return (type === 'display') ?
                      '<span title="' + sessEnc(row.createdFull || row.created) + '">' +
                      sessEnc(row.created) + '</span>' : row.createdEpoch; } },
            { title: 'Last used', data: 'lastUseEpoch',
              render: function(d, type, row) {
                  return (type === 'display') ?
                      '<span title="' + sessEnc(row.lastUse) + '">' +
                      sessEnc(row.lastUseDate || row.lastUse) + '</span>' : row.lastUseEpoch; } },
            { title: 'Views', data: 'useCount',
              render: function(d, type) { return (type === 'display') ? sessNum(d) : d; } },
            { title: 'Server', data: 'server',
              render: function(d, type, row) {
                  if (type !== 'display') { return row.server || ''; }
                  // The session lives on that server and only there. Another server's name links
                  // to its own sessions page; this one's is plain text, it is where you already
                  // are. Either way the gbNode label ("European Server") is the mouseover.
                  var label = sessEnc(row.server || ''), title = sessEnc(row.serverTitle || '');
                  if (!row.remote || !row.serverUrl) {
                      return '<span title="' + title + '">' + label + '</span>';
                  }
                  return '<a href="' + sessEnc(row.serverUrl) + '" title="' + title +
                      '">' + label + '</a>'; } },
            { title: 'Actions', className: 'sessActionsCol', data: null, orderable: false,
              searchable: false,
              render: function(d, type, row) { return (type === 'display') ? sessActionsHtml(row) : ''; } }
        ]
    });

    // Every redraw brings rows the tooltip conversion has not seen yet.
    $('#sessionAppTable').on('draw.dt', sessApplyTooltips);

    // The name link has no hgsid, so it can be copied and shared.  A plain click loads the session
    // into this tab's hgsid, so the copy of the view that the load replaces is this tab's, not that
    // of the cart another tab saved last.  As on the classic list.
    // With hg.conf sessionLoadNewTab, the click opens a new tab instead, without an hgsid: the cart
    // then makes a new hgsid for it, and this tab's view stays as it was.
    $('#sessionAppTable tbody').on('click', 'a.sessNameLink', function(ev) {
        if (ev.ctrlKey || ev.metaKey || ev.shiftKey || ev.button !== 0) { return true; }
        var row = sessByKey(this.getAttribute('data-key'));
        if (!row || row.remote) { return true; }   // another server's session, our hgsid is no use
        ev.preventDefault();
        if (sessData.config.loadNewTab) {
            window.open(row.loadUrl, '_blank');
            return false;
        }
        // shareUrl can be the short /s/user/name link, which takes no CGI variables: use loadUrl.
        window.location.href = row.loadUrl + '&' + encodeURIComponent(sessData.config.cartVar) +
            '=' + encodeURIComponent(sessData.config.hgsid);
        return false;
    });

    // Delegate the row action buttons.
    $('#sessionAppTable tbody').on('click', 'button[data-act]', function() {
        var act = this.getAttribute('data-act');
        var row = sessByKey(this.getAttribute('data-key'));
        if (!row) { return; }
        if (act === 'overwrite') { sessOpenOverwrite(row); }
        else if (act === 'share') { sessOpenShare(row); }
        else if (act === 'edit') { sessOpenEdit(row); }
        else if (act === 'delete') { sessOpenDelete(row); }
        else if (act === 'server' && row.serverUrl) { window.location.href = row.serverUrl; }
    });

    // Bulk-select control: a "Select" button after the length dropdown reveals a checkbox column and
    // becomes a primary "Delete all selected" button.
    var selBtn = document.createElement('button');
    selBtn.type = 'button';
    selBtn.id = 'sessSelectBtn';
    selBtn.className = 'gbPill';
    selBtn.textContent = 'Select';
    selBtn.title = 'Select multiple sessions to delete them at once';
    document.querySelector('#sessionApp .sessToolbar').appendChild(selBtn);
    $(selBtn).on('click', sessToggleSelect);
    // Way out of select mode: without it the only exit is "Delete all selected" with nothing
    // checked.  Only shown while select mode is on.
    var cancelBtn = document.createElement('button');
    cancelBtn.type = 'button';
    cancelBtn.id = 'sessSelCancelBtn';
    cancelBtn.className = 'gbPill';
    cancelBtn.textContent = 'Cancel';
    cancelBtn.title = 'Leave select mode and clear the checkboxes';
    cancelBtn.style.display = 'none';
    document.querySelector('#sessionApp .sessToolbar').appendChild(cancelBtn);
    $(cancelBtn).on('click', function() { sessSetSelectMode(false); });
    // The "missing a session?" note rides along at the end of the toolbar, after the buttons, so
    // that it does not take a line of its own above the table.
    var note = sessMirrorNoteHtml(sessData.config);
    if (note) {
        document.querySelector('#sessionApp .sessToolbar').insertAdjacentHTML('beforeend', note);
    }
    // Header "select all" toggles every checkbox on the current page.
    $('#sessionAppTable').on('change', '#sessSelAll', function() {
        $('#sessionAppTable tbody .sessSelChk').prop('checked', this.checked);
    });

    // Column-header tooltips (set title, then let utils.js convert to styled mouseovers).
    var tips = {
        'Session': 'Click a name to load that session in the Genome Browser',
        'Assembly and Locus': 'The genome assembly and the position this session was saved on',
        'Created': 'When the session was first saved',
        'Last used': 'When the session was last saved or loaded',
        'Views': 'How many times this session has been loaded',
        'Actions': 'Share, edit, update with your current view, or delete'
    };
    $('#sessionAppTable thead th').each(function() {
        var t = tips[$(this).text().trim()];
        if (t) { $(this).attr('title', t); }
    });
}

$(document).ready(function() {
    if (typeof hgSessionData !== 'undefined' && document.getElementById('sessionApp')) {
        sessionBuild();
    }
});
