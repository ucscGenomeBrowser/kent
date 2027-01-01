// hgTracks.js - Javascript for use in hgTracks CGI

// Copyright (C) 2008 The Regents of the University of California

// "use strict";
// Don't complain about line break before '||' etc:
/* jshint -W014 */
/* jshint esversion: 8 */


var debug = false;

/* Data passed in from CGI via the hgTracks object:
 *
 * string cgiVersion      // CGI_VERSION
 * string chromName       // current chromosome
 * int winStart           // genomic start coordinate (0-based, half-open)
 * int winEnd             // genomic end coordinate
 * int newWinWidth        // new width (in bps) if user clicks on the top ruler
 * boolean revCmplDisp    // true if we are in reverse display
 * int insideX            // width of side-bar (in pixels)
 * int rulerClickHeight   // height of ruler (in pixels) - zero if ruler is hidden
 * boolean inPlaceUpdate  // true if in-place-update is turned on
 * int imgBox*            // various drag-scroll values
 * boolean measureTiming  // true if measureTiming is on
 * Object trackDb         // hash of trackDb entries for tracks which are visible on current page
 * string highlight       // highlight string, in format chrom#start#end#color|chrom2#start2#end2#color2|...
 * string prevHlColor     // the last highlight color that the user picked
 */

/* IE11 compatibility - IE doesn't have string startsWith and never will */
if (!String.prototype.startsWith) {
  String.prototype.startsWith = function(searchString, position) {
    position = position || 0;
    return this.indexOf(searchString, position) === position;
  };
}

function initVars()
{  // There are various entry points, so we call initVars in several places to make sure all is well
    if (typeof(hgTracks) !== "undefined" && !genomePos.original) {
        // remember initial position and size so we can restore it if user cancels
        genomePos.original = genomePos.getOriginalPos();
        genomePos.originalSize = $('#size').text().replace(/,/g, ""); // strip out any commas
        dragSelect.originalCursor = jQuery('body').css('cursor');

        if (typeof (igv) !== "undefined") {
            igv.initIgvUcsc();
        }

        imageV2.imgTbl = $('#imgTbl');
        // imageV2.enabled === true unless: advancedJavascript===false, or trackSearch, or config pg
        imageV2.enabled = (imageV2.imgTbl && imageV2.imgTbl.length > 0);

        // jQuery load function with stuff to support drag selection in track img
        if (theClient.isSafari()) {
            // Safari has the following bug: if we update the hgTracks map dynamically,
            // the browser ignores the changes (even though if you look in the DOM the changes
            // are there). So we have to do a full form submission when the user changes
            // visibility settings or track configuration.
            // As of 5.0.4 (7533.20.27) this is problem still exists in safari.
            // As of 5.1 (7534.50) this problem appears to have been fixed - unfortunately,
            // logs for 7/2011 show vast majority of safari users are pre-5.1 (5.0.5 is by far
            // the most common).
            //
            // Early versions of Chrome had this problem too, but this problem went away
            // as of Chrome 5.0.335.1 (or possibly earlier).
            //
            // KRR/JAT 2/2016:
            // This Safari issue is likely resolved in all current versions.  However the test
            // for version had been failing, likely for some time now.
            // (As of 9.0.9, possibly earlier, the 3rd part of the version is included in the
            // user agent string, so must be accounted for in string match)
            // Consequences were that page refresh was used instead of img update (e.g. 
            // for drag-zoom).  And UI dialog was unable to update (e.g. via Apply button).
            imageV2.mapIsUpdateable = false;
            var reg = new RegExp("Version\/([0-9]+.[0-9]+)(.[0-9]+)? Safari");
            var a = reg.exec(navigator.userAgent);
            if (a && a[1]) {
                var version = Number(a[1]);
                if (version >= 5.1) {
                    imageV2.mapIsUpdateable = true;
                }
            }
        }
        imageV2.inPlaceUpdate = hgTracks.inPlaceUpdate && imageV2.mapIsUpdateable;
    }
}

  /////////////////////////////////////
 ////////// Genomic position /////////
/////////////////////////////////////
var genomePos = {

    original: null,
    originalSize: 0,

    linkFixup: function (pos, id, reg, endParamName)
    {   // fixup external links (e.g. ensembl)
        var ele = $(document.getElementById(id));
        if (ele.length) {
            var link = ele.attr('href');
            var a = reg.exec(link);
            if (a && a[1]) {
                ele.attr('href', a[1] + pos.start + "&" + endParamName + "=" + pos.end);
            }
        }
    },

    setByCoordinates: function (chrom, start, end)
    {
        var newPosition = chrom + ":" + start + "-" + end;
        genomePos.set(newPosition, end - start + 1);
        return newPosition;
    },

    getElement: function ()
    {
    // Return position box object
        var tags = document.getElementsByName("position");
        // There are multiple tags with name === "position" (the visible position text input
        // and a hidden with id='positionHidden'); we return value of visible element.
        for (var i = 0; i < tags.length; i++) {
                var ele = tags[i];
                if (ele.id !== "positionHidden") {
                    return ele;
                }
        }
        return null;
    },

    get: function ()
    {
    // Return current value of position box
        var ele = genomePos.getElement();
        if (ele) {
            return ele.value;
        }
        return null;
    },

    getOriginalPos: function ()
    {
        return genomePos.original || genomePos.get();
    },

    revertToOriginalPos: function ()
    {
    // undo changes to position (i.e. after user aborts a drag-and-select).
        this.set(this.original, this.originalSize);
    },

    undisguisePosition: function(position) // UN-DISGUISE VMODE
    {   // find the virt position
        //  position should be real chrom span
        var pos = parsePosition(position);
        if (!pos)
            return position; // some parsing error, return original
        var start = pos.start - 1;
        var end = pos.end;
        var chromName = hgTracks.windows[0].chromName;
        if (pos.chrom !== chromName)
            return position; // return original
        var newStart = -1;
        var newEnd = -1;
        var lastW = null;
        var windows = null;
        for (j=0; j < 3; ++j) {
            if (j === 0) windows = hgTracks.windowsBefore;
            if (j === 1) windows = hgTracks.windows;
            if (j === 2) windows = hgTracks.windowsAfter;
            for (i=0,len=windows.length; i < len; ++i) {
                var w = windows[i];
                //  double check chrom is same thoughout all windows, otherwise warning, return original value
                if (w.chromName != chromName) {
                    return position; // return original
                }
                // check that the regions are ascending and non-overlapping
                if (lastW && w.winStart < lastW.winEnd) {
                    return position; // return original
                }
                // overlap with position?
                //  if intersection, 
                if (w.winEnd > start && end > w.winStart) {
                    var s = Math.max(start, w.winStart);
                    var e = Math.min(end, w.winEnd);
                    var cs = s - w.winStart + w.virtStart;
                    var ce = e - w.winStart + w.virtStart;
                    if (newStart === -1)
                        newStart = cs;
                    newEnd = ce;
                }
                lastW = w;
            }
        }
        //  return new virt undisguised position as a string
        var newPos = "multi:" + (newStart+1) + "-" + newEnd;
        return newPos;
    },

    disguiseSize: function(position) // DISGUISE VMODE
    {   // find the real size of the windows spanned
        //  position should be a real chrom span
        var pos = parsePosition(position);
        if (!pos)
            return 0;
        var start = pos.start - 1;
        var end = pos.end;
        var newSize = 0;
        var windows = null;
        for (j=0; j < 3; ++j) {
            if (j === 0) windows = hgTracks.windowsBefore;
            if (j === 1) windows = hgTracks.windows;
            if (j === 2) windows = hgTracks.windowsAfter;
            for (i=0,len=windows.length; i < len; ++i) {
                var w = windows[i];
                // overlap with position?
                //  if intersection, 
                if (w.winEnd > start && end > w.winStart) {
                    var s = Math.max(start, w.winStart);
                    var e = Math.min(end, w.winEnd);
                    newSize += (e - s);
                }
            }
        }
        //  return real size of the disguised position 
        return newSize;
    },

    disguisePosition: function(position) // DISGUISE VMODE
    {   // find the single-chrom range spanned
        //  position should be virt
        var pos = parsePosition(position);
        if (!pos)
            return position; // some parsing error, return original
        var start = pos.start - 1;
        var end = pos.end;
        var chromName = hgTracks.windows[0].chromName;
        var newStart = -1;
        var newEnd = -1;
        var lastW = null;
        var windows = null;
        for (j=0; j < 3; ++j) {
            if (j === 0) windows = hgTracks.windowsBefore;
            if (j === 1) windows = hgTracks.windows;
            if (j === 2) windows = hgTracks.windowsAfter;
            for (i=0,len=windows.length; i < len; ++i) {
                var w = windows[i];
                //  double check chrom is same thoughout all windows, otherwise warning, return original value
                if (w.chromName != chromName) {
                    return position; // return undisguised original
                }
                // check that the regions are ascending and non-overlapping
                if (lastW && w.winStart < lastW.winEnd) {
                    return position; // return undisguised original
                }
                // overlap with position?
                //  if intersection, 
                if (w.virtEnd > start && end > w.virtStart) {
                    var s = Math.max(start, w.virtStart);
                    var e = Math.min(end, w.virtEnd);
                    var cs = s - w.virtStart + w.winStart;
                    var ce = e - w.virtStart + w.winStart;
                    if (newStart === -1)
                        newStart = cs;
                    newEnd = ce;
                }
                lastW = w;
            }
        }
        //  return new non-virt disguised position as a string
        var newPos = chromName + ":" + (newStart+1) + "-" + newEnd;
        return newPos;
    },

    set: function (position, size)
    {   // Set value of position and size (in hiddens and input elements).
        // We assume size has already been commified.
        // Either position or size may be null.

        // stack dump  // DEBUG
        //console.trace();
        // NOT work on safari
        //var obj = {};
        //Error.captureStackTrace(obj);
        //warn("genomePos.set() called "+obj.stack);

        position = position.replace(/,/g, ""); // strip out any commas
        position.replace("virt:", "multi:");

        if (position) {
            // DISGUISE VMODE
            //warn("genomePos.set() called, position = "+position);
            if (hgTracks.virtualSingleChrom && (position.search("multi:")===0)) {
                var newPosition = genomePos.disguisePosition(position);
                //warn("genomePos.set() position = "+position+", newPosition = "+newPosition);
                position = newPosition;
            }
        }
        if (position) {
            // There are multiple tags with name === "position"
            // (one in TrackHeaderForm and another in TrackForm).
            var tags = document.getElementsByName("position");
            for (var i = 0; i < tags.length; i++) {
                var ele = tags[i];
                ele.value = position;
            }
        }
        var pos = parsePosition(position);
        if ($('#positionDisplay').length) {
            // add commas to positionDisplay
            var commaPosition = position;
            if (pos)
                commaPosition = pos.chrom+":"+commify(pos.start)+"-"+commify(pos.end);  
            $('#positionDisplay').text(commaPosition);
        }
        if (size) {
            if (hgTracks.virtualSingleChrom && (position.search("multi:")!==0)) {
                var newSize = genomePos.disguiseSize(position);
                //warn("genomePos.set() position = "+position+", newSize = "+newSize);
                if (newSize > 0)
                    size = newSize;
            }
            $('#size').text(commify(size)); // add commas
        }
        if (pos) {
            // fixup external static links on page'

            // Example ensembl link:
            // http://www.ensembl.org/Homo_sapiens/contigview?chr=21&start=33031934&end=33041241
            genomePos.linkFixup(pos, "ensemblLink", new RegExp("(.+start=)[0-9]+"), "end");

            // Example NCBI Map Viewer link (obsolete):
            // https://www.ncbi.nlm.nih.gov/mapview/maps.cgi?taxid=9606&CHR=21&BEG=33031934&END=33041241
            genomePos.linkFixup(pos, "ncbiLink", new RegExp("(.+BEG=)[0-9]+"), "END");

            // Example NCBI Genome Data Viewer link
            // https://www.ncbi.nlm.nih.gov/genome/gdv/browser/?id=GCF_000001405.37&chr=4&from=45985744&to=45991655&context=genome
            genomePos.linkFixup(pos, "ncbiLink", new RegExp("(.+from=)[0-9]+"), "to");

            // Example medaka link: 
            // http://utgenome.org/medakabrowser_ens_jump.php?revision=version1.0&chr=chromosome18&start=14435198&end=14444829
            genomePos.linkFixup(pos, "medakaLink", new RegExp("(.+start=)[0-9]+"), "end");

            var link;
            var reg;
            var a;
            if ($('#wormbaseLink').length) {
                // e.g. http://www.wormbase.org/db/gb2/gbrowse/c_elegans?name=II:14646301-14667800
                link = $('#wormbaseLink').attr('href');
                reg = new RegExp("(.+:)[0-9]+");
                a = reg.exec(link);
                if (a && a[1]) {
                    $('#wormbaseLink').attr('href', a[1] + pos.start + "-" + pos.end);
                }
            }
            // Fixup DNA link; e.g.: 
            // hgc?hgsid=2999470&o=114385768&g=getDna&i=mixed&c=chr7&l=114385768&r=114651696&db=panTro2&hgsid=2999470
            if ($('#dnaLink').length) {
                link = $('#dnaLink').attr('href');
                reg = new RegExp("(.+&o=)[0-9]+.+&db=[^&]+(.*)");
                a = reg.exec(link);
                if (a && a[1]) {
                    var url = a[1] + (pos.start - 1) + "&g=getDna&i=mixed&c=" + pos.chrom;
                    url += "&l=" + (pos.start - 1) + "&r=" + pos.end + "&db=" + getDb() + a[2];
                    $('#dnaLink').attr('href', url);
                }
            }
        }
        if (!imageV2.backSupport)
            imageV2.markAsDirtyPage();
    },

    getXLimits : function(img, slop) {
        // calculate the min/max x position for drag-select, such that user cannot drag into the label area
        var imgWidth = jQuery(img).width();
        var imgOfs = jQuery(img).offset();
        var leftX = hgTracks.revCmplDisp ?  imgOfs.left - slop :
                                            imgOfs.left + hgTracks.insideX - slop;
        var rightX = hgTracks.revCmplDisp ? imgOfs.left + imgWidth - hgTracks.insideX + slop :
                                            imgOfs.left + imgWidth + slop;

        return [leftX, rightX];
    },

    check: function (img, selection)
    {   // return true if user's selection is still w/n the img (including some slop).
        var imgWidth = jQuery(img).width();
        var imgHeight = jQuery(img).height();
        var imgOfs = jQuery(img).offset();
        var slop = 10;

        // No need to check the x limits anymore, as imgAreaSelect is doing that now.
        return  (  (selection.event.pageY >= (imgOfs.top - slop))
                && (selection.event.pageY <  (imgOfs.top + imgHeight + slop)));
    },

    pixelsToBases: function (img, selStart, selEnd, winStart, winEnd, addHalfBp)
    {   // Convert image coordinates to chromosome coordinates
        var imgWidth = jQuery(img).width() - hgTracks.insideX;
        var width = hgTracks.winEnd - hgTracks.winStart;
        var mult = width / imgWidth;   // mult is bp/pixel multiplier
 
        // where does a bp position start on the screen?
        // For things like drag-select, if the user ends just before the nucleotide itself, do not count
        // the nucleotide itself as selected. But for things like clicks onto
        // a selection, if the user right-clicks just before the middle of the
        // nucleotide, we certainly want to use this position.
        var halfBpWidth = 0;
        if (addHalfBp)
            halfBpWidth = (imgWidth / width) / 2; // how many pixels does one bp take up;

        var startDelta;   // startDelta is how many bp's to the right/left
        var x1;

        // The magic number three appear at another place in the code 
        // as LEFTADD. It was originally annotated as "borders or cgi item calc
        // ?" by Larry. It has to be used when going any time when converting 
        // between pixels and coordinates.
        selStart -= 3;
        selEnd -= 3;

        if (hgTracks.revCmplDisp) {
            x1 = Math.min(imgWidth, selStart);
            startDelta = Math.floor(mult * (imgWidth - x1 - halfBpWidth));
        } else {
            x1 = Math.max(hgTracks.insideX, selStart);
            startDelta = Math.floor(mult * (x1 - hgTracks.insideX + halfBpWidth));
        }
        var endDelta;
        var x2;
        if (hgTracks.revCmplDisp) {
            endDelta = startDelta;
            x2 = Math.min(imgWidth, selEnd);
            startDelta = Math.floor(mult * (imgWidth - x2 + halfBpWidth));
        } else {
            x2 = Math.max(hgTracks.insideX, selEnd);
            endDelta = Math.floor(mult * (x2 - hgTracks.insideX - halfBpWidth));
        }
        var newStart = hgTracks.winStart + startDelta;
        var newEnd = hgTracks.winStart + 1 + endDelta;

        // if user selects space between two bases, start>end can happen
        if (newStart >= newEnd)
            newStart = newEnd-1;

        if (newEnd > winEnd) {
            newEnd = winEnd;
        }
        return {chromStart : newStart, chromEnd : newEnd};
    },

    chromToVirtChrom: function (chrom, chromStart, chromEnd)
    {   // Convert regular chromosome position to virtual chrom coordinates using hgTracks.windows list
        // Consider the first contiguous set of overlapping regions to define the match (for now).
        // only works for regions covered by the current hgTracks.windows
        var virtStart = -1, virtEnd = -1;
        var s,e;
        var i, len;
        for (i = 0, len = hgTracks.windows.length; i < len; ++i) {
            var w = hgTracks.windows[i];
            var overlap = (chrom == w.chromName && chromEnd > w.winStart && w.winEnd > chromStart);
            if (virtStart == -1) {
                if (overlap) {
                    // when they overlap the first time
                    s = Math.max(chromStart, w.winStart);
                    e = Math.min(chromEnd, w.winEnd);
                    virtStart = w.virtStart + (s - w.winStart);
                    virtEnd   = w.virtStart + (e - w.winStart);
                } else {
                    // until they overlap
                    // do nothing
                }
            } else {
                if (overlap) {
                    // while they continue to overlap, extend
                    e = Math.min(chromEnd, w.winEnd);
                    virtEnd   = w.virtStart + (e - w.winStart);
                } else {
                    // when they do not overlap anymore, stop
                    break;
                }
            }
        }
        return {chromStart : virtStart, chromEnd : virtEnd};
    },

    selectionPixelsToBases: function (img, selection)
    {   // Convert selection x1/x2 coordinates to chromStart/chromEnd.
        return genomePos.pixelsToBases(img, selection.x1, selection.x2,
                                        hgTracks.winStart, hgTracks.winEnd, true);
    },

    update: function (img, selection, singleClick)
    {
        // For a drag-select keep the half-base offset (addHalfBp) so an edge that
        // ends just before a base does not count that base.  For a single click turn
        // it off so both edges resolve to the same base under the pointer: with it on,
        // at single-base zoom a left click drifted one base left while a right click
        // could not move at all.
        var pos = genomePos.pixelsToBases(img, selection.x1, selection.x2,
                                            hgTracks.winStart, hgTracks.winEnd, !singleClick);
        // singleClick is true when the mouse hasn't moved (or has only moved a small amount).
        if (singleClick) {
            var center = (pos.chromStart + pos.chromEnd)/2;
            pos.chromStart = Math.floor(center - hgTracks.newWinWidth/2);
            pos.chromEnd = pos.chromStart + hgTracks.newWinWidth;
            // clip
            if (pos.chromStart < hgTracks.chromStart)
                pos.chromStart = hgTracks.chromStart; // usually  1
            if (pos.chromEnd > hgTracks.chromEnd)
                pos.chromEnd = hgTracks.chromEnd; // usually virt chrom size

            // save current position so that that it may be restored after highlight or cancel.
            genomePos.original = genomePos.getOriginalPos();
            genomePos.originalSize = $('#size').text().replace(/,/g, ""); // strip out any commas

        }
        var newPosition = genomePos.setByCoordinates(hgTracks.chromName,
                                                            pos.chromStart+1, pos.chromEnd);
        return newPosition;
    },

    handleChange: function (response, status)
    {
        var json = JSON.parse(response);
        genomePos.set(json.pos);
    },

    changeAssemblies: function (ele)  // UNUSED?  Larry's experimental code
    {   // code to update page when user changes assembly select list.
        $.ajax({
                type: "GET",
                url: "../cgi-bin/hgApi",
                data: cart.varsToUrlData({ 'hgsid': getHgsid(), 'cmd': 'defaultPos', 'db': getDb() }),
                dataType: "html",
                trueSuccess: genomePos.handleChange,
                success: catchErrorOrDispatch,
                error: errorHandler,
                cache: true
            });
        return false;
    },


    convertedVirtCoords : {chromStart : -1, chromEnd : -1},

    handleConvertChromPosToVirtCoords: function (response, status)
    {
        var virtStart = -1, virtEnd = -1;
        var newJson = scrapeVariable(response, "convertChromToVirtChrom");
        if (!newJson) {
            warn("convertChromToVirtChrom object is missing from the response");
        } else {
            virtStart = newJson.virtWinStart;
            virtEnd   = newJson.virtWinEnd;
        }
        genomePos.convertedVirtCoords = {chromStart : virtStart, chromEnd : virtEnd};
    },

    convertChromPosToVirtCoords: function (chrom, chromStart, chromEnd)
    {   // code to convert chrom position to virt coords
        genomePos.convertedVirtCoords = {chromStart : -1, chromEnd : -1};  // reset
        var pos = chrom+":"+(chromStart+1)+"-"+chromEnd; // easier to pass 1 parameter than 3
        $.ajax({
                type: "GET",
                async: false, // wait for result
                url: "../cgi-bin/hgTracks",
                data: cart.varsToUrlData({ 'hgt.convertChromToVirtChrom': pos, 'hgt.trackImgOnly' : 1, 'hgsid': getHgsid(), 'db': getDb() }),
                dataType: "html",
                trueSuccess: genomePos.handleConvertChromPosToVirtCoords,
                success: catchErrorOrDispatch,
                error: errorHandler,
                cache: false
            });
        return genomePos.convertedVirtCoords;
    },

    positionDisplayDialog: function ()
    // Show the virtual and real positions of the windows
    {   
        var position = genomePos.get();
        position.replace("virt:", "multi:");
        var positionDialog = $("#positionDialog")[0];
        if (!positionDialog) {
            $("body").append("<div id='positionDialog'><span id='positionDisplayPosition'></span>");
            positionDialog = $("#positionDialog")[0];
        }
        // A multi-region space has one window, so the server lists its regions apart from
        // hgTracks.windows.  refs #37788
        var windows = hgTracks.windows || hgTracks.spaceRegions;
        if (windows) {
            var i, len, end;
            var windowCount = hgTracks.windows ? windows.length : hgTracks.spaceRegionCount;
            if (!hgTracks.windows && (hgTracks.virtModeType === "customUrl" ||
                                      hgTracks.virtModeType === "singleAltHaplo")) {
                // These two name the virtual chromosome, and the position can be a source one.
                position = "multi:" + (hgTracks.winStart + 1) + "-" + hgTracks.winEnd;
            }
            var matches = /^multi:[0-9]+-([0-9]+)/.exec(position);
            var modeType = (hgTracks.virtModeType === "customUrl" ? "Custom regions on virtual chromosome" :
                            (hgTracks.virtModeType === "exonMostly" ? "Exon view of" :
                            (hgTracks.virtModeType === "maneExons" ? "Exon view of" :
                            (hgTracks.virtModeType === "maneGenes" ? "Gene view of" :
                            (hgTracks.virtModeType === "trackItems" ? "Track items view of" :
                            (hgTracks.virtModeType === "geneMostly" ? "Gene view of" :
                            (hgTracks.virtModeType === "singleAltHaplo" ? "Alternate haplotype as virtual chromosome" :
                                        "Unknown mode")))))));
            var str = modeType + "&nbsp;" + position;
            if (matches) {
                end = matches[1];
                if (end < hgTracks.chromEnd) {
                    str += ". Full virtual region is multi:1-" + hgTracks.chromEnd + ". Zoom out to view.";
                }
            }
            if (!(hgTracks.virtualSingleChrom && (windows.length === 1))) {
                var w;
                if (windows.length <= 10) {
                    str += "<p><table>\n";
                    for (i=0,len=windows.length; i < len; ++i) {
                        w = windows[i];
                        str += "<tr><td>" + w.chromName + ":" + (w.winStart+1) + "-" + w.winEnd + "</td><td>" + 
                                    (w.winEnd - w.winStart) + " bp" + "</td></tr>\n";
                    }
                    str += "</table></p>\n";
                } else {
                    str += "<br><ul style='list-style-type:none; max-height:200px; padding:0; width:80%; overflow:hidden; overflow-y:scroll;'>\n";
                    for (i=0,len=windows.length; i < len; ++i) {
                        w = windows[i];
                        str += "<li>" + w.chromName + ":" + (w.winStart+1) + "-" + w.winEnd +
                                    "&nbsp;&nbsp;&nbsp;" + (w.winEnd - w.winStart) + " bp" + "</li>\n";
                    }
                    str += "</ul>\n";
                    if (windowCount > windows.length) {
                        str += "The first " + commify(windows.length) + " of " +
                                    commify(windowCount) + " regions are listed.";
                    }
                }
            }
            $("#positionDisplayPosition").html(str);
        } else {
            $("#positionDisplayPosition").html(position);
        }
        $(positionDialog).dialog({
                modal: true,
                title: "Multi-Region Position Ranges",
                closeOnEscape: true,
                resizable: false,
                autoOpen: false,
                minWidth: 400,
                minHeight: 40,

                close: function() {
                    // All exits to dialog should go through this
                    $(imageV2.imgTbl).imgAreaSelect({hide:true});
                    $(this).hide();
                    $('body').css('cursor', ''); // Occasionally wait cursor got left behind
                }
        });
        $(positionDialog).dialog('open');
    }

};

  /////////////////////////////////////
 //// Creating items             /////
/////////////////////////////////////
var myVariants = {
    // Built-in column names, mirrored on the server in
    // myVariantsTrack.c:reservedFieldNames.
    // Mirrors reservedFieldNames in myVariantsTrack.c: the columns, plus the
    // names the details page uses for its own controls.
    reservedFieldNames: ["bin", "chrom", "chromStart", "chromEnd", "name", "score",
        "strand", "thickStart", "thickEnd", "itemRgb", "blockCount", "blockSizes",
        "chromStarts", "description", "db", "ref", "alt", "mouseover",
        "itemType", "subType", "exonFrames", "id",
        "delete", "cancel", "moveTo", "moveToNew", "moveSave", "moveSaveMsg", "moveWarn",
        "projectSelect", "position"],

    // The create dialog's form, stashed by createBedForm. Anything that has to
    // reach a form field before the dialog is in the document goes through this,
    // since getElementById cannot see a detached form. Null until the form is
    // built, and it is never built for a user who is not logged in.
    formEle: null,

    viewIsOneSequence: function() {
        // FALSE in multi-region view, whose made-up sequence is not a place an
        // annotation can go.
        return hgTracks.chromName !== "multi" && hgTracks.chromName !== "virt";
    },

    typeForSpan: function(type, bedStart, bedEnd) {
        // The type to use for a position of this size: a small variant spans
        // a few bases, so a longer range picked while the form was on one
        // starts as Other instead.
        return (type === "snv" && bedEnd - bedStart > 50) ? "other" : type;
    },

    parseRange: function(spec) {
        // parseBedRange, except that the made-up sequence of multi-region view
        // is not a place an annotation can go.
        let range = parseBedRange(spec);
        if (range && (range.chrom === "multi" || range.chrom === "virt"))
            return null;
        return range;
    },

    writeToken: function() {
        // The token every request that changes the user's annotations has to
        // carry. The server puts it in the page for a logged-in user.
        return (typeof hgTracks !== 'undefined' && hgTracks.myVariantsToken)
               ? hgTracks.myVariantsToken : "";
    },

    postBody: function() {
        // A POST body holding the write token, for a request that changes
        // something. The token goes in the body so it stays out of server logs.
        let body = new URLSearchParams();
        body.append("myVarToken", myVariants.writeToken());
        return body;
    },

    projects: function() {
        // The user's projects, each with its track name and its own custom
        // field lists. A project is a track, so this is also the track list.
        return (typeof hgTracks !== 'undefined' && hgTracks.myVariantsProjects)
               ? hgTracks.myVariantsProjects : [];
    },

    projectForTrack: function(trackName) {
        // The project drawn as trackName, or null when trackName is not one of
        // the user's own projects (a shared track is not).
        return myVariants.projects().find(function(proj) {
            return proj.track === trackName;
        }) || null;
    },

    projectById: function(id) {
        // The project with this id, or null. Projects are identified by id
        // everywhere: two of them may share a label, and a label can change.
        return myVariants.projects().find(function(proj) {
            return String(proj.id) === String(id);
        }) || null;
    },

    defaultProjectLabel: function() {
        // The label a first project gets. The server sends it so the name is
        // defined in one place.
        return (typeof hgTracks !== 'undefined' && hgTracks.myVariantsDefaultLabel)
               ? hgTracks.myVariantsDefaultLabel : "My Annotations";
    },

    currentProjectId: function() {
        // Which project a save defaults to: the one last saved into, else the
        // one the server nominated. Empty string when the user has none yet.
        if (typeof hgTracks === 'undefined')
            return "";
        let id = hgTracks.myVariantsLastProject || hgTracks.myVariantsDefaultProject || "";
        return myVariants.projectById(id) ? String(id) : "";
    },

    positionString: function(chrom, bedStart, bedEnd) {
        // Browser-style position string for a BED range, so the start reads one
        // higher than the stored coordinate. Plain digits, no group separators:
        // this string goes back into the position box, and parseBedRange only
        // knows the comma that a US locale would have used.
        let startNum = parseInt(bedStart, 10);
        let endNum = parseInt(bedEnd, 10);
        let startText = isNaN(startNum) ? bedStart : String(startNum + 1);
        let endText = isNaN(endNum) ? bedEnd : String(endNum);
        return chrom + ":" + startText + "-" + endText;
    },


    // The form's Track dropdown, stashed the way formEle is: it has to be
    // reachable while the form is still detached from the document.
    trackSelectEle: null,

    selectedProjectId: function() {
        // The id of the track the next save goes into. Empty string when the
        // user has no tracks yet, which is the first save creating one.
        let sel = myVariants.trackSelectEle;
        if (sel)
            return sel.value;
        return myVariants.currentProjectId();
    },

    selectedProject: function() {
        // The project the next save goes into, or null when it goes into a
        // track that does not exist yet (which has no fields yet).
        return myVariants.projectById(myVariants.selectedProjectId());
    },

    fillTrackSelect: function(wantedId, keepAdded) {
        // Clear the Track dropdown and put back one option per track, picking
        // wantedId, or the first track when that one is gone. A user with no
        // tracks gets one option naming the track their first save creates.
        // keepAdded keeps the custom field rows the user added.
        let sel = myVariants.trackSelectEle;
        if (!sel)
            return;
        while (sel.firstChild)
            sel.removeChild(sel.firstChild);
        let projects = myVariants.projects();
        if (projects.length === 0) {
            let opt = document.createElement("option");
            opt.value = "";
            opt.textContent = myVariants.defaultProjectLabel();
            sel.appendChild(opt);
        } else {
            projects.forEach(function(proj) {
                let opt = document.createElement("option");
                opt.value = String(proj.id);
                opt.textContent = proj.label;
                sel.appendChild(opt);
            });
        }
        sel.value = (wantedId === undefined || wantedId === null) ? "" : String(wantedId);
        if (sel.selectedIndex < 0)
            sel.selectedIndex = 0;
        // Custom fields are columns on one project's table, so the rows are
        // those of whichever track is now picked.
        if (myVariants.refreshCustomFields)
            myVariants.refreshCustomFields(keepAdded);
    },

    refreshTrackSelect: function() {
        // Rebuild the dropdown after the track list changed, keeping the pick
        // and anything typed into the form.
        let sel = myVariants.trackSelectEle;
        if (sel)
            myVariants.fillTrackSelect(sel.value, true);
    },

    resetTrackSelect: function() {
        // Point the dropdown back at the track last saved into, so repeat adds
        // stay put.
        myVariants.fillTrackSelect(myVariants.currentProjectId());
    },

    noteNewTrack: function(id) {
        // A track just created is where the next save goes, which is what the
        // server recorded when it made it.
        if (typeof hgTracks !== 'undefined')
            hgTracks.myVariantsLastProject = String(id);
        myVariants.fillTrackSelect(String(id), true);
    },

    fieldNameProblem: function(name) {
        // Return the reason a custom field name is unusable, or null when it is
        // fine. Wording is aimed at someone naming a column, not a programmer.
        if (/\s/.test(name))
            return "Field names cannot contain spaces. Try " +
                   name.trim().replace(/\s+/g, "_") + " instead.";
        // A letter first also keeps out the _hidden_ prefix of hidden fields.
        if (!/^[a-zA-Z]/.test(name))
            return "Field names have to start with a letter.";
        if (!/^[a-zA-Z][a-zA-Z0-9_]*$/.test(name))
            return "Field names can only hold letters, numbers and underscores.";
        // Hiding a field renames it _hidden_<name>, which has to fit MySQL's 64.
        // Mirrors MYVARIANTS_FIELD_NAME_MAX in myVariantsTrack.c.
        if (name.length > 56)
            return "Field names can be at most 56 characters long.";
        // Column names ignore case, so ID clashes with id.
        let lower = name.toLowerCase();
        if (myVariants.reservedFieldNames.some(function(r) { return r.toLowerCase() === lower; }))
            return "'" + name + "' is already the name of a built-in field.";
        // A name the user typed is in this list too, so a clash is a second match.
        let count = 0;
        let other = null;
        document.querySelectorAll("#customFieldsList .customFieldName")
            .forEach(function(inp) {
                let val = inp.value.trim();
                if (val.toLowerCase() !== lower)
                    return;
                count++;
                if (val !== name || other === null)
                    other = val;
            });
        if (count > 1)
            return "You already have a field called '" + other + "'.";
        let proj = myVariants.selectedProject();
        let hidden = proj && proj.hiddenFields ? proj.hiddenFields : [];
        let hiddenMatch = hidden.find(function(h) { return h.toLowerCase() === lower; });
        if (hiddenMatch)
            return "You have a hidden field called '" + hiddenMatch +
                   "'. Restore it below instead.";
        return null;
    },

    validateFieldName: function(nameInput) {
        // Show the problem next to the field being typed in. An alert() gives no
        // way to see the name and the rule at the same time.
        let msg = nameInput.closest(".customFieldRow")
                           .querySelector(".customFieldError");
        let name = nameInput.value.trim();
        let problem = name ? myVariants.fieldNameProblem(name) : null;
        if (msg) {
            msg.textContent = problem ? problem : "";
            msg.style.display = problem ? "" : "none";
        }
        nameInput.style.borderColor = problem ? "#a00" : "";
        return problem === null;
    },

    createBedForm: function(dialogEle) {
        // Shared top fields (visible in all manual modes)
        const commonTopFields = [
            { label: "Label", id: "name", type: "text", placeholder: "optional",
              info: "Shown next to the item in the browser" },
            { label: "Color", id: "color", type: "text" },
        ];
        // SNV-only field (between commonTop and alt/sequence)
        const snvOnlyFields = [
            { label: "Ref", id: "ref", type: "text", placeholder: "e.g. G (optional)" },
        ];
        // Alt/Sequence field: shown for SNV (label="Alt") and CNV (label="Sequence")
        const altField = { label: "Alt", id: "alt", type: "text",
            placeholder: "e.g. A (optional)" };
        // Position fields: shown always for Transcript; collapsible for SNV/CNV
        const positionFields = [
            { label: "Position", id: "positionRange", type: "text",
              placeholder: "chr1:1000-2000, BRCA1, or NM_007294.4:c.5266dupC",
              info: "Where this annotation goes. A position like chr1:1000-2000 "
                  + "or a single base like chr1:1000 is used as typed; a gene "
                  + "symbol or an HGVS term is looked up and filled in for you" },
            { label: "Score", id: "score", type: "number",
              placeholder: "0 to 1000",
              info: "Used when the track shades items by score: a higher score draws darker" },
            { label: "Strand", id: "strand", type: "select",
              options: [[".", "none"], ["+", "+ (forward)"], ["-", "- (reverse)"]] },
        ];
        // Transcript-only CDS fields (displayed as CDS Start/End; stored as thickStart/thickEnd)
        const cdsFields = [
            { label: "CDS start", id: "thickStart", type: "number",
              info: "Position of the first base of the coding region. Leave CDS start "
                  + "and CDS end blank for a transcript with no coding region." },
            { label: "CDS end", id: "thickEnd", type: "number",
              info: "Position of the last base of the coding region. Leave CDS start "
                  + "and CDS end blank for a transcript with no coding region." },
        ];
        // Shared bottom fields
        const commonBottomFields = [
            { label: "Mouseover", id: "mouseover", type: "text", placeholder: "optional",
              info: "Shown when the mouse is over the item. When empty, the label and "
                  + "alleles are shown" },
            { label: "Description", id: "description", type: "textarea",
              placeholder: "optional",
              info: "Notes, shown on the item's details page" },
        ];
        // The annotation types, each with its label and subtypes, as the server
        // lists them in myVariantsItemTypes and myVariantsSubTypes.
        const itemTypes = hgTracks.myVariantsTypes || [];
        let typeInfo = function(value) {
            return itemTypes.find(function(t) { return t.value === value; }) ||
                   {value: value, label: value, subTypes: []};
        };

        const form = document.createElement("form");
        form.className = "myVariants-form";
        form.action = "hgTracks";
        form.method = "post";
        form.id = "myVariants-form";
        // Stash it now, before any field is built: the field lookups below run
        // while the form is still detached from the document.
        myVariants.formEle = form;

        let resizeDialog = function() {
            // One long form, so use most of the screen.
            var dialog = $("#myVariantsDialog");
            dialog.dialog("option", "width", window.innerWidth * 0.85);
            dialog.dialog("option", "height", window.innerHeight * 0.85);
            dialog.dialog("option", "position", { my: "top+30", at: "top", of: window });
        };

        // Read the position box and put the range into the hidden chrom, start
        // and end fields the server and the block editor read. Returns the
        // parsed range, or null when the box does not hold a position.
        let syncPositionFields = function() {
            let posInput = form.querySelector("#positionRange");
            if (!posInput) return null;
            let range = myVariants.parseRange(posInput.value);
            posInput.style.borderColor = range ? "" : "#a00";
            // Scope to the form: the hgTracks ideogram image also has id="chrom".
            let chrom = form.querySelector("#chrom");
            let start = form.querySelector("#start");
            let end = form.querySelector("#end");
            if (range && chrom && start && end) {
                // CDS boxes that still cover the old position follow the new one;
                // a CDS the user typed stays.
                let thickStart = form.querySelector("#thickStart");
                let thickEnd = form.querySelector("#thickEnd");
                if (thickStart && thickEnd &&
                        thickStart.value === String(Number(start.value) + 1) &&
                        thickEnd.value === String(end.value)) {
                    thickStart.value = range.start + 1;
                    thickEnd.value = range.end;
                }
                chrom.value = range.chrom;
                start.value = range.start;
                end.value = range.end;
            }
            return range;
        };

        // Says where the position in the box came from. Set through this rather
        // than by element, so it also runs while the form is being built.
        let setPositionSource = function(text) {
            myVariants.setPositionSourceNote(text);
        };

        // Write a BED range into the position box, then push it back out to the
        // hidden fields so every copy of the range agrees.
        let setPositionFields = function(chrom, bedStart, bedEnd) {
            let posInput = form.querySelector("#positionRange");
            if (posInput)
                posInput.value = myVariants.positionString(chrom, bedStart, bedEnd);
            syncPositionFields();
        };

        // Switch the form to one annotation type and remember the choice so the
        // next dialog open restarts in the same place.
        let applyMode = function(mode) {
            const isTranscript = mode === "transcript";
            const isSnv = mode === "snv";
            const isCnv = mode === "cnv";
            const isPrimer = mode === "primer";

            typeRadioBar.querySelectorAll("input[type=radio]").forEach(function(r) {
                r.checked = r.value === mode;
            });

            refWrapper.style.display = isSnv ? "" : "none";
            altWrapper.style.display = (isSnv || isCnv) ? "" : "none";
            // A small variant or a CNV has no strand of its own.
            posWraps[2].style.display = (isSnv || isCnv) ? "none" : "";
            if (isSnv || isCnv)
                posWraps[2].querySelector("select").value = ".";
            altLabel.textContent = isCnv ? "Sequence" : "Alt";

            // The subtype menu holds the picked type's subtypes, keeping the
            // current choice when the new type has it too.
            let info = typeInfo(mode);
            let keep = subTypeSelect.value;
            subTypeSelect.textContent = "";
            info.subTypes.forEach(function(t) {
                let opt = document.createElement("option");
                opt.value = t;
                opt.textContent = t;
                subTypeSelect.appendChild(opt);
            });
            if (info.subTypes.indexOf(keep) >= 0) { subTypeSelect.value = keep; }
            subTypeLabel.textContent = info.subTypeLabel || "";
            Object.keys(subTypeIcons).forEach(function(type) {
                subTypeIcons[type].style.display = type === mode ? "" : "none";
            });
            subTypeWrapper.style.display = info.subTypes.length > 0 ? "" : "none";

            // A primer pair uses the block editor for its primer sites, without
            // exon frames.
            const isPrimerPair = isPrimer && subTypeSelect.value === "pair";
            blocksContainer.classList.toggle("mvNoFrames", !isTranscript);
            blocksLabel.textContent = isPrimerPair ? "Primer sites (optional)" : "Blocks (optional)";
            blocksHint.textContent = isPrimerPair ?
                "One block for each primer: the forward primer at the start of the position " +
                "range, the reverse primer at its end. The position is the whole PCR product. " +
                "First offset must be 0; last block must reach the end of the range." :
                "Offsets are relative to the start of the position range. " +
                "First offset must be 0; last block must reach the end of the " +
                "range. Leave empty for a single full-span block.";

            if (isTranscript) {
                advancedDiv.style.display = "none";
                cdsBlocksDiv.style.display = "none";
                posWraps.forEach(function(w) { w.style.display = ""; });
                cdsWraps.forEach(function(w) { w.style.display = ""; });
                blocksSection.style.display = "";
                moreSection.appendChild(posWraps[1]);
                const order = [
                    typeRadioBar,
                    trackWrap, newTrackRow, trackDivider,
                    posWraps[0], assemblyWrap,
                    nameWrap, colorWrap,
                    cdsWraps[0], cdsWraps[1],
                    posWraps[2],
                    mouseoverWrap, descriptionWrap,
                    blocksSection,
                    advancedDiv, cdsBlocksDiv,
                    refWrapper, subTypeWrapper, altWrapper,
                    moreSection,
                    customFieldsSection
                ];
                order.forEach(function(el) { manualInpDiv.appendChild(el); });
            } else {
                // Pack wrappers back into their containers.  Position leads;
                // score and strand follow the alleles.
                advancedDiv.appendChild(posWraps[0]);
                moreSection.appendChild(posWraps[1]);
                cdsWraps.forEach(function(w) { cdsBlocksDiv.appendChild(w); });
                cdsBlocksDiv.appendChild(blocksSection);
                advancedDiv.style.display = "";
                cdsBlocksDiv.style.display = "none";
                const order = [
                    typeRadioBar,
                    trackWrap, newTrackRow, trackDivider,
                    advancedDiv, assemblyWrap,
                    nameWrap, colorWrap,
                    refWrapper, subTypeWrapper, altWrapper,
                    posWraps[2],
                    cdsBlocksDiv,
                    mouseoverWrap, descriptionWrap,
                    moreSection,
                    customFieldsSection
                ];
                // A primer pair keeps the blocks, without the coding range.
                if (isPrimerPair) {
                    blocksSection.style.display = "";
                    order.splice(order.indexOf(cdsBlocksDiv), 0, blocksSection);
                }
                order.forEach(function(el) { manualInpDiv.appendChild(el); });
            }

            resizeDialog();
        };

        let currentType = function() {
            let checked = typeRadioBar.querySelector("input[type=radio]:checked");
            return checked ? checked.value : "snv";
        };

        // The term the position box held before a lookup replaced it with the
        // position that term resolved to, so the note beside the box can say
        // where the position came from.
        let lookedUpTerm = "";
        // What to do once a lookup has filled the form, when something was
        // waiting on it. A save that hits a term instead of a position sets this.
        let lookupDone = null;
        // Counts lookups, so the answer to an older one that comes back late
        // cannot fill the form after a newer one.
        let lookupSeq = 0;
        // The type a lookup switched the form to, and the type before it, so a
        // typed position can put the reader's own type back.
        let lookupType = null;
        let typeBeforeLookup = null;

        // warn() renders its message with innerHTML, so anything carrying the
        // typed term has to go through here first.
        let asText = function(s) {
            let div = document.createElement("div");
            div.textContent = s;
            return div.innerHTML;
        };

        // Fill the form in from one lookup hit. An HGVS term says what kind of
        // variant it is, so its type replaces the form's; a position or gene
        // comes back with no type and leaves the reader's choice alone.
        let applyMatch = function(res) {
            // A gene or position comes back with no type, so the type follows
            // its size.
            let newType = res.itemType ||
                myVariants.typeForSpan(currentType(), res.start, res.end);
            if (newType !== currentType()) {
                if (lookupType === null) { typeBeforeLookup = currentType(); }
                lookupType = newType;
                applyMode(newType);
            }
            if (res.itemType && res.subType) { subTypeSelect.value = res.subType; }
            setPositionFields(res.chrom, res.start, res.end);
            let thickStartEl = form.querySelector("#thickStart");
            let thickEndEl = form.querySelector("#thickEnd");
            if (thickStartEl) { thickStartEl.value = res.start + 1; }
            if (thickEndEl) { thickEndEl.value = res.end; }
            // The search owns the alleles, so assign them, empty values included.
            // Otherwise a second search shows the new position under the first
            // term's alleles.
            let setFromSearch = function(id, value) {
                let el = form.querySelector("#" + id);
                if (!el) { return; }
                el.value = value || "";
                el.dataset.lookupValue = el.value;
            };
            // Label and description are the user's once they type in them. A
            // value a lookup wrote is remembered, so the next lookup can tell it
            // from typed text and replace it.
            let setUnlessTyped = function(id, value) {
                let el = form.querySelector("#" + id);
                if (!el) { return; }
                if (el.value.trim() !== "" && el.value !== el.dataset.lookupValue) { return; }
                el.value = value || "";
                el.dataset.lookupValue = el.value;
            };
            setUnlessTyped("name", res.name);
            setUnlessTyped("description", res.description);
            setFromSearch("ref", res.ref);
            setFromSearch("alt", res.alt);
            // The box held a term a moment ago and holds the position it
            // resolved to now, so say where that position came from.
            setPositionSource(lookedUpTerm ? "From " + lookedUpTerm : "From a lookup");
            let waiting = lookupDone;
            lookupDone = null;
            if (waiting) { waiting(); }
        };

        // A term can land in several places, most often a gene symbol with more
        // than one transcript. Make the user say which one before filling the form.
        let showMatchPicker = function(term, matches) {
            // Build a fresh element each time; re-calling .dialog() on a closed
            // one sets options instead of reopening it.
            let old = document.getElementById("myVariantsMatchPicker");
            if (old) {
                if ($(old).hasClass("ui-dialog-content")) { $(old).dialog("destroy"); }
                old.remove();
            }
            let picker = document.createElement("div");
            picker.id = "myVariantsMatchPicker";
            document.body.appendChild(picker);
            let intro = document.createElement("p");
            intro.textContent = "'" + term + "' matches " + matches.length +
                " locations. Choose the one to annotate:";
            picker.appendChild(intro);
            let list = document.createElement("div");
            list.style.cssText = "max-height:320px; overflow-y:auto;";
            matches.forEach(function(match, i) {
                let row = document.createElement("div");
                row.style.cssText = "padding:5px 2px; border-bottom:1px solid #eee;";
                let radio = document.createElement("input");
                radio.type = "radio";
                radio.name = "myVariantsMatchChoice";
                radio.id = "myVariantsMatch" + i;
                radio.value = i;
                if (i === 0) { radio.checked = true; }
                let label = document.createElement("label");
                label.htmlFor = radio.id;
                label.style.marginLeft = "6px";
                let posText = myVariants.positionString(match.chrom, match.start, match.end);
                label.textContent = match.label ? match.label + "  " + posText : posText;
                row.appendChild(radio);
                row.appendChild(label);
                let sub = [];
                if (match.category) { sub.push(match.category); }
                if (match.description) { sub.push(match.description); }
                if (sub.length > 0) {
                    let subDiv = document.createElement("div");
                    subDiv.style.cssText = "margin-left:22px; font-size:12px; color:#666;";
                    subDiv.textContent = sub.join(" - ");
                    row.appendChild(subDiv);
                }
                list.appendChild(row);
            });
            picker.appendChild(list);
            $(picker).dialog({
                modal: true,
                width: 560,
                title: "Choose a location",
                buttons: {
                    Submit: function() {
                        let chosen = picker.querySelector(
                            "input[name=myVariantsMatchChoice]:checked");
                        if (!chosen) { return; }
                        $(this).dialog("close");
                        applyMatch(matches[parseInt(chosen.value, 10)]);
                    },
                    Cancel: function() {
                        lookupDone = null;
                        $(this).dialog("close");
                    }
                }
            });
        };

        // Resolve whatever is in the position box on the server and fill the form
        // in from what comes back. Only reached when the box does not already
        // hold a plain position: a gene symbol or an HGVS term needs the lookup,
        // and a position does not. onDone runs once the form is filled.
        let doLookup = function(onDone) {
            let box = document.getElementById("positionRange");
            let term = box.value.trim();
            if (!term) { return; }
            lookedUpTerm = term;
            lookupDone = onDone;
            let seq = ++lookupSeq;
            // The warn box accumulates, so a third lookup otherwise shows the two
            // earlier errors stacked over the form. Start each one clean.
            if (typeof hideWarnBox === "function") { hideWarnBox(); }
            let btn = document.getElementById("hgvsSearchButton");
            if (btn) { btn.disabled = true; }
            document.body.style.cursor = "wait";
            let url = "../cgi-bin/hgTracks?myVarResolveInput=" + encodeURIComponent(term) +
                "&db=" + getDb() + "&hgsid=" + getHgsid();
            fetch(url, {method: "GET", credentials: "same-origin"})
            .then(function(resp) { return resp.json(); })
            .then(function(res) {
                if (seq !== lookupSeq)
                    return;
                document.body.style.cursor = "";
                if (btn) { btn.disabled = false; }
                if (!res || res.error) {
                    lookupDone = null;
                    warn(asText(res && res.error ? res.error :
                                "Could not resolve '" + term + "'"));
                    // The term is still in the box; put the caret back in it so a
                    // typo in a long HGVS string can be fixed without retyping.
                    box.focus();
                    return;
                }
                // Said once per term, whichever hit is picked.
                if (res.warning) { warn(asText(res.warning)); }
                if (res.matches) {
                    showMatchPicker(term, res.matches);
                    return;
                }
                applyMatch(res);
            })
            .catch(function(err) {
                if (seq !== lookupSeq)
                    return;
                document.body.style.cursor = "";
                if (btn) { btn.disabled = false; }
                lookupDone = null;
                warn(asText("Error resolving search: " + err.message));
                box.focus();
            });
        };
        // Stash on the form so init() can wire the autocomplete select to it.
        form.doLookup = doLookup;

        let manualInpDiv = document.createElement("div");
        manualInpDiv.id = "manualInputDiv";

        // A rejected submit leaves the dialog open on the input the server
        // refused. This puts the whole form back to its just-opened state, which
        // always describes a valid annotation over the current view.
        let resetLink = document.createElement("a");
        resetLink.href = "#";
        resetLink.id = "myVariantsResetLink";
        resetLink.textContent = "[reset form]";
        resetLink.style.cssText = "margin-left:8px; font-size:12px;";
        resetLink.addEventListener("click", function(event) {
            event.preventDefault();
            // A submit error is about input that is about to be replaced. Kept out
            // of applyDefaults, which also runs on page load.
            if (typeof hideWarnBox === "function") { hideWarnBox(); }
            applyDefaults();
            // applyDefaults sets values only; applyMode is what re-lays out the rows.
            applyMode(currentType());
        });

        // Looks up a gene symbol or an HGVS term in the position box. A position
        // needs no lookup, so the button says so rather than going to the server
        // for an answer it already has.
        let lookupButton = document.createElement("button");
        lookupButton.type = "button";
        lookupButton.id = "hgvsSearchButton";
        lookupButton.textContent = "Fill in form";
        lookupButton.title = "Look up the gene symbol or HGVS term in the box and fill in " +
                             "this form from it. The browser stays where it is.";
        lookupButton.style.marginLeft = "8px";
        lookupButton.addEventListener("click", function() { doLookup(null); });

        // Sits next to the position box and says where the position came from.
        let posSourceNote = document.createElement("span");
        posSourceNote.id = "positionSourceNote";
        posSourceNote.style.cssText = "margin-left:8px; font-size:12px;";

        // Helper function to create form field (uses createInfoIcon from utils.js)
        let createField = function(field, container) {
            // mvRow puts the label in a fixed column (HGStyle.css).
            const wrapper = document.createElement("div");
            wrapper.className = field.type === "textarea" ? "mvRow mvRowTop" : "mvRow";

            const label = document.createElement("label");
            label.htmlFor = field.id;
            label.textContent = field.label;

            let input;
            if (field.type === "textarea") {
                input = document.createElement("textarea");
                input.rows = "4";
                input.cols = "60";
            } else if (field.type === "select") {
                input = document.createElement("select");
                field.options.forEach(function(opt) {
                    let option = document.createElement("option");
                    option.value = opt[0];
                    option.textContent = opt[1];
                    input.appendChild(option);
                });
            } else {
                input = document.createElement("input");
                input.type = field.type;
            }
            input.id = field.id;

            // Only fixed attributes are set here. Starting values come from
            // applyDefaults, which the reset link calls again.
            if (field.type === "number") {
                input.min = 0;
                if (field.id === "score") {
                    input.max = 1000;
                }
            }
            if (field.id === "color") {
                input.style.width = "70px";
            }
            // These are varchar(255) columns; the server refuses anything longer.
            // An allele is not cut short here, which would change it without a
            // word; the server says it is too long instead.
            if (["name", "mouseover"].indexOf(field.id) >= 0) {
                input.maxLength = 255;
            }
            if (field.id === "positionRange") {
                // Wide enough for an HGVS term, which is the longest thing it takes.
                input.style.width = "340px";
            }
            if (field.placeholder) {
                input.placeholder = field.placeholder;
            }

            wrapper.appendChild(label);
            wrapper.appendChild(input);
            if (field.info) {
                wrapper.appendChild(createInfoIcon(field.info));
            }
            if (field.id === "positionRange") {
                wrapper.appendChild(lookupButton);
                wrapper.appendChild(posSourceNote);
                // Enter looks the box up rather than submitting the form, unless
                // the autocomplete menu is open and handling Enter itself.
                input.addEventListener("keydown", function(event) {
                    if (event.key === "Enter") {
                        event.preventDefault();
                        if ($(".ui-autocomplete:visible").length === 0)
                            doLookup(null);
                    }
                });
            }
            container.appendChild(wrapper);

            return input;
        };

        // Type radio bar: Transcript | Variant -> Short | CNV. Inserted at the very
        // top of manualInpDiv (before the existing position summary).
        let typeRadioBar = document.createElement("div");
        typeRadioBar.id = "typeRadioBar";
        typeRadioBar.style.cssText = "margin-bottom:12px; padding:8px 10px; background:#f7f7f7; border:1px solid #ddd;";
        let typeBarTitle = document.createElement("div");
        typeBarTitle.style.cssText = "font-weight:bold; font-size:12px; color:#555; margin-bottom:4px;";
        typeBarTitle.textContent = "Annotation type";
        typeRadioBar.appendChild(typeBarTitle);
        let typeBarRow = document.createElement("div");
        itemTypes.forEach(function(t, ix) {
            let label = document.createElement("label");
            label.style.marginRight = "20px";
            let radio = document.createElement("input");
            radio.type = "radio";
            radio.name = "myVariantsType";
            radio.value = t.value;
            radio.checked = ix === 0;
            label.appendChild(radio);
            label.appendChild(document.createTextNode(" " + t.label));
            typeBarRow.appendChild(label);
        });
        typeRadioBar.appendChild(typeBarRow);
        manualInpDiv.insertBefore(typeRadioBar, manualInpDiv.firstChild);

        // Only a type the user picks is remembered for the next open, not one a
        // lookup or a right-click copy chose.
        let onTypeRadioChange = function() {
            applyMode(currentType());
            try { localStorage.setItem("myVariantsLastMode", currentType()); } catch (e) { /* storage blocked */ }
        };
        // The form is not yet in the document, so query the local subtree.
        typeRadioBar.querySelectorAll("input[type=radio]").forEach(function(r) {
            r.addEventListener("change", onTypeRadioChange);
        });

        // Which track the annotation goes into. The dropdown holds the user's
        // tracks and starts on the one they saved into last; the + button makes
        // a new one.
        let trackWrap = document.createElement("div");
        trackWrap.id = "trackWrapper";
        trackWrap.className = "mvRow";
        let trackLabel = document.createElement("label");
        trackLabel.htmlFor = "myVarTrackSelect";
        trackLabel.textContent = "Track";
        let trackSelect = document.createElement("select");
        trackSelect.id = "myVarTrackSelect";
        trackSelect.style.maxWidth = "260px";
        myVariants.trackSelectEle = trackSelect;
        trackSelect.addEventListener("change", function() {
            // The custom field rows belong to the track that is picked. A value
            // already typed is left alone: it is the user's even when the track
            // has no column for it yet, and the save adds the column.
            if (myVariants.refreshCustomFields)
                myVariants.refreshCustomFields(true);
        });
        let newTrackButton = document.createElement("button");
        newTrackButton.type = "button";
        newTrackButton.id = "myVarNewTrackButton";
        newTrackButton.textContent = "+ New track";
        newTrackButton.title = "Make a new track to save this annotation in";
        newTrackButton.style.cssText = "margin-left:6px; padding:1px 8px; cursor:pointer;";
        trackWrap.appendChild(trackLabel);
        trackWrap.appendChild(trackSelect);
        trackWrap.appendChild(newTrackButton);
        trackWrap.appendChild(createInfoIcon("The track this annotation is saved into. " +
            "Each track is drawn on its own, so you can show one and hide another."));

        // The + button opens this row rather than a prompt(), so the name can be
        // read back and corrected with the rest of the form still in view.
        let newTrackRow = document.createElement("div");
        newTrackRow.id = "myVarNewTrackRow";
        newTrackRow.style.cssText = "display:none; margin:0 0 8px 140px;";
        let newTrackInput = document.createElement("input");
        newTrackInput.type = "text";
        newTrackInput.id = "myVarNewTrackName";
        newTrackInput.maxLength = 255;
        newTrackInput.placeholder = "New track name";
        newTrackInput.style.cssText = "width:200px; margin-right:6px;";
        newTrackRow.appendChild(newTrackInput);
        let newTrackProblem = document.createElement("div");
        newTrackProblem.style.cssText = "display:none; color:#a00; font-size:12px; margin-top:4px;";

        let hideNewTrackRow = function() {
            newTrackRow.style.display = "none";
            newTrackInput.value = "";
            newTrackProblem.textContent = "";
            newTrackProblem.style.display = "none";
        };

        let createTrack = function() {
            let name = newTrackInput.value.trim();
            if (name === "") {
                newTrackProblem.textContent = "Type a name for the new track.";
                newTrackProblem.style.display = "";
                newTrackInput.focus();
                return;
            }
            myVariants.projectApiCall("createProject", {myVarLabel: name}, function(data) {
                // FALSE means the user already had a track with this name, so
                // nothing was made and there is nothing to pick.
                if (!data.created) {
                    newTrackProblem.textContent = "You already have a track called " +
                                                  name + ".";
                    newTrackProblem.style.display = "";
                    newTrackInput.focus();
                    return;
                }
                hideNewTrackRow();
                myVariants.noteNewTrack(data.id);
            });
        };

        let createTrackButton = document.createElement("button");
        createTrackButton.type = "button";
        createTrackButton.textContent = "Create";
        createTrackButton.style.marginRight = "6px";
        createTrackButton.addEventListener("click", createTrack);
        newTrackRow.appendChild(createTrackButton);

        let cancelTrackButton = document.createElement("button");
        cancelTrackButton.type = "button";
        cancelTrackButton.textContent = "Cancel";
        cancelTrackButton.addEventListener("click", hideNewTrackRow);
        newTrackRow.appendChild(cancelTrackButton);
        newTrackRow.appendChild(newTrackProblem);

        newTrackInput.addEventListener("keydown", function(event) {
            if (event.key === "Enter") {
                event.preventDefault();
                createTrack();
            }
        });
        newTrackButton.addEventListener("click", function() {
            hideNewTrackRow();
            newTrackRow.style.display = "";
            newTrackInput.focus();
        });

        // Sets the track apart from the annotation's own fields, the way the
        // custom field section is set apart from the ones above it.
        let trackDivider = document.createElement("div");
        trackDivider.id = "trackDivider";
        trackDivider.style.cssText = "margin:4px 0 12px; border-top:1px solid #ddd;";

        manualInpDiv.appendChild(trackWrap);
        manualInpDiv.appendChild(newTrackRow);
        manualInpDiv.appendChild(trackDivider);

        let colorInput = null;
        // Set once the Spectrum picker is mounted below. Before that the input
        // carries the color on its own and spectrum() would throw.
        let spectrumReady = false;
        let nameWrap, colorWrap;
        commonTopFields.forEach(function(field) {
            let input = createField(field, manualInpDiv);
            if (field.id === "color") { colorInput = input; colorWrap = input.parentNode; }
            else if (field.id === "name") { nameWrap = input.parentNode; }
        });

        // SNV-only ref input
        let refWrapper = document.createElement("div");
        refWrapper.id = "refWrapper";
        createField(snvOnlyFields[0], refWrapper);
        manualInpDiv.appendChild(refWrapper);

        // Subtype menu, for the types that have subtypes.  applyMode fills it
        // in with the picked type's.
        let subTypeWrapper = document.createElement("div");
        subTypeWrapper.id = "subTypeWrapper";
        subTypeWrapper.className = "mvRow";
        let subTypeLabel = document.createElement("label");
        subTypeLabel.htmlFor = "subType";
        let subTypeSelect = document.createElement("select");
        subTypeSelect.id = "subType";
        subTypeWrapper.appendChild(subTypeLabel);
        subTypeWrapper.appendChild(subTypeSelect);
        // One info icon per type; applyMode shows the picked type's.
        const subTypeHelp = {
            cnv: "CNV terms follow gnomAD.",
            regulatory: "The kind of cis-regulatory element: a promoter, an enhancer, " +
                "a transcription factor binding site, or a boundary element such as " +
                "an insulator.",
            primer: "A pair is one annotation covering the PCR product, with a block " +
                "at each primer site.  Forward, reverse and probe are a single oligo.  " +
                "Put the primer sequences in the Description."
        };
        let subTypeIcons = {};
        Object.keys(subTypeHelp).forEach(function(type) {
            subTypeIcons[type] = createInfoIcon(subTypeHelp[type]);
            subTypeWrapper.appendChild(subTypeIcons[type]);
        });
        manualInpDiv.appendChild(subTypeWrapper);
        // A primer pair has blocks and the other primers do not.
        subTypeSelect.addEventListener("change", function() { applyMode(currentType()); });

        // Alt / Sequence input (shared between SNV and CNV; label switches in applyMode)
        let altWrapper = document.createElement("div");
        altWrapper.id = "altWrapper";
        altWrapper.className = "mvRow";
        let altLabel = document.createElement("label");
        altLabel.htmlFor = "alt";
        altLabel.id = "altLabel";
        altLabel.textContent = "Alt";
        let altInput = document.createElement("input");
        altInput.type = "text";
        altInput.id = "alt";
        altInput.placeholder = altField.placeholder;
        altWrapper.appendChild(altLabel);
        altWrapper.appendChild(altInput);
        manualInpDiv.appendChild(altWrapper);

        let advancedDiv = document.createElement("div");
        advancedDiv.id = "advancedFieldsDiv";
        let posWraps = positionFields.map(function(field) {
            return createField(field, advancedDiv).parentNode;
        });
        manualInpDiv.appendChild(advancedDiv);

        // An annotation belongs to one assembly, so say which.
        let assemblyWrap = document.createElement("div");
        assemblyWrap.className = "mvRow";
        let assemblyLabel = document.createElement("label");
        assemblyLabel.textContent = "Assembly";
        let assemblyText = document.createElement("span");
        let assemblyName = getDb().replace(/^hub_[0-9]+_/, "");
        assemblyText.textContent = hgTracks.organism ? hgTracks.organism + " " + assemblyName
                                                     : assemblyName;
        assemblyWrap.appendChild(assemblyLabel);
        assemblyWrap.appendChild(assemblyText);
        manualInpDiv.appendChild(assemblyWrap);

        // Score only matters to a track that shades items by score, so it is out
        // of the way until asked for.
        let moreSection = document.createElement("details");
        moreSection.id = "myVarAdvanced";
        moreSection.style.cssText = "margin-top:8px;";
        let moreSummary = document.createElement("summary");
        moreSummary.textContent = "Advanced";
        moreSummary.style.cssText = "cursor:pointer; margin-bottom:6px;";
        moreSection.appendChild(moreSummary);
        moreSection.appendChild(posWraps[1]);
        manualInpDiv.appendChild(moreSection);

        // The range travels to the server, and to the block editor, as BED
        // chrom, start and end. The position box is what the user types in;
        // these carry what it parsed to.
        ["chrom", "start", "end"].forEach(function(id) {
            let hidden = document.createElement("input");
            hidden.type = "hidden";
            hidden.id = id;
            manualInpDiv.appendChild(hidden);
        });

        let cdsBlocksDiv = document.createElement("div");
        cdsBlocksDiv.id = "cdsBlocksDiv";
        cdsBlocksDiv.style.display = "none";
        let cdsWraps = cdsFields.map(function(field) {
            return createField(field, cdsBlocksDiv).parentNode;
        });

        let blocksSection = document.createElement("div");
        blocksSection.id = "blocksSection";
        blocksSection.style.cssText = "margin-top:12px; padding-top:10px; border-top:1px solid #ddd;";
        let blocksLabel = document.createElement("div");
        blocksLabel.style.cssText = "font-weight:bold; margin-bottom:8px; font-size:13px;";
        blocksLabel.textContent = "Blocks (optional)";
        blocksSection.appendChild(blocksLabel);
        let blocksHint = document.createElement("div");
        blocksHint.style.cssText = "font-size:12px; color:#666; margin-bottom:6px;";
        blocksHint.textContent = "Offsets are relative to the start of the position range. " +
                                 "First offset must be 0; last block must reach the end of the " +
                                 "range. Leave empty for a single full-span block.";
        blocksSection.appendChild(blocksHint);
        let blocksContainer = document.createElement("div");
        blocksContainer.id = "blocksContainer";
        blocksSection.appendChild(blocksContainer);
        let hCount = document.createElement("input"); hCount.type = "hidden"; hCount.id = "blockCount";
        let hSizes = document.createElement("input"); hSizes.type = "hidden"; hSizes.id = "blockSizes";
        let hStarts = document.createElement("input"); hStarts.type = "hidden"; hStarts.id = "chromStarts";
        let hFrames = document.createElement("input"); hFrames.type = "hidden"; hFrames.id = "exonFrames";
        blocksSection.appendChild(hCount);
        blocksSection.appendChild(hSizes);
        blocksSection.appendChild(hStarts);
        blocksSection.appendChild(hFrames);
        cdsBlocksDiv.appendChild(blocksSection);
        manualInpDiv.appendChild(cdsBlocksDiv);

        let mouseoverWrap, descriptionWrap;
        commonBottomFields.forEach(function(field) {
            let input = createField(field, manualInpDiv);
            if (field.id === "mouseover") mouseoverWrap = input.parentNode;
            else if (field.id === "description") descriptionWrap = input.parentNode;
        });

        let customFieldsSection = document.createElement("div");
        customFieldsSection.id = "customFieldsSection";
        customFieldsSection.style.cssText = "margin-top:12px; padding-top:10px; border-top:1px solid #ddd;";

        let customFieldsLabel = document.createElement("div");
        customFieldsLabel.style.cssText = "font-weight:bold; margin-bottom:8px; font-size:13px;";
        customFieldsLabel.textContent = "Custom Fields";
        customFieldsSection.appendChild(customFieldsLabel);

        let customFieldsList = document.createElement("div");
        customFieldsList.id = "customFieldsList";
        customFieldsSection.appendChild(customFieldsList);

        let validateFieldName = myVariants.validateFieldName;

        let addCustomFieldRow = function(existingName, noFocus) {
            // existingName: if provided, this is a pre-populated existing field (read-only name)
            // noFocus: a row put back rather than added by the user takes no focus
            let row = document.createElement("div");
            row.className = "customFieldRow";
            row.style.cssText = "margin-bottom:6px;";
            if (existingName)
                row.dataset.existing = "true";
            // The controls sit on one line; the error message goes under them.
            let line = document.createElement("div");
            line.style.cssText = "display:flex; align-items:center; gap:6px;";
            row.appendChild(line);

            let nameInput = document.createElement("input");
            nameInput.type = "text";
            nameInput.className = "customFieldName";
            nameInput.placeholder = "Field name (no spaces)";
            nameInput.style.cssText = "width:120px;";

            if (existingName) {
                nameInput.value = existingName;
                nameInput.readOnly = true;
                nameInput.style.cssText = "width:120px; background:#e8e8e8; color:#555;";
            } else {
                nameInput.addEventListener("input", function() {
                    validateFieldName(nameInput);
                });
                nameInput.addEventListener("blur", function() {
                    validateFieldName(nameInput);
                });
            }

            let valueInput = document.createElement("input");
            valueInput.type = "text";
            valueInput.className = "customFieldValue";
            valueInput.placeholder = "Value (optional)";
            valueInput.maxLength = 255;
            valueInput.style.cssText = "width:180px;";

            line.appendChild(nameInput);
            line.appendChild(valueInput);

            let errMsg = document.createElement("div");
            errMsg.className = "customFieldError";
            errMsg.style.cssText = "display:none; color:#a00; font-size:12px; margin-top:2px;";
            row.appendChild(errMsg);

            if (existingName) {
                // Hide button for existing fields (soft-delete via _hidden_ prefix)
                let hideBtn = document.createElement("button");
                hideBtn.type = "button";
                hideBtn.textContent = "Hide";
                hideBtn.title = "Hide this custom field (data preserved, can be restored later)";
                hideBtn.style.cssText = "border:1px solid #ccc; background:#f5f5f5; color:#888; font-size:11px; cursor:pointer; padding:1px 6px; border-radius:3px;";
                hideBtn.addEventListener("click", function() {
                    if (hideBtn.disabled)
                        return;
                    if (!confirm("Hide the '" + existingName + "' field? Data will be preserved but the field will no longer appear."))
                        return;
                    // A second click while this one is out would send the hide twice.
                    hideBtn.disabled = true;
                    // Send ALTER TABLE CHANGE COLUMN request to rename with
                    // _hidden_ prefix.  The field is a column on one project's
                    // table, so the request has to say which project.
                    let hideProj = myVariants.selectedProject();
                    let hideReq = {hideField: existingName,
                                   projectId: hideProj ? String(hideProj.id) : ""};
                    let hideUrl = "../cgi-bin/hgTracks?hgt_doJsCommand=" +
                        encodeURIComponent("myVariants myVariants " + JSON.stringify(hideReq)) +
                        "&hgt.trackImgOnly=1&hgt.ideogramToo=1&hgsid=" + getHgsid() + "&db=" + getDb();
                    fetch(hideUrl, { method: "POST", body: myVariants.postBody(),
                                     credentials: "same-origin" })
                    .then(function(resp) { return resp.text(); })
                    .then(function(html) {
                        // The server says a hide is done in so many words. A
                        // refused one comes back as an error page or a page
                        // with a warning.
                        if (!scrapeVariable(html, "myVarFieldHidden")) {
                            hideBtn.disabled = false;
                            let stripped = {};
                            stripJsEmbedded(html, false, stripped);
                            if (!stripped.warnMsg)
                                warn("Could not hide the field. Please try again.");
                            return;
                        }
                        // Move the field to the hidden list, so the form can offer
                        // to restore it and warns about adding it again.
                        if (hideProj) {
                            hideProj.customFields = (hideProj.customFields || []).filter(
                                function(f) { return f !== existingName; });
                            hideProj.hiddenFields = (hideProj.hiddenFields || []).concat(
                                [existingName]);
                        }
                        // The rebuild empties the other fields, so carry their values over.
                        let typed = {};
                        customFieldsList.querySelectorAll(".customFieldRow[data-existing]")
                            .forEach(function(r) {
                                typed[r.querySelector(".customFieldName").value] =
                                    r.querySelector(".customFieldValue").value;
                            });
                        myVariants.refreshCustomFields(true);
                        customFieldsList.querySelectorAll(".customFieldRow[data-existing]")
                            .forEach(function(r) {
                                let name = r.querySelector(".customFieldName").value;
                                if (name in typed)
                                    r.querySelector(".customFieldValue").value = typed[name];
                            });
                    })
                    .catch(function(err) {
                        hideBtn.disabled = false;
                        alert("Error hiding field: " + err.message);
                    });
                });
                line.appendChild(hideBtn);
            } else {
                // Remove button for newly added rows
                let removeBtn = document.createElement("button");
                removeBtn.type = "button";
                removeBtn.textContent = "\u00D7";
                removeBtn.title = "Remove this field";
                removeBtn.style.cssText = "border:none; background:none; color:#c00; font-size:18px; cursor:pointer; padding:0 4px; line-height:1;";
                removeBtn.addEventListener("click", function() {
                    row.remove();
                });
                line.appendChild(removeBtn);
            }

            customFieldsList.appendChild(row);
            if (!existingName && !noFocus)
                nameInput.focus();
        };

        let addBtn = document.createElement("button");
        addBtn.type = "button";
        addBtn.id = "addCustomFieldBtn";
        addBtn.textContent = "+ Add Custom Field";
        addBtn.style.cssText = "margin-top:4px; padding:3px 10px; font-size:12px; cursor:pointer;";
        addBtn.addEventListener("click", function(event) {
            event.preventDefault();
            addCustomFieldRow();
        });
        customFieldsSection.appendChild(addBtn);

        // Hidden fields restore UI.  Rebuilt with the field rows, since which
        // fields exist and which are hidden is a property of the project.
        let hiddenSection = document.createElement("div");
        hiddenSection.id = "hiddenFieldsSection";
        hiddenSection.style.cssText = "margin-top:8px; padding:4px 8px; background:#faf8f0; border:1px solid #e0dcc8; border-radius:3px; font-size:12px;";
        customFieldsSection.appendChild(hiddenSection);

        // Custom fields are columns on one project's table, so the rows shown
        // are those of the project currently selected.  Clear and rebuild both
        // lists rather than trying to work out what changed.
        myVariants.refreshCustomFields = function(keepAdded) {
            // Rows the user added are their work, not the track's, so with
            // keepAdded they survive a change of track; the track's own rows are
            // rebuilt either way.
            let added = [];
            if (keepAdded) {
                customFieldsList.querySelectorAll(".customFieldRow").forEach(function(row) {
                    if (row.dataset.existing) { return; }
                    added.push({name: row.querySelector(".customFieldName").value,
                                value: row.querySelector(".customFieldValue").value});
                });
            }
            while (customFieldsList.firstChild)
                customFieldsList.removeChild(customFieldsList.firstChild);
            while (hiddenSection.firstChild)
                hiddenSection.removeChild(hiddenSection.firstChild);

            let proj = myVariants.selectedProject();
            let fields = proj && proj.customFields ? proj.customFields : [];
            fields.forEach(function(fieldName) {
                addCustomFieldRow(fieldName);
            });
            added.forEach(function(f) {
                addCustomFieldRow(null, true);
                let rows = customFieldsList.querySelectorAll(".customFieldRow");
                let row = rows[rows.length - 1];
                row.querySelector(".customFieldName").value = f.name;
                row.querySelector(".customFieldValue").value = f.value;
            });

            let hiddenFields = proj && proj.hiddenFields ? proj.hiddenFields : [];
            hiddenSection.style.display = hiddenFields.length > 0 ? "" : "none";
            if (hiddenFields.length === 0)
                return;
            let hiddenLabel = document.createElement("span");
            hiddenLabel.style.cssText = "color:#888; margin-right:8px;";
            hiddenLabel.textContent = "Hidden fields:";
            hiddenSection.appendChild(hiddenLabel);
            hiddenFields.forEach(function(fieldName) {
                let chip = document.createElement("span");
                chip.style.cssText = "display:inline-block; margin:2px 4px; padding:2px 6px; background:#e8e8e8; border-radius:3px;";
                chip.textContent = fieldName + " ";
                let restoreBtn = document.createElement("a");
                restoreBtn.href = "#";
                restoreBtn.textContent = "restore";
                restoreBtn.style.cssText = "color:#36c; font-size:11px;";
                restoreBtn.addEventListener("click", function(event) {
                    event.preventDefault();
                    // Column names ignore case, so Order and order are one column.
                    let lower = fieldName.toLowerCase();
                    let clash = Array.from(customFieldsList.querySelectorAll(".customFieldName"))
                        .map(function(inp) { return inp.value.trim(); })
                        .find(function(val) { return val.toLowerCase() === lower; });
                    if (clash) {
                        let clashMsg = hiddenSection.querySelector(".hiddenFieldError");
                        if (!clashMsg) {
                            clashMsg = document.createElement("div");
                            clashMsg.className = "hiddenFieldError";
                            clashMsg.style.cssText = "color:#a00; margin-top:2px;";
                            hiddenSection.appendChild(clashMsg);
                        }
                        clashMsg.textContent = "'" + fieldName + "' can't be restored while " +
                            "there is a field called '" + clash + "'. Field names ignore " +
                            "upper and lower case.";
                        return;
                    }
                    // Add it back as a pre-populated existing field row
                    addCustomFieldRow(fieldName);
                    chip.remove();
                    let oldMsg = hiddenSection.querySelector(".hiddenFieldError");
                    if (oldMsg)
                        oldMsg.remove();
                    if (hiddenSection.querySelectorAll("span[style]").length <= 1)
                        hiddenSection.style.display = "none";
                });
                chip.appendChild(restoreBtn);
                hiddenSection.appendChild(chip);
            });
        };

        manualInpDiv.appendChild(customFieldsSection);

        // Keep the hidden range in sync as the user types
        let posInputEl = advancedDiv.querySelector("#positionRange");
        if (posInputEl) {
            posInputEl.addEventListener("input", function() {
                syncPositionFields();
                // A typed position did not come from the view or a lookup.
                setPositionSource("");
                // Text a lookup wrote describes the looked-up position. Typed
                // text stays.
                ["name", "description", "ref", "alt"].forEach(function(id) {
                    let el = form.querySelector("#" + id);
                    if (!el || el.dataset.lookupValue === undefined) { return; }
                    if (el.value === el.dataset.lookupValue) { el.value = ""; }
                    delete el.dataset.lookupValue;
                });
                // So does a type a lookup picked, unless the reader picked it since.
                if (lookupType !== null) {
                    if (currentType() === lookupType) { applyMode(typeBeforeLookup); }
                    lookupType = null;
                    typeBeforeLookup = null;
                }
            });
        }

        // The reset link sits above the form it resets.
        let resetRow = document.createElement("div");
        resetRow.style.cssText = "text-align:right;";
        resetRow.appendChild(resetLink);
        form.appendChild(resetRow);
        form.appendChild(manualInpDiv);

        // Every starting value the form has, in one place, so the reset link can
        // put them all back. Values only, and every field is reached through the
        // form element, so this also runs while the form is still detached.
        let applyDefaults = function() {
            let setField = function(id, value) {
                let el = form.querySelector("#" + id);
                if (el) { el.value = value; }
            };
            // The position starts out as whatever the browser is looking at,
            // unless that is a multi-region view, which is on no one sequence.
            if (myVariants.viewIsOneSequence()) {
                setPositionFields(hgTracks.chromName, hgTracks.winStart, hgTracks.winEnd);
                setField("thickStart", hgTracks.winStart + 1);
                setField("thickEnd", hgTracks.winEnd);
            } else {
                setField("positionRange", "");
                setField("thickStart", "");
                setField("thickEnd", "");
            }
            setField("score", 0);
            setField("strand", ".");
            setField("name", "");
            setField("ref", "");
            setField("alt", "");
            setField("mouseover", "");
            setField("description", "");
            // Forget which values a lookup wrote, or the next lookup would
            // treat leftover text as its own.
            ["name", "description", "ref", "alt"].forEach(function(id) {
                let el = form.querySelector("#" + id);
                if (el) { delete el.dataset.lookupValue; }
            });
            lookedUpTerm = "";
            lookupDone = null;
            lookupType = null;
            typeBeforeLookup = null;
            subTypeSelect.selectedIndex = 0;
            if (colorInput) {
                colorInput.value = "#000000";
                // createItem reads the color out of the picker, so the picker
                // has to be told too.
                if (spectrumReady) { $(colorInput).spectrum("set", "#000000"); }
            }
            if (form.blocksWidget) { form.blocksWidget.clear(); }
            hideNewTrackRow();
            // Also puts back the custom field rows, which are the picked
            // track's own columns.
            myVariants.resetTrackSelect();
            setPositionSource(myVariants.viewIsOneSequence() ? "From current view" :
                              "Type a position: this view spans several regions");
        };
        applyDefaults();
        // A successful save resets the form through this, so the next annotation
        // does not start with the last one's text.
        form.applyDefaults = function() {
            applyDefaults();
            applyMode(currentType());
        };

        // Add hidden field to encode form values as JSON
        const hiddenInput = document.createElement('input');
        hiddenInput.type = 'hidden';
        hiddenInput.name = 'hgt_doJsCommand';
        form.appendChild(hiddenInput);

        const trackNameInput = document.createElement('input');
        trackNameInput.type = 'hidden';
        trackNameInput.id = 'trackName';
        trackNameInput.name = 'trackName';
        trackNameInput.value = "myVariants";
        form.appendChild(trackNameInput);

        dialogEle.appendChild(form);

        // Initialize Spectrum color picker after form is added to DOM
        if (colorInput) {
            // Spectrum touches localStorage outside its own try when given a
            // key, which throws in a browser that blocks site storage.
            let storageOk = true;
            try { window.localStorage.getItem("myVariantsColors"); } catch (e) { storageOk = false; }
            $(colorInput).spectrum({
                hideAfterPaletteSelect: true,
                color: colorInput.value,
                showPalette: true,
                showInput: true,
                showSelectionPalette: true,
                showInitial: true,
                preferredFormat: "hex",
                localStorageKey: storageOk ? "myVariantsColors" : false
            });
            spectrumReady = true;
        }

        // Mount the block editor; reads Start/End from the chrom range fields.
        // Pass the container element directly: at this point the form is in
        // the dialog div but the dialog hasn't been appended to body yet, so
        // getElementById would still miss "blocksContainer".
        // Stash the widget handle on the form so createItem can call validate().
        if (typeof myVariantsBlocks !== "undefined") {
            form.blocksWidget = myVariantsBlocks.mount(blocksContainer, {
                getStart: function () {
                    return parseInt(document.getElementById("start").value, 10);
                },
                getEnd: function () {
                    return parseInt(document.getElementById("end").value, 10);
                },
                hiddenCountInput: hCount,
                hiddenSizesInput: hSizes,
                hiddenStartsInput: hStarts,
                hiddenFramesInput: hFrames
            });
        }

        // Stash applyMode on the form so init() can restore last-used mode, and
        // the position sync so createItem can re-read the box before it submits.
        form.applyMode = applyMode;
        form.syncPositionFields = syncPositionFields;
        form.setPositionFields = setPositionFields;
        // Fill in what a right-click copy brings with it beyond the position:
        // strand, coding range, blocks with their frames, subtype and alleles.
        // The type and position are set before this.
        form.applyModel = function(model) {
            let setField = function(id, value) {
                let el = form.querySelector("#" + id);
                if (el && value !== undefined && value !== null) { el.value = value; }
            };
            // Small variants and CNVs have no strand; their Strand row is hidden.
            if ((model.strand === "+" || model.strand === "-") &&
                    currentType() !== "snv" && currentType() !== "cnv")
                setField("strand", model.strand);
            let coding = model.cdsEnd > model.cdsStart;
            setField("thickStart", coding ? model.cdsStart + 1 : "");
            setField("thickEnd", coding ? model.cdsEnd : "");
            if (model.subType) {
                subTypeSelect.value = model.subType;
                applyMode(currentType());
            }
            if (model.itemType || currentType() === "snv") {
                setField("ref", model.ref);
                setField("alt", model.alt);
            }
            if (form.blocksWidget && model.sizes.length > 1) {
                form.blocksWidget.clear();
                model.sizes.forEach(function(size, i) {
                    form.blocksWidget.addRow(model.starts[i], size,
                        model.frames.length > 0 ? model.frames[i] : null);
                });
            }
        };
        return form;
    },

    init: function () {
        // show a jquery-ui dialog when a user clicks on the 'Add Annotation' button
        let dialog = document.getElementById('myVariantsDialog');
        if (!dialog) {
            dialog = document.createElement("div");
            dialog.id = "myVariantsDialog";
            dialog.style = "display: none";

            // Move the collapsed explainer hgTracks emits (htdocs/inc/myVariantsHelp.html)
            // to the top of the dialog, above the form and above the log in prompt.
            let intro = document.getElementById("myVariantsHelpDiv");
            // Show or hide the rest of the explainer text.
            let showFullHelp = function() {};
            if (intro) {
                intro.style.display = "";
                dialog.appendChild(intro);
                let helpMore = intro.querySelector("#myAnnotationsHelpMore");
                let helpText = intro.querySelector("#myAnnotationsHelp");
                let helpLess = intro.querySelector("#myAnnotationsHelpLess");
                if (helpMore && helpText && helpLess) {
                    showFullHelp = function(show) {
                        helpMore.style.display = show ? "none" : "";
                        helpText.style.display = show ? "" : "none";
                    };
                    helpMore.addEventListener("click", function() { showFullHelp(true); });
                    helpLess.addEventListener("click", function() { showFullHelp(false); });
                }
            }

            // An array, not an object: only this form can give the save button
            // the id that setSubmitEnabled turns off while a save is in flight.
            dialogButtons = [];
            // Call the function to build the form, but only if logged in already
            if (!userIsLoggedIn) {
                // Without a form there is nothing else to read, so show the full explainer.
                showFullHelp(true);
                let msg = document.createElement("div");
                msg.id = "logInMessage";
                msg.textContent = "Please log in to use this feature.";
                msg.style.marginBottom = "8px";
                // Put it above the explainer so it is the first thing read.
                dialog.insertBefore(msg, dialog.firstChild);
                let href = (typeof myVariantsLoginUrl !== "undefined" && myVariantsLoginUrl)
                           ? myVariantsLoginUrl : "./hgSession";
                dialogButtons.push({
                    text: "Cancel",
                    click: function() { $(this).dialog("close"); }
                });
                dialogButtons.push({
                    text: "Log in",
                    click: function() { window.location.href = href; }
                });
            } else {
                // Someone with no tracks yet is new to this, so show the full
                // explainer. Anyone else has read it, so it shrinks to a link.
                if (myVariants.projects().length === 0) {
                    showFullHelp(true);
                } else if (intro) {
                    let aboutLink = intro.querySelector("#myAnnotationsAboutLink");
                    let introText = intro.querySelector("#myAnnotationsIntroText");
                    if (aboutLink && introText) {
                        introText.style.display = "none";
                        aboutLink.style.display = "";
                        aboutLink.addEventListener("click", function() {
                            aboutLink.style.display = "none";
                            introText.style.display = "";
                            showFullHelp(true);
                        });
                    }
                }
                let form = this.createBedForm(dialog);

                document.body.append(dialog);
                // Cancel first so it sits to the left of the save button, the
                // way the rest of the dialogs read.
                dialogButtons.push({
                    text: "Cancel",
                    click: function() { $(this).dialog("close"); }
                });
                // The annotation goes into the track the form's Track field
                // names, so this asks nothing more.
                dialogButtons.push({
                    text: "Save",
                    id: "myVarSaveButton",
                    // Set apart from Cancel as the button that does the work.
                    "class": "ui-priority-primary",
                    style: "font-weight:bold; border-color:#1c4c8c;",
                    click: function() {
                        myVariants.createItem(form);
                    }
                });
                // Attach the same autocomplete the main position box uses, but fill
                // the form on select instead of navigating the browser.
                if (typeof suggestBox !== "undefined" &&
                        typeof $('#positionRange').autocompletePosInput === "function") {
                    $('#positionRange').autocompletePosInput({
                        delay: 500,
                        minLength: 2,
                        source: suggestBox.ajaxGet(getDb()),
                        appendTo: '#myVariantsDialog',
                        select: function(event, ui) {
                            let item = ui.item;
                            let box = document.getElementById("positionRange");
                            // For HGVS keep the user's typed term; for a gene use its
                            // symbol; otherwise use the suggestion value, then resolve.
                            if (item.type !== "hgvs") {
                                box.value = item.geneSymbol ? item.geneSymbol : item.value;
                            }
                            if (form.doLookup) { form.doLookup(null); }
                            return false;
                        }
                    });
                }
            }
            $(dialog).dialog({
                title: "Add Annotation",
                resizable: false,
                height: "auto",
                width: 580,
                modal: true,
                closeOnEscape: true,
                autoOpen: false,
                buttons: dialogButtons,
                open: function() {
                    // Each open starts from a clean form, also after a Cancel.
                    // applyDefaults also points the Track field back at the track
                    // last saved into.
                    let form = myVariants.formEle;
                    if (typeof hideWarnBox === "function") { hideWarnBox(); }
                    if (form && form.applyDefaults) { form.applyDefaults(); }
                    // Restore the annotation type the user last picked.
                    if (form && form.applyMode) {
                        let saved;
                        try { saved = localStorage.getItem("myVariantsLastMode"); } catch (e) { saved = null; }
                        const validModes = (hgTracks.myVariantsTypes || []).map(
                            function(t) { return t.value; });
                        let mode = validModes.indexOf(saved) >= 0 ? saved : "snv";
                        if (myVariants.viewIsOneSequence())
                            mode = myVariants.typeForSpan(mode, hgTracks.winStart, hgTracks.winEnd);
                        form.applyMode(mode);
                    }
                },
                close: function() {
                    // A lookup or save warning is about the form being closed.
                    if (typeof hideWarnBox === "function") { hideWarnBox(); }
                    // Reset block rows so the next open starts clean.
                    let form = myVariants.formEle;
                    if (form && form.blocksWidget) {
                        form.blocksWidget.clear();
                    }
                }
            });
        } else {
            // Reopening after an async image update; refresh the position fields to
            // the current view. The dialog's open callback re-applies the
            // last-used mode.
            // The dialog's open callback runs applyDefaults, which sets the
            // position from the current view.
        }

        // if we clicked outside of the pop up, close the popup:
        document.addEventListener('click', (e) => {
            let dialogEl = document.getElementById("myVariantsDialog");
            if (!dialogEl) return;
            // If the click handler that ran first removed its own target from
            // the document (eg a row remove button, or a Grammarly/extension
            // DOM swap on the description field), e.target is now detached
            // and `.contains(e.target)` would falsely report "outside". Skip.
            if (!document.contains(e.target)) return;
            // The warn box, the match picker and the autocomplete menu all render
            // outside the dialog, so a click in one of them is not a click away.
            // Dismissing a warning must not take the form with it.
            if (e.target.closest(".ui-dialog, .ui-autocomplete, #warnBox"))
                return;
            // The dialog is modal, so a click away lands on the backdrop.  That
            // closes the form unless another dialog, like the match picker, is
            // open on top of it and the backdrop is that one's.
            if (e.target.closest(".ui-widget-overlay")) {
                let formDialog = $(dialogEl).closest(".ui-dialog");
                if ($(".ui-dialog:visible").not(formDialog).length > 0)
                    return;
            }
            $("#myVariantsDialog").dialog("close");
        });
    },

    // The list the manager is showing, and whether it changed something the
    // page below it draws. The page is reloaded once when the manager closes
    // rather than after every action.
    managerProjects: [],
    managerChanged: false,

    projectApiUrl: function(action) {
        // A track manager request. Every action needs db, since a count is per
        // assembly.
        return "../cgi-bin/hgTracks?" + "myVarProjectCmd=" + encodeURIComponent(action) +
               "&db=" + getDb() + "&hgsid=" + getHgsid();
    },

    // TRUE while a track manager request is out, so a second click on create,
    // rename or delete does not send it again.
    managerBusy: false,

    showManagerProblem: function(message) {
        // Say what went wrong, in the manager when it is open and in the page's
        // warning box when it is not.
        let box = document.getElementById("myVarManagerProblem");
        if (!box) {
            if (message !== "")
                warn(htmlEncode(message));
            return;
        }
        box.textContent = message;
        box.style.display = message === "" ? "none" : "";
    },

    projectApiCall: function(action, params, onDone) {
        // Run one track manager request and hand its answer to onDone. Every
        // answer carries the whole project list, so the page's own copy is
        // replaced here: it is what the form's Track dropdown reads. The
        // request is a POST with the write token, which the actions that change
        // something require.
        if (myVariants.managerBusy)
            return;
        myVariants.managerBusy = true;
        myVariants.showManagerProblem("");
        let body = myVariants.postBody();
        Object.keys(params).forEach(function(key) {
            body.append(key, params[key]);
        });
        fetch(myVariants.projectApiUrl(action),
              {method: "POST", body: body, credentials: "same-origin"})
        .then(function(response) { return response.json(); })
        .then(function(data) {
            myVariants.managerBusy = false;
            if (!data || data.error) {
                myVariants.showManagerProblem(data && data.error ? data.error
                                              : "The request failed.");
                return;
            }
            if (data.projects && typeof hgTracks !== 'undefined') {
                hgTracks.myVariantsProjects = data.projects;
                myVariants.refreshTrackSelect();
            }
            onDone(data);
        })
        .catch(function(error) {
            myVariants.managerBusy = false;
            myVariants.showManagerProblem("Error: " + error.message);
        });
    },

    labelTakenMessage: function(label, projectId) {
        // The message for a rename to a name another of the user's tracks has,
        // or "" when the name is free. Names differ only when more than case
        // differs, as in the database.
        let lower = label.toLowerCase();
        let taken = myVariants.projects().some(function(proj) {
            return String(proj.id) !== String(projectId) && proj.label.toLowerCase() === lower;
        });
        return taken ? 'You already have a track named "' + label + '".' : "";
    },

    renameFromSettings: function(changedVars) {
        // Take a rename made in the track settings pop-up out of changedVars and
        // send it as a POST with the write token. The rest of changedVars goes
        // to the cart or into a GET, where the token must not be.
        Object.keys(changedVars).forEach(function(name) {
            let match = name.match(/^(myVariants_[^.]+)\.projectLabel$/);
            if (!match)
                return;
            let trackName = match[1];
            let label = String(changedVars[name]).trim();
            delete changedVars[name];
            let proj = myVariants.projectForTrack(trackName);
            if (!proj || label === "" || label === proj.label)
                return;
            let problem = myVariants.labelTakenMessage(label, proj.id);
            if (problem !== "") {
                warn(htmlEncode(problem + " The track was not renamed."));
                return;
            }
            myVariants.projectApiCall("renameProject", {projectId: proj.id, myVarLabel: label},
                function() {
                    if (normed($('#imgTbl')))
                        imageV2.requestImgUpdate(trackName, "", "");
                });
        });
    },

    managerActionLink: function(text, title, onClick) {
        // One action on a track in the manager.
        let link = document.createElement("a");
        link.href = "#";
        link.textContent = text;
        link.title = title;
        link.style.marginRight = "10px";
        link.addEventListener("click", function(event) {
            event.preventDefault();
            onClick();
        });
        return link;
    },

    managerRow: function(container, proj) {
        // One track's row in the manager: what it is called, how much it holds,
        // whether it has a share link, and what can be done to it.
        let row = document.createElement("tr");
        let cell = function() {
            let td = document.createElement("td");
            td.style.cssText = "padding:5px 8px 5px 0; vertical-align:top; " +
                "border-bottom:1px solid #eee;";
            row.appendChild(td);
            return td;
        };

        let nameCell = cell();
        nameCell.textContent = proj.label;
        cell().textContent = String(proj.itemCount);
        cell().textContent = proj.shared ? "yes" : "no";
        let actionCell = cell();

        let startRename = function() {
            while (nameCell.firstChild)
                nameCell.removeChild(nameCell.firstChild);
            let input = document.createElement("input");
            input.type = "text";
            input.value = proj.label;
            input.maxLength = 255;
            input.style.cssText = "width:150px; margin-right:6px;";
            nameCell.appendChild(input);

            let apply = function() {
                let name = input.value.trim();
                if (name === "" || name === proj.label) {
                    myVariants.renderManagerList(container);
                    return;
                }
                let problem = myVariants.labelTakenMessage(name, proj.id);
                if (problem !== "") {
                    myVariants.showManagerProblem(problem);
                    return;
                }
                myVariants.projectApiCall("renameProject",
                    {projectId: proj.id, myVarLabel: name}, function(data) {
                        myVariants.managerChanged = true;
                        myVariants.managerProjects = data.projects;
                        myVariants.renderManagerList(container);
                    });
            };
            input.addEventListener("keydown", function(event) {
                if (event.key === "Enter") {
                    event.preventDefault();
                    apply();
                } else if (event.key === "Escape") {
                    // Escape ends the rename and leaves the manager open.
                    event.preventDefault();
                    event.stopPropagation();
                    myVariants.renderManagerList(container);
                }
            });
            nameCell.appendChild(myVariants.managerActionLink("save", "Save this name", apply));
            nameCell.appendChild(myVariants.managerActionLink("cancel", "Keep the old name",
                function() { myVariants.renderManagerList(container); }));
            input.focus();
            input.select();
        };

        actionCell.appendChild(myVariants.managerActionLink("rename",
            "Change this track's name", startRename));

        // Share links are managed on the track's own settings page, which is
        // also where its downloads and display settings are.
        let shareLink = document.createElement("a");
        shareLink.href = "../cgi-bin/hgTrackUi?db=" + getDb() +
                         "&g=" + encodeURIComponent(proj.track) + "&hgsid=" + getHgsid();
        shareLink.target = "_blank";
        shareLink.textContent = "share";
        shareLink.title = "Open this track's settings page, where share links live";
        shareLink.style.marginRight = "10px";
        actionCell.appendChild(shareLink);

        // This track on this assembly as a tab-separated file. The settings page
        // has the other assemblies and the Excel form.
        if (proj.itemCount > 0) {
            let downloadLink = document.createElement("a");
            downloadLink.href = "../cgi-bin/hgTracks?db=" + getDb() +
                "&myVarDownload=assembly&myVarSep=tab&myVarDownloadTrack=" +
                encodeURIComponent(proj.track);
            downloadLink.target = "_blank";
            downloadLink.textContent = "download";
            downloadLink.title = "Download this track's annotations on " + getDb() +
                                 " as a tab-separated file";
            downloadLink.style.marginRight = "10px";
            actionCell.appendChild(downloadLink);
        }

        actionCell.appendChild(myVariants.managerActionLink("delete",
            "Delete this track and every annotation in it", function() {
                // Through the project API rather than hgCustom, which only knows
                // tracks with items on this assembly.
                if (!confirm(myVariantsProjectDeleteMessage(proj.label, proj.itemCount)))
                    return;
                myVariants.projectApiCall("deleteProject", {projectId: proj.id}, function() {
                    // The track, its controls and its group all go with a page load.
                    window.location.reload();
                });
            }));
        return row;
    },

    renderManagerList: function(container) {
        // Draw the manager's table of tracks from the list last fetched.
        while (container.firstChild)
            container.removeChild(container.firstChild);
        let projects = myVariants.managerProjects;
        if (projects.length === 0) {
            let none = document.createElement("div");
            none.style.color = "#666";
            none.textContent = "You have no annotation tracks yet.";
            container.appendChild(none);
            return;
        }
        let table = document.createElement("table");
        table.style.cssText = "border-collapse:collapse; width:100%;";
        let head = document.createElement("tr");
        ["Track", "Annotations on " + getDb(), "Share link", ""].forEach(function(text) {
            let th = document.createElement("th");
            th.style.cssText = "text-align:left; padding:0 8px 4px 0; " +
                "border-bottom:1px solid #ccc;";
            th.textContent = text;
            head.appendChild(th);
        });
        table.appendChild(head);
        projects.forEach(function(proj) {
            table.appendChild(myVariants.managerRow(container, proj));
        });
        container.appendChild(table);
    },

    showManager: function() {
        // The track manager: one place to create, rename, share or delete a My
        // Annotations track. Saving an annotation is the create dialog's job,
        // so nothing here asks about an annotation.
        // Two managers would mean two elements answering to the same ids, and
        // the save menu and the nav bar can both ask for one.
        let open = document.getElementById("myVarManager");
        if (open) {
            $(open).dialog("moveToTop");
            return;
        }
        let content = document.createElement("div");
        content.id = "myVarManager";

        let intro = document.createElement("p");
        intro.style.marginTop = "0";
        intro.textContent = "Each of these is drawn as its own track. An annotation " +
            "you save goes into the track named in the create form's Track box.";
        content.appendChild(intro);

        let problem = document.createElement("div");
        problem.id = "myVarManagerProblem";
        problem.style.cssText = "display:none; color:#a00; margin-bottom:8px;";
        content.appendChild(problem);

        let list = document.createElement("div");
        list.id = "myVarManagerList";
        list.textContent = "Loading...";

        let newRow = document.createElement("div");
        newRow.style.cssText = "margin-bottom:14px;";
        let newLabel = document.createElement("label");
        newLabel.htmlFor = "myVarManagerNewName";
        newLabel.textContent = "New track ";
        newRow.appendChild(newLabel);
        let newInput = document.createElement("input");
        newInput.type = "text";
        newInput.id = "myVarManagerNewName";
        newInput.maxLength = 255;
        newInput.placeholder = "Track name";
        newInput.style.marginRight = "6px";
        newRow.appendChild(newInput);
        let createButton = document.createElement("button");
        createButton.type = "button";
        createButton.textContent = "Create";
        newRow.appendChild(createButton);

        let create = function() {
            let name = newInput.value.trim();
            if (name === "") {
                myVariants.showManagerProblem("Type a name for the new track.");
                newInput.focus();
                return;
            }
            myVariants.projectApiCall("createProject", {myVarLabel: name}, function(data) {
                myVariants.managerProjects = data.projects;
                if (!data.created) {
                    myVariants.showManagerProblem("You already have a track called " +
                        name + ".");
                } else {
                    myVariants.managerChanged = true;
                    newInput.value = "";
                    // A track made here is where the next annotation belongs.
                    myVariants.noteNewTrack(data.id);
                }
                myVariants.renderManagerList(list);
            });
        };
        createButton.addEventListener("click", create);
        newInput.addEventListener("keydown", function(event) {
            if (event.key === "Enter") {
                event.preventDefault();
                create();
            }
        });
        content.appendChild(newRow);
        content.appendChild(list);

        $(content).dialog({
            title: "Manage My Annotations tracks",
            modal: true,
            width: 640,
            resizable: false,
            closeOnEscape: true,
            buttons: {
                Close: function() { $(this).dialog("close"); }
            },
            close: function() {
                // The image, the track controls and the track group all show
                // what changed here, and only a page load brings them into line.
                let reload = myVariants.managerChanged;
                myVariants.managerChanged = false;
                $(this).dialog("destroy").remove();
                if (reload)
                    imageV2.fullReload();
            }
        });

        myVariants.projectApiCall("getProjects", {}, function(data) {
            myVariants.managerProjects = data.projects;
            myVariants.renderManagerList(list);
        });
    },

    setSubmitEnabled: function(enabled) {
        // The dialog stays open until the create comes back, so the save button
        // has to be shut off meanwhile.
        let button = document.getElementById("myVarSaveButton");
        if (button)
            $(button).prop("disabled", !enabled);
    },

    createItem: function(form) {
        // sends a post to hgTracks that adds a new item to the users custom track
        // and updates the image to include this track if it wasn't already there
        // The position box takes a gene symbol or an HGVS term as well as a
        // position, so a save that finds one of those looks it up first and
        // fills the form in. The save stops there: a term can land in more than
        // one place, and what it resolved to is worth a look before it is saved.
        if (form.syncPositionFields && !form.syncPositionFields()) {
            let posInput = form.querySelector("#positionRange");
            let typed = posInput ? posInput.value.trim() : "";
            // Something shaped like a position but out of range is a mistake to
            // report, not a term to look up.
            if (typed !== "" && bedRangeParts(typed) === null && form.doLookup) {
                form.doLookup(function() {
                    warn("Filled in from " + htmlEncode(typed) +
                         ". Check it over, then save.");
                });
                return;
            }
            alert(bedRangeProblem(typed) ||
                  "A position in multi-region view is not on one sequence. " +
                  "Write the position as chr1:1000-2000.");
            if (posInput) { posInput.focus(); }
            return;
        }
        // Only a transcript or a primer pair carries blocks.
        let blockResult = {ok: true, noBlocks: true};
        let checkedType = form.querySelector("input[name=myVariantsType]:checked");
        const itemType = checkedType ? checkedType.value : "snv";
        const isTranscript = itemType === "transcript";
        let subTypeEl = form.querySelector("#subType");
        const keepsBlocks = isTranscript ||
            (itemType === "primer" && subTypeEl && subTypeEl.value === "pair");
        if (keepsBlocks && form.blocksWidget && form.blocksWidget.getRowCount() > 0) {
            blockResult = form.blocksWidget.validate();
            if (!blockResult.ok) {
                alert("Block error: " + blockResult.msg);
                return;
            }
        }
        // Submit always uses the manual form; the search box only fills it in.
        const data = {};
        {
            Array.from(form.elements).forEach( (ele) => {
                if (ele.name === "hgt_doJsCommand" ||
                        ele.name === "myVariantsType" || ele.id === "positionRange" ||
                        ele.id === "myVarNewTrackName" ||
                        (ele.tagName !== "INPUT" && ele.tagName !== "TEXTAREA")) {return;}
                const key = ele.id;
                // Control characters other than tab and line breaks are not
                // text; JSON would carry them as escapes the server keeps as is.
                let value = ele.value.replace(/[\x00-\x08\x0B\x0C\x0E-\x1F\x7F]/g, "");
                // Handle Spectrum color picker - get the value from spectrum if available
                if (ele.id === "color" && $(ele).spectrum) {
                    let spectrumColor = $(ele).spectrum("get");
                    if (spectrumColor) {
                        value = spectrumColor.toHexString();
                    }
                }
                data[key] = value;
            });
            data.itemType = itemType;
            // The Track field says where this goes. A track the user already has
            // travels as its id; a user with none yet sends the name to give the
            // track their first save creates.
            let projectId = myVariants.selectedProjectId();
            data.projectId = projectId;
            if (projectId === "")
                data.newProject = myVariants.defaultProjectLabel();
            // Selects are not collected above, so the subtype and strand are read here.
            data.subType = (subTypeEl && subTypeEl.options.length > 0) ? subTypeEl.value : "";
            let strandEl = form.querySelector("#strand");
            data.strand = strandEl ? strandEl.value : ".";
            if (itemType === "cnv") data.ref = "";
            else if (itemType !== "snv") { data.ref = ""; data.alt = ""; }
            // Collect custom fields from the dynamic rows. A bad name stops the
            // submit here so the message stays next to the field it is about.
            let customRows = document.querySelectorAll("#customFieldsList .customFieldRow");
            if (customRows.length > 0) {
                let firstBad = null;
                customRows.forEach(function(row) {
                    let nameInput = row.querySelector(".customFieldName");
                    if (row.dataset.existing) { return; }
                    if (!myVariants.validateFieldName(nameInput) && !firstBad)
                        firstBad = nameInput;
                });
                if (firstBad) {
                    firstBad.focus();
                    return;
                }
                let customFields = [];
                customRows.forEach(function(row) {
                    let name = row.querySelector(".customFieldName").value.trim();
                    if (name) {
                        let value = row.querySelector(".customFieldValue").value;
                        customFields.push({name: name, value: value});
                    }
                });
                if (customFields.length > 0) {
                    data.extraFields = customFields;
                }
            }
            // Convert hidden block fields from CSV strings to arrays of ints.
            // Drop blocks for a type that has none; the server synthesizes a single
            // full-span block.  With noBlocks (rows added but every size empty),
            // also drop and let the server synthesize.  Exon frames go with the
            // blocks, as a comma list.
            let bc = parseInt(data.blockCount, 10);
            if (!keepsBlocks || !bc || blockResult.noBlocks) {
                delete data.blockCount;
                delete data.blockSizes;
                delete data.chromStarts;
                delete data.exonFrames;
            } else {
                if (!isTranscript) { delete data.exonFrames; }
                data.blockCount = bc;
                data.blockSizes = data.blockSizes.split(",").map(Number);
                data.chromStarts = data.chromStarts.split(",").map(Number);
            }

            // The CDS boxes show a 1-based start, like the position box. Both
            // blank is a transcript with no coding region. Only a transcript
            // has a coding range; the server draws the rest thick end to end.
            if (isTranscript) {
                let cdsStart = String(data.thickStart || "").trim();
                let cdsEnd = String(data.thickEnd || "").trim();
                if (cdsStart === "" && cdsEnd === "") {
                    data.thickStart = data.end;
                    data.thickEnd = data.end;
                } else if (!/^[0-9]+$/.test(cdsStart) || !/^[0-9]+$/.test(cdsEnd) ||
                           parseInt(cdsStart, 10) < 1) {
                    alert("Fill in both CDS start and CDS end as positions, or leave both " +
                          "blank for a transcript with no coding region.");
                    return;
                } else {
                    data.thickStart = String(parseInt(cdsStart, 10) - 1);
                    data.thickEnd = cdsEnd;
                }
            } else {
                data.thickStart = data.start;
                data.thickEnd = data.end;
            }
        }

        // A second click before the first create returns would post the same
        // item again. A disabled button fires no click at all, and this runs
        // before the second click of a double-click is dispatched.
        myVariants.setSubmitEnabled(false);

        myVariants.postNewItem(form.elements.namedItem("trackName").value, data);
    },

    // What the position box autocomplete picked, which its Search button reads,
    // since the pick leaves only coordinates in the box.
    pickedSearchTerm: null,

    // A search answered by an in-place image update, waiting for the new view
    // to be drawn before the offer to save it goes up.
    pendingSearchTerm: null,

    // Counts calls to showSearchNote, so a slow lookup for an older search
    // cannot put up its button after a newer search.
    searchNoteSeq: 0,

    // What to do with a search that could be saved, kept in this browser:
    // "save" saves it without asking, "skip" does not offer. Unset asks.
    searchSavePrefKey: "myVariants_searchSavePref",

    // The search the user just typed into the position box of this tab. Only
    // that search is saved without asking: a link from elsewhere that opens on
    // a position is offered, never saved. It is used up by the save.
    typedSearchKey: "myVariants_typedSearch",

    isOnlyCoordinates: function(term) {
        // TRUE for a plain position, which is a place to go, not a thing to
        // save. A gnomAD-style variant (chr1-123-A-G) names a change and is kept.
        let pos = term.replace(/,/g, "");
        return [canonicalRangeExp, gbrowserRangeExp, lengthRangeExp, bedRangeExp,
                sqlRangeExp, singleBaseExp, gnomadRangeExp].some(function(re) {
            return re.test(pos);
        });
    },

    noteTypedSearch: function(term) {
        // Remember that the user typed this search here, for showSearchNote.
        try { sessionStorage.setItem(myVariants.typedSearchKey, term); } catch (e) { /* storage blocked */ }
    },

    removeSearchSaveBox: function() {
        // Take down the save offer or the saved note of the last search.
        let box = document.getElementById("hgTracks_myVariantsSearchNotenotifBox");
        if (box) {
            box.remove();
            imageV2.drawHighlights();
        }
    },

    configurePageLink: function() {
        // HTML link to the Configure page, for mouseover text.
        return "<a href='../cgi-bin/hgTracks?hgTracksConfigPage=configure&hgsid=" +
               getHgsid() + "'>Configure page</a>";
    },

    showSearchSaveBox: function(content) {
        // Put content in a notification bar under the position controls, in
        // place of whatever the last search put there.
        myVariants.removeSearchSaveBox();
        let box = document.createElement("div");
        box.id = "hgTracks_myVariantsSearchNotenotifBox";
        box.className = "notifBox";
        box.style.display = "none";
        box.style.width = "90%";
        box.style.marginLeft = "100px";
        box.appendChild(content);
        document.body.appendChild(box);
        notifBoxShow("hgTracks", "myVariantsSearchNote");
    },

    searchSaveTrackLabel: function() {
        // The name of the track a search save goes into.
        let proj = myVariants.projectById(myVariants.currentProjectId());
        return proj ? proj.label : "a new track, My Annotations";
    },

    autoSavedKey: "myVariants_autoSaved",

    autoSavedId: function(term) {
        // What identifies a saved search: assembly, track and term.
        return getDb() + "|" + myVariants.currentProjectId() + "|" + term;
    },

    wasAutoSaved: function(term) {
        // TRUE if this search was already saved from the search bar into this
        // track, without asking or from an offer with "Remember this choice".
        try {
            let list = JSON.parse(localStorage.getItem(myVariants.autoSavedKey) || "[]");
            return list.indexOf(myVariants.autoSavedId(term)) >= 0;
        } catch (e) { return false; }
    },

    noteAutoSaved: function(term) {
        // Remember a saved search, so a later save without asking does not save a
        // second copy. Only the last 200 are kept.
        try {
            let list = JSON.parse(localStorage.getItem(myVariants.autoSavedKey) || "[]");
            list.push(myVariants.autoSavedId(term));
            localStorage.setItem(myVariants.autoSavedKey, JSON.stringify(list.slice(-200)));
        } catch (e) { /* storage blocked */ }
    },

    showSearchSavePrompt: function(term, warning) {
        // Ask whether to save term, with a choice to stop asking. warning, if
        // given, is what the lookup said about the term.
        let content = document.createElement("div");
        if (warning) {
            let warnLine = document.createElement("div");
            warnLine.textContent = warning;
            warnLine.style.marginBottom = "4px";
            content.appendChild(warnLine);
        }
        content.appendChild(document.createTextNode("Save " + term + " to " +
            myVariants.searchSaveTrackLabel() + "? "));
        let whereText = myVariants.currentProjectId() ?
            "This variant goes into the My Annotations track you last saved to. " :
            "This variant goes into a new track named My Annotations. ";
        content.appendChild(createInfoIcon(
            "My Annotations lets you save variants and regions you are interested in, " +
            "with your own notes, as a track in the browser. The track is kept in your " +
            "account, and only you can see it unless you share it. " + whereText +
            "To pick another track or add notes, use the <b>Add Annotation</b> button " +
            "below the browser image instead."));
        let controls = document.createElement("div");
        controls.style.cssText = "text-align: center; margin-top: 4px;";
        let saveBtn = document.createElement("button");
        saveBtn.type = "button";
        saveBtn.textContent = "Save";
        let skipBtn = document.createElement("button");
        skipBtn.type = "button";
        skipBtn.textContent = "Don't save";
        skipBtn.style.marginLeft = "6px";
        let label = document.createElement("label");
        label.style.marginLeft = "12px";
        let remember = document.createElement("input");
        remember.type = "checkbox";
        label.appendChild(remember);
        label.appendChild(document.createTextNode(" Remember this choice "));
        controls.appendChild(saveBtn);
        controls.appendChild(skipBtn);
        controls.appendChild(label);
        controls.appendChild(createInfoIcon(
            "Use this choice for later variant searches without asking. The choice is " +
            "remembered only in this web browser on this computer, not in your account. " +
            "Change it on the " +
            myVariants.configurePageLink() + "."));
        content.appendChild(controls);
        let feedback = document.createElement("div");
        feedback.style.cssText = "text-align: center; margin-top: 4px;";
        feedback.innerHTML = "My Annotations is a new feature. Please send your " +
            "feedback to <a href='mailto:genome-www@soe.ucsc.edu'>genome-www@soe.ucsc.edu</a>.";
        content.appendChild(feedback);
        let rememberChoice = function(choice) {
            if (!remember.checked)
                return;
            try { localStorage.setItem(myVariants.searchSavePrefKey, choice); } catch (e) { /* private mode */ }
        };
        saveBtn.addEventListener("click", function() {
            rememberChoice("save");
            myVariants.removeSearchSaveBox();
            myVariants.saveSearchedTerm(term, remember.checked);
        });
        skipBtn.addEventListener("click", function() {
            rememberChoice("skip");
            myVariants.removeSearchSaveBox();
        });
        myVariants.showSearchSaveBox(content);
    },

    showSearchNote: function(term) {
        // Offer to save term, the variant search that just resolved to a
        // position, or save it right away if the user chose that before. hgTracks prints the
        // holder only for a logged-in user. A null term leaves the last offer as
        // it is; any other term replaces it. A term the save could not resolve
        // gets no offer.
        let note = document.getElementById("myVarSearchNote");
        if (!note || term === null)
            return;
        myVariants.removeSearchSaveBox();
        let seq = ++myVariants.searchNoteSeq;
        if (!term)
            return;
        let pref = null;
        try { pref = localStorage.getItem(myVariants.searchSavePrefKey); } catch (e) { pref = null; }
        if (pref === "skip")
            return;
        // Two HGVS terms in one search are two annotations; the form takes them
        // one at a time.
        if (/\S+:[cgmnpr]\.\S*\s+\S/.test(term.trim()))
            return;
        let url = "../cgi-bin/hgTracks?myVarResolveInput=" + encodeURIComponent(term) +
                  "&db=" + getDb() + "&hgsid=" + getHgsid();
        fetch(url, {method: "GET", credentials: "same-origin"})
        .then(function(resp) { return resp.json(); })
        .then(function(res) {
            if (!res || res.error || seq !== myVariants.searchNoteSeq)
                return;
            // Saved without asking only when the user typed this search here.
            // Used up either way, so a reload does not save it a second time.
            let typed = null;
            try {
                typed = sessionStorage.getItem(myVariants.typedSearchKey);
                sessionStorage.removeItem(myVariants.typedSearchKey);
            } catch (e) { typed = null; }
            // Only a variant search gets the offer: an HGVS or gnomAD-style term,
            // which the lookup returns as "snv", or an rsID.
            let isVariant = res.itemType === "snv" ||
                            (res.matches && res.matches.length > 0 &&
                             res.matches[0].itemType === "snv") ||
                            /^rs[0-9]+$/i.test(term.trim());
            if (!isVariant)
                return;
            // Saved without asking only into the track the user last saved to,
            // only once, and only when the lookup had nothing to say about it.
            if (pref !== "save" || typed !== term || res.warning ||
                    !hgTracks.myVariantsLastProject || !myVariants.currentProjectId()) {
                myVariants.showSearchSavePrompt(term, res.warning);
                return;
            }
            if (myVariants.wasAutoSaved(term)) {
                myVariants.showSavedNote(term + " is already saved to " +
                                         myVariants.searchSaveTrackLabel() + ". ");
                return;
            }
            myVariants.saveSearchedTerm(term, true);
        })
        .catch(function(err) {
            // The offer is optional, so log the failure rather than warn().
            console.warn("myVariants search note lookup failed: " + err);
        });
    },

    matchInView: function(matches) {
        // The match the browser is showing: the one that covers exactly the
        // current view, else the only one that overlaps it. Null when there is
        // no such match.
        let chrom = hgTracks.chromName;
        let start = hgTracks.winStart;
        let end = hgTracks.winEnd;
        let exact = matches.find(function(m) {
            return m.chrom === chrom && m.start === start && m.end === end;
        });
        if (exact)
            return exact;
        let overlapping = matches.filter(function(m) {
            return m.chrom === chrom && m.start < end && m.end > start;
        });
        return overlapping.length === 1 ? overlapping[0] : null;
    },

    showSavedNote: function(text) {
        // Put text in the search-save bar, with a Close button.
        let content = document.createElement("div");
        content.appendChild(document.createTextNode(text));
        let closeBtn = document.createElement("button");
        closeBtn.type = "button";
        closeBtn.textContent = "Close";
        closeBtn.addEventListener("click", myVariants.removeSearchSaveBox);
        content.appendChild(closeBtn);
        myVariants.showSearchSaveBox(content);
    },

    saveSearchedTerm: function(term, remember) {
        // Save the term the user just searched, from the offer under the
        // position line or without asking. Resolve it the way the dialog's
        // search box does, then create the item with the form's own defaults, in
        // the project last saved into so it lands in the track the user is
        // working in.
        // warn() renders its message with innerHTML, so the typed term goes
        // through here first.
        let asText = function(s) {
            let div = document.createElement("div");
            div.textContent = s;
            return div.innerHTML;
        };
        document.body.style.cursor = "wait";
        let url = "../cgi-bin/hgTracks?myVarResolveInput=" + encodeURIComponent(term) +
                  "&db=" + getDb() + "&hgsid=" + getHgsid();
        fetch(url, {method: "GET", credentials: "same-origin"})
        .then(function(resp) { return resp.json(); })
        .then(function(res) {
            document.body.style.cursor = "";
            if (!res || res.error) {
                warn(asText(res && res.error ? res.error :
                            "Could not resolve '" + term + "'"));
                return;
            }
            if (res.matches) {
                // The search that put up this button already picked one of
                // these: the one the browser is showing.
                let shown = myVariants.matchInView(res.matches);
                if (shown)
                    res = shown;
            }
            if (res.matches) {
                // The view no longer shows one of them, so let the dialog's
                // picker ask which to annotate.
                myVariants.showDialog();
                let form = myVariants.formEle;
                let box = form ? form.querySelector("#positionRange") : null;
                if (box && form.doLookup) {
                    box.value = term;
                    form.doLookup(null);
                }
                return;
            }
            // The server reads start and end as strings, and rejects an empty
            // itemType; a position or gene hit comes back without one.
            const itemType = res.itemType ? res.itemType :
                             ((res.ref || res.alt) ? "snv" : "other");
            const data = {
                chrom: res.chrom,
                start: String(res.start),
                end: String(res.end),
                thickStart: String(res.start),
                thickEnd: String(res.end),
                // The label column holds 255 characters; a long insertion's
                // HGVS term is longer.
                name: (res.name || "").length > 255 ? res.name.substring(0, 252) + "..." :
                      (res.name || ""),
                score: "0",
                strand: ".",
                color: "#000000",
                description: res.description || "",
                ref: res.ref || "",
                alt: res.alt || "",
                itemType: itemType,
                subType: res.subType || "",
                projectId: myVariants.currentProjectId()
            };
            // Say which track it went into; the dialog is where to pick another.
            let proj = myVariants.projectById(data.projectId);
            let trackLabel = proj ? proj.label : "My Annotations";
            myVariants.postNewItem("myVariants", data, function() {
                if (remember)
                    myVariants.noteAutoSaved(term);
                myVariants.showSavedNote((res.warning ? res.warning + " " : "") +
                    "Saved " + term + " to " + trackLabel + ". ");
            });
        })
        .catch(function(err) {
            document.body.style.cursor = "";
            warn(asText("Error resolving search: " + err.message));
        });
    },

    postNewItem: function(trackName, data, onSaved) {
        // Post one new annotation to hgTracks and update the image with it.
        // Shared by the create dialog, the drag-and-select dialog's Add
        // Annotation button and the offer to save a search, so all of them get
        // the same error handling and the same reload when the annotation goes
        // into a track that has no entry in the track controls yet. onSaved is
        // optional and runs once the item is in.
        // Show loading indicator
        const loadingId = showLoadingImage("imgTbl");
        document.body.style.cursor = "wait";

        // The annotation goes in the POST body, so its text stays out of the
        // server logs.
        const url = cart.addUpdatesToUrl(`../cgi-bin/hgTracks?trackName=${encodeURIComponent(trackName)}&hgt.trackImgOnly=1&hgt.ideogramToo=1&hgsid=${getHgsid()}&db=${getDb()}`);
        let body = myVariants.postBody();
        body.append("hgt_doJsCommand", `myVariants ${trackName} ${JSON.stringify(data)}`);

        fetch(url, {
            method: "POST",
            body: body,
            credentials: "same-origin"
        })
        .then(response => {
            if (!response.ok) {
                throw new Error("Network response was not ok: " + response.status);
            }
            return response.text();
        })
        .then(html => {
            hideLoadingImage(loadingId);
            document.body.style.cursor = "";
            myVariants.setSubmitEnabled(true);
            // The server sends newItemPos only once the annotation is saved. A
            // refused save comes back as a 200 carrying an error page, or as the
            // image with a warning when the login has expired. updateImgAndMap
            // strips an error page with debug on, which alerts the whole page, so
            // strip it here to show the message alone and leave the dialog open
            // to correct the input.
            if (!scrapeVariable(html, "newItemPos")) {
                let stripped = {};
                stripJsEmbedded(html, false, stripped);
                if (!stripped.warnMsg)
                    warn("Could not create the annotation. Please try again.");
                return;
            }
            // The annotation is saved from here on. A failure while redrawing
            // must not say otherwise, or the user saves it a second time.
            try {
                myVariants.handleCreateSuccess(html, data);
                if (onSaved)
                    onSaved();
            } catch (err) {
                console.error("myVariants: redraw after a save failed:", err);
            }
        })
        .catch(error => {
            hideLoadingImage(loadingId);
            document.body.style.cursor = "";
            myVariants.setSubmitEnabled(true);
            warn("Error creating annotation: " + error.message);
            console.error("Fetch error:", error);
        });
    },

    handleCreateSuccess: function(response, data) {
        // Close the create dialog
        $("#myVariantsDialog").dialog("close");
        // Warnings from earlier attempts are about input that is now saved.
        if (typeof hideWarnBox === "function") { hideWarnBox(); }

        // hgt.trackImgOnly returns the image but none of the track controls below
        // it, so a track this request just created can be drawn but has no entry
        // in the controls until the page is loaded again. Note it here, before
        // updateImgAndMap swaps in the new hgTracks object.
        const newJson = scrapeVariable(response, "hgTracks");
        let trackIsNew = false;
        if (newJson && newJson.trackDb && hgTracks && hgTracks.trackDb) {
            trackIsNew = Object.keys(newJson.trackDb).some(function(id) {
                return !(id in hgTracks.trackDb);
            });
        }
        // The next save defaults to the track this one went into, the way the
        // server's own record of it does. A new track arrives with the reload.
        if (data && data.projectId && typeof hgTracks !== 'undefined')
            hgTracks.myVariantsLastProject = data.projectId;
        // The next annotation starts from a clean form, on the track just used.
        if (myVariants.formEle && myVariants.formEle.applyDefaults)
            myVariants.formEle.applyDefaults();

        // Update the image using the existing pattern
        imageV2.updateImgAndMap.call({cmd: 'wholeImage'}, response, 'success');

        // Extract new item coordinates from server response
        const newItemPos = scrapeVariable(response, "newItemPos");
        let variantChrom, variantStart, variantEnd;

        if (newItemPos) {
            // Server returned the coordinates
            variantChrom = newItemPos.chrom;
            variantStart = newItemPos.start;
            variantEnd = newItemPos.end;
        } else {
            // Fallback: try to get from form data (manual entry)
            variantChrom = data.chrom || hgTracks.chromName;
            variantStart = parseInt(data.start, 10) || hgTracks.winStart;
            variantEnd = parseInt(data.end, 10) || hgTracks.winEnd;
        }

        // Check if variant is in current window
        const inCurrentWindow = (variantChrom === hgTracks.chromName &&
                                variantStart < hgTracks.winEnd &&
                                variantEnd > hgTracks.winStart);

        if (inCurrentWindow) {
            // Already visible - just show brief success message
            if (trackIsNew) { imageV2.fullReload(); }
            return;
        }

        // Check stored preference
        let navPref = null;
        try { navPref = localStorage.getItem("myVariants_navPref"); } catch (e) { /* storage blocked */ }
        if (navPref === "jump") {
            // Auto-navigate to variant
            myVariants.navigateToVariant(variantChrom, variantStart, variantEnd, trackIsNew);
            return;
        } else if (navPref === "stay") {
            // Stay here, just show message. A reload would wipe the message out,
            // so skip it when the new track needs one.
            if (trackIsNew) {
                imageV2.fullReload();
                return;
            }
            myVariants.showCreatedNote(variantChrom + ":" +
                 (variantStart+1).toLocaleString() + "-" + variantEnd.toLocaleString());
            return;
        }

        // No preference saved - show dialog
        myVariants.showNavigationDialog(variantChrom, variantStart, variantEnd, trackIsNew);
    },

    showCreatedNote: function(posStr) {
        // Say where a new annotation went, in a note that is not an error and
        // goes away by itself.
        let old = document.getElementById("myVariantsCreatedNote");
        if (old) { old.remove(); }
        let box = document.createElement("div");
        box.id = "myVariantsCreatedNote";
        box.className = "notifBox";
        box.textContent = "Annotation created at " + posStr + ". ";
        let close = document.createElement("button");
        close.textContent = "Close";
        close.addEventListener("click", function() { box.remove(); });
        box.appendChild(close);
        let parentEl = document.getElementById("TrackHeaderForm") || document.body;
        parentEl.appendChild(box);
        setTimeout(function() { box.remove(); }, 8000);
    },

    showNavigationDialog: function(chrom, start, end, trackIsNew) {
        const posStr = chrom + ":" + (start+1).toLocaleString() + "-" + end.toLocaleString();
        // Set when Go to Annotation handles the page load itself.
        let navigating = false;

        // Create dialog content
        const content = document.createElement("div");

        // Build message with position
        const msg = document.createElement("p");
        msg.style.marginBottom = "0.5em";
        msg.innerHTML = "Annotation created at <strong>" + posStr + "</strong>";
        content.appendChild(msg);

        // Show dialog with buttons
        $(content).dialog({
            title: "Annotation Created",
            modal: true,
            width: 600,
            buttons: {
                "Go to Annotation": function() {
                    if (document.getElementById("myVariantsRememberNav").checked) {
                        try { localStorage.setItem("myVariants_navPref", "jump"); } catch (e) { /* storage blocked */ }
                    }
                    navigating = true;
                    $(this).dialog("close");
                    myVariants.navigateToVariant(chrom, start, end, trackIsNew);
                },
                "Stay Here": function() {
                    if (document.getElementById("myVariantsRememberNav").checked) {
                        try { localStorage.setItem("myVariants_navPref", "stay"); } catch (e) { /* storage blocked */ }
                    }
                    $(this).dialog("close");
                }
            },
            close: function() {
                // Covers the buttons and the titlebar X and Escape alike: a new
                // track only reaches the controls below the image on a page load.
                // Go to Annotation reloads at the item instead, so skip it there.
                if (trackIsNew && !navigating) { imageV2.fullReload(); }
            },
            open: function() {
                // Add checkbox to button pane, inline with buttons
                const dialog = $(this);
                const buttonPane = dialog.closest(".ui-dialog").find(".ui-dialog-buttonpane");
                const checkboxSpan = document.createElement("span");
                checkboxSpan.style.cssText = "display: inline-block; vertical-align: middle; margin-right: 1em;";
                checkboxSpan.innerHTML = "<label><input type='checkbox' id='myVariantsRememberNav'> Remember this choice </label>";
                checkboxSpan.appendChild(createInfoIcon(
                    "Save your preference. Future annotations outside the current view will " +
                    "automatically use this choice. The choice is remembered only in this web " +
                    "browser on this computer, not in your account. Change it on the " +
                    myVariants.configurePageLink() + "."
                ));
                // Insert before the button set
                buttonPane.find(".ui-dialog-buttonset").before(checkboxSpan);
                // jquery-ui.css pins the button pane to a 1em height and floats the
                // button set, so the buttons spill past the bottom of the dialog.
                // Let the pane grow around the float instead.
                buttonPane.css({height: "auto", overflow: "hidden", paddingBottom: "0.4em"});
                // Force dialog to recalculate its size
                dialog.dialog("option", "height", "auto");
            }
        });
    },

    navigateToVariant: function(chrom, start, end, trackIsNew) {
        // Add small padding around the variant (max 100bp)
        const padding = 100;
        const paddedStart = Math.max(0, start - padding);
        const paddedEnd = end + padding;

        // Navigate using existing mechanism
        const pos = chrom + ":" + paddedStart + "-" + paddedEnd;
        if (trackIsNew) {
            // In-place navigation returns the image alone, which cannot bring a
            // new track into the controls below it. Load the page instead.
            imageV2.fullReload("position=" + pos);
            return;
        }
        imageV2.navigateInPlace("position=" + pos, null, true);
    },

    annotationTypeForItem: function(trackId, rec, chromStart, chromEnd) {
        // The annotation type a new annotation copied from an item of track rec
        // starts as. chromStart is 1-based. The user can change it in the form.
        let type = rec && rec.type ? rec.type : "";
        // The track name says most: a regulatory or structural variant track
        // holds those whatever its file type.
        if (/ccre|regulat|enhancer|promoter|tfbs|insulator/i.test(trackId))
            return "regulatory";
        if (/cnv|dgv|dosage|gnomadSv|structVar|^sv|clinGen|decipher/i.test(trackId))
            return "cnv";
        if (/^(genePred|bigGenePred|psl|bigPsl)\b/.test(type))
            return "transcript";
        if (/^(vcf|vcfTabix|vcfPhasedTrio|pgSnp|bigDbSnp)\b/.test(type))
            return (chromEnd - chromStart + 1 > 50) ? "cnv" : "snv";
        if (chromEnd - chromStart < 1)
            return "snv";
        return "other";
    },

    itemLabel: function(trackId, linkName, shownName) {
        // The label a copy of an item starts with. linkName is the item name in
        // its details page link, shownName the name the menu shows for it.
        // Use the link's name unless it is an internal id, which is not what
        // the user sees next to the item.
        let name = (linkName || "").trim();
        // A My Annotations item's link name starts with its row id.
        if (/^myVariants_/.test(trackId))
            name = name.replace(/^[0-9]+ /, "");
        // A custom track item's link name starts with its file name.
        if (/\/trash\//.test(name))
            name = name.replace(/^\S*\/trash\/\S*\s*/, "");
        // A hash is an id no one reads.
        if (/^[0-9a-f]{32}$/i.test(name))
            name = "";
        // A mouseover written in HTML, such as gnomAD's, is a table of
        // details, not a name.
        if (name === "" && !/[<>]/.test(shownName || ""))
            name = (shownName || "").trim();
        return /^[0-9a-f]{32}$/i.test(name) ? "" : name;
    },

    modelFromRow: function(row, start, end) {
        // The strand, coding range, blocks and exon frames of one row of a
        // hubApi getData/track answer, or null when the row is not the item at
        // start-end (BED coordinates).
        let first = function(names) {
            let found = names.find(function(n) { return row[n] !== undefined && row[n] !== null; });
            return found === undefined ? undefined : row[found];
        };
        let list = function(v) {
            return (v === undefined || v === null) ? [] :
                String(v).split(",").filter(function(s) { return s.length > 0; }).map(Number);
        };
        if (Number(first(["chromStart", "txStart", "tStart"])) !== start ||
                Number(first(["chromEnd", "txEnd", "tEnd"])) !== end)
            return null;
        let model = {strand: row.strand ? String(row.strand).slice(-1) : ".",
                     sizes: [], starts: [], frames: list(row.exonFrames),
                     cdsStart: Number(first(["thickStart", "cdsStart"])),
                     cdsEnd: Number(first(["thickEnd", "cdsEnd"]))};
        if (row.exonStarts !== undefined && row.exonEnds !== undefined) {
            let exonStarts = list(row.exonStarts), exonEnds = list(row.exonEnds);
            exonStarts.forEach(function(s, i) {
                model.starts.push(s - start);
                model.sizes.push(exonEnds[i] - s);
            });
        } else if (row.blockSizes !== undefined && row.chromStarts !== undefined) {
            model.sizes = list(row.blockSizes);
            model.starts = list(row.chromStarts);
        } else if (row.blockSizes !== undefined && row.tStarts !== undefined) {
            model.sizes = list(row.blockSizes);
            model.starts = list(row.tStarts).map(function(s) { return s - start; });
        }
        if (model.sizes.length !== model.starts.length)
            model.sizes = model.starts = [];
        if (model.frames.length !== model.sizes.length)
            model.frames = [];
        if (isNaN(model.cdsStart) || isNaN(model.cdsEnd)) {
            model.cdsStart = start;
            model.cdsEnd = end;
        }
        return model;
    },

    fetchSourceItem: function(trackId, chrom, start, end, linkName, onDone) {
        // Look up the item a right-click copy starts from, and hand onDone the
        // model modelFromRow makes of it, or null. A My Annotations item comes
        // from the track manager endpoint with all of its fields, anything else
        // from the hubApi, which knows native tracks only. A lookup that takes
        // longer than 5 seconds is given up, and the form opens without them.
        let controller = new AbortController();
        let timer = setTimeout(function() { controller.abort(); }, 5000);
        let done = function(model) {
            clearTimeout(timer);
            onDone(model);
        };
        if (/^myVariants_/.test(trackId)) {
            let id = parseInt(linkName, 10);
            if (!id) { done(null); return; }
            fetch(myVariants.projectApiUrl("getItem") + "&track=" + encodeURIComponent(trackId) +
                  "&itemId=" + id, {credentials: "same-origin", signal: controller.signal})
            .then(function(response) { return response.ok ? response.json() : null; })
            .then(function(item) {
                if (!item || item.error) { done(null); return; }
                let model = myVariants.modelFromRow(item, start, end);
                if (model) {
                    model.itemType = item.itemType;
                    model.subType = item.subType;
                    model.ref = item.ref;
                    model.alt = item.alt;
                }
                done(model);
            })
            .catch(function() { done(null); });
            return;
        }
        if (/^(hub_|ct_)/.test(trackId)) { done(null); return; }
        let url = "../cgi-bin/hubApi/getData/track?genome=" + encodeURIComponent(getDb()) +
                  ";track=" + encodeURIComponent(trackId) + ";chrom=" + encodeURIComponent(chrom) +
                  ";start=" + start + ";end=" + end;
        fetch(url, {credentials: "same-origin", signal: controller.signal})
        .then(function(response) { return response.ok ? response.json() : null; })
        .then(function(reply) {
            let rows = reply ? reply[trackId] : null;
            // A track split by chromosome answers with its rows under the chromosome.
            if (rows && !Array.isArray(rows) && Array.isArray(rows[chrom]))
                rows = rows[chrom];
            if (!Array.isArray(rows)) { done(null); return; }
            let named = null, any = null;
            rows.forEach(function(row) {
                let model = myVariants.modelFromRow(row, start, end);
                if (!model) { return; }
                // dbSNP gives ref and alts, a list; other tracks may give ref and alt.
                let alt = row.alt || (row.alts ? String(row.alts).split(",")[0] : "");
                if (row.ref && alt && /^[ACGTN]+$/i.test(row.ref) && /^[ACGTN]+$/i.test(alt)) {
                    model.ref = String(row.ref).toUpperCase();
                    model.alt = String(alt).toUpperCase();
                }
                if (!any) { any = model; }
                if (!named && row.name === linkName) { named = model; }
            });
            done(named || any);
        })
        .catch(function() { done(null); });
    },

    showDialog: function(options) {
        // Open the create form. options.position, when given, is a browser
        // position string the form starts on, which is how the drag-and-select
        // dialog hands over the region the user marked. options.name and
        // options.itemType, when given, fill in the label and the type, which is
        // how the right-click menu copies an item.
        let dialog = document.getElementById('myVariantsDialog');
        $(dialog).dialog("open");
        if (!options || !options.position)
            return;
        // After the open, which is where the form goes back to its defaults.
        // A region the position box cannot read, a multi-region selection for
        // one, leaves the form on the current view.
        let form = myVariants.formEle;
        let range = myVariants.parseRange(options.position);
        if (!form || !range || !form.setPositionFields)
            return;
        let model = options.model || null;
        let itemType = model && model.itemType ? model.itemType : options.itemType;
        if (!itemType && form.querySelector("input[name=myVariantsType]:checked"))
            itemType = myVariants.typeForSpan(
                form.querySelector("input[name=myVariantsType]:checked").value,
                range.start, range.end);
        if (itemType && form.applyMode)
            form.applyMode(itemType);
        form.setPositionFields(range.chrom, range.start, range.end);
        let thickStart = form.querySelector("#thickStart");
        let thickEnd = form.querySelector("#thickEnd");
        if (thickStart) { thickStart.value = range.start + 1; }
        if (thickEnd) { thickEnd.value = range.end; }
        let nameEl = form.querySelector("#name");
        if (nameEl && options.name)
            nameEl.value = options.name;
        if (model && form.applyModel)
            form.applyModel(model);
        myVariants.setPositionSourceNote(options.name ? "From " + options.name
                                                      : "From the region you selected");
    },

    setPositionSourceNote: function(text) {
        // Say next to the position box where its position came from, as a note
        // in brackets so it does not read as a link.
        let noteEl = document.getElementById("positionSourceNote");
        if (!noteEl && myVariants.formEle)
            noteEl = myVariants.formEle.querySelector("#positionSourceNote");
        if (noteEl)
            noteEl.textContent = text ? "(" + text.charAt(0).toLowerCase() + text.slice(1) + ")" : "";
    },
};

  /////////////////
 //// posting ////
/////////////////
var posting = {

    blockUseMap: false,

    blockMapClicks: function () 
    // Blocks clicking on map items when in effect. Drag opperations frequently call this.
    { 
        posting.blockUseMap=true;  
    },
    
    allowMapClicks:function ()  
    // reallows map clicks.  Called after operations that compete with clicks (e.g. dragging) 
    { 
        $('body').css('cursor', ''); // Explicitly remove wait cursor.
        posting.blockUseMap=false; 
    },

    mapClicksAllowed: function () 
    // Verify that click-competing operation (e.g. dragging) isn't currently occurring.
    { 
        return (posting.blockUseMap === false); 
    },

    blockTheMapOnMouseMove: function (ev)
    {
        if (!posting.blockUseMap && mouse.hasMoved(ev)) {
            posting.blockUseMap=true;
        }
    },

    mapClk: function ()
    {
        var done = false;
        // if we clicked on a merged item then show all the items, similar to clicking a
        // dense track to turn it to pack
        if (!(this && this.href)) {
            writeToApacheLog(`no href for mapClk, this = `);
        }
        let parsedUrl = parseUrl(this.href);
        let cgi = parsedUrl.cgi;

        // for some reason, '-' characters are encoded here? unencode them so lookups into
        // hgTracks.trackDb will work
        let id = "";
        if (typeof parsedUrl.queryArgs.g !== "undefined") {
            id = parsedUrl.queryArgs.g.replace("%2D", "-");
        }
        if (parsedUrl.queryArgs.i === "mergedItem") {
            updateObj={};
            updateObj[id+".doMergeItems"] = 0;
            hgTracks.trackDb[id][id+".doMergeItems"] = 0;
            cart.setVarsObj(updateObj,null,false);
            imageV2.requestImgUpdate(id, id + ".doMergeItems=0");
            return false;
        }

        if (done)
            return false;
        else {
            // first check if we are allowed to click, we could be in the middle
            // of a drag select
            if (posting.blockUseMap === true) {
                return false;
            } else if (cgi === "hgGene") {
                window.hgcOrHgGeneArgs = parsedUrl.queryArgs;
                id = parsedUrl.queryArgs.hgg_type;
                popUpHgcOrHgGene.hgc(id, this.href);
                return false;
            } else if (cgi === "hgTrackUi") {
                rec = hgTracks.trackDb[id];
                if (rec && tdbIsLeaf(rec)) {
                    popUp.hgTrackUi(id, false);
                } else {
                    location.assign(href);
                }
            } else if (cgi === "hgc") {
                if (id.startsWith("multiz") || id.startsWith("tabulaSapiens") || id.startsWith("crossTissue")) {
                    // multiz tracks have a form that lets you change highlighted bases
                    // that does not play well in a pop up
                    // the faceted bar charts have a custom hgc page that resubmits on most clicks
                    // so we need to overhaul the page before allowing them in popups
                    location.assign(href);
                    return false;
                }
                popUpHgcOrHgGene.hgc(id, this.href);
                return false;
            } else {
                // must be changing the density of a track, save the settings and post the form:
                return posting.saveSettings(this);
            }
        }
    },

    saveSettings: function (obj)
    {
        if (posting.blockUseMap === true) {
            return false;
        }
        if (!obj || !obj.href) // called directly with obj
            obj = this;                               // and from callback without obj

        if ($(obj).hasClass('noLink'))  // TITLE_BUT_NO_LINK
            return false;

        if (obj.href.match('#') || obj.target.length > 0) {
            //alert("Matched # ["+obj.href+"] or has target:"+obj.target);
            return true;
        }
        var thisForm = normed($(obj).parents('form').first());
        if (!thisForm)
            thisForm = normed($("FORM").first());
        if (thisForm) {
            //alert("posting form:"+$(thisForm).attr('name'));
            return postTheForm($(thisForm).attr('name'),cart.addUpdatesToUrl(obj.href));
        }
        return true;
    }
};

/////////////////////////
//// cart updating /////
///////////////////////
var cart = {
    // Controls queuing and ultimately updating cart variables vis ajax or submit. Queued vars
    // are held in an object with unique keys preventing duplicate updates and ensuring last update 
    // takes precedence.  WARNING: be careful creating an object with variables on the fly:
    // cart.setVarsObj({track: vis}) is invalid but cart.setVarsObj({'knownGene': vis}) is ok! 

    updateQueue: {},
    
    updatesWaiting: function ()
    {   // returns TRUE if updates are waiting.
        return objNotEmpty(cart.updateQueue);
    },
    
    addUpdatesToUrl: function (url)
    {   // adds any outstanding cart updates to the url, then clears the queue
        if (cart.updatesWaiting()) {
            //console.log('cart.addUpdatesToUrl: '+objKeyCount(cart.updateQueue)+' vars');
            var updates = cart.varsToUrlData(); // clears the queue
            if (!url || url.length === 0)
                return updates;

            if (updates.length > 0) {
                var dataOnly = (url.indexOf("cgi-bin") === -1); // all urls should be to our cgis
                if (!dataOnly && url.lastIndexOf("?") === -1)
                    url += "?" + updates;
                else
                    url += '&' + updates;
            }
        }
        return url;
    },
    
    varsToUrlData: function (varsObj)
    {   // creates a url data (var1=val1&var2=val2...) string from vars object and queue
        // The queue will be emptied by this call.
        cart.queueVarsObj(varsObj); // lay ontop of queue, to give new values precedence
        
        // Now convert to url data and clear queue
        var urlData = '';
        if (cart.updatesWaiting()) {
            //console.log('cart.varsToUrlData: '+objKeyCount(cart.updateQueue)+' vars');
            urlData = varHashToQueryString(cart.updateQueue);
            cart.updateQueue = {};
        }
        return urlData;
    },
    
    setVarsObj: function (varsObj, errFunc, async)
    {   // Set all vars in a var hash, appending any queued updates
        // The default behavior is async = true
        //console.log('cart.setVarsObj: were:'+objKeyCount(cart.updateQueue) + 
        //            ' new:'+objKeyCount(varsObj);
        cart.queueVarsObj(varsObj); // lay ontop of queue, to give new values precedence
        
        // Now ajax update all in queue and clear queue
        if (cart.updatesWaiting()) {
            setVarsFromHash(cart.updateQueue, errFunc, async);
            cart.updateQueue = {};
        }
    },
    
    setVars: function (names, values, errFunc, async)
    {   // ajax updates the cart, and includes any queued updates.
        cart.updateSessionPanel();      // handles hide from left minibutton
        cart.setVarsObj(arysToObj(names, values), errFunc, async);
    },

    queueVarsObj: function (varsObj)
    {   // Add object worth of cart updates to the 'to be updated' queue, so they can be sent to
        // the server later. Note: hash allows overwriting previous updates to the same variable.
        if (typeof varsObj !== 'undefined' && objNotEmpty(varsObj)) {
            //console.log('cart.queueVarsObj: were:'+objKeyCount(cart.updateQueue) + 
            //            ' new:'+objKeyCount(varsObj));
            for (var name in varsObj) {
                cart.updateQueue[name] = varsObj[name];
            }
        }
    },

    addVarsToQueue: function (names,values)
    {   // creates a string of updates to save for ajax batch or a submit
        cart.queueVarsObj(arysToObj(names,values));
    },

    updateSessionPanel: function()
    /* This function tries to find out if the current cart changed enough. It is not used anymore, as the 
     * current active rec. track set name is not shown anymore */
    {
    // this is never set anymore
    if (typeof recTrackSetsDetectChanges === 'undefined' || recTrackSetsDetectChanges === null)
        return;

    // change color of text
    $('span.gbSessionChangeIndicator').addClass('gbSessionChanged');

    // change mouseover on the panel.  A bit fragile here inserting text in the mouseover specified in
    // hgTracks.js, so depends on match with text there, and should present same message as C code
    // (Perhaps this could be added as a script tag, so not duplicated)
    var txt = $('span.gbSessionLabelPanel').attr('title');
    if (txt && !txt.match(/with changes/)) {
        $('span.gbSessionLabelPanel').attr('title', txt.replace(
                                   "track set", 
                                   "track set, with changes (added or removed tracks) you have requested"));
        }
    }
};

  ///////////////////////////////////////////////
 //// visibility (mixed with group toggle) /////
///////////////////////////////////////////////
var vis = {

    // map cgi enum visibility codes to strings
    enumOrder: new Array("hide", "dense", "full", "pack", "squish"),  

    update: function (track, visibility)
    {   // Updates visibility state in hgTracks.trackDb and any visible elements on the page.
        // returns true if we modify at least one select in the group list
        var rec = hgTracks.trackDb[track];
        var selectUpdated = false;
        $("select[name=" + escapeJQuerySelectorChars(track) + "]").each(function(t) {
            $(this).attr('class', visibility === 'hide' ? 'hiddenText' : 'normalText');
            $(this).val(visibility);
            selectUpdated = true;
        });
        if (rec) {
            rec.localVisibility = visibility;
        }
        return selectUpdated;
    },

    get: function (track)
    {   // return current visibility for given track
        var rec = hgTracks.trackDb[track];
        if (rec) {
            if (rec.localVisibility) {
                return rec.localVisibility;
            } else {
                return vis.enumOrder[rec.visibility];
            }
        } else {
            return null;
        }
    },

    makeTrackVisible: function (track)
    {   // Sets the vis box to visible, and ques a cart update, but does not update the image
        // Trusts that the cart update will be submitted later.
        if (track && vis.get(track) !== "full") {
            vis.update(track, 'pack');
            cart.addVarsToQueue([track], ['pack']);
        }
    },

    toggleForGroup: function (button, prefix)
    {   // toggle visibility of a track group; prefix is the prefix of all the id's of tr's in the
        // relevant group. This code also modifies the corresponding hidden fields and the gif
        // of the +/- img tag.
        imageV2.markAsDirtyPage();
        if (arguments.length > 2)
            return setTableRowVisibility(button, prefix, "hgtgroup", "group",false,arguments[2]);
        else
            return setTableRowVisibility(button, prefix, "hgtgroup", "group", true);
    },

    expandAllGroups: function (newState)
    {   // Set visibility of all track groups to newState (true means expanded).
        // This code also modifies the corresponding hidden fields and the gif's of the +/- img tag.
        imageV2.markAsDirtyPage();
        $(".toggleButton[id$='_button']").each( function (i) {  
            // works for old img type AND new BUTTONS_BY_CSS      // - 7: clip '_button' suffix
            vis.toggleForGroup(this,this.id.substring(0,this.id.length - 7),newState);
        });
        return false;
    },
    
    initForAjax: function()
    {   // To better support the back-button, it is good to eliminate extraneous form puts
        // Towards that end, we support visBoxes making ajax calls to update cart.
        var sels = $('select.normalText,select.hiddenText');
        $(sels).on("change", function() {
            var track = $(this).attr('name');
            let newVis = $(this).val();
            if (newVis === 'hide') {
                var rec = hgTracks.trackDb[track];
                if (rec)
                    rec.visibility = 0;
                // else Would be nice to hide subtracks as well but that may be overkill
                $(document.getElementById('tr_' + track)).remove();
                // also remove this from the Visible Tracks group
                removeTrackFromVisibleGroup(track);
                cart.updateSessionPanel();
                imageV2.afterImgChange(true);
                $(this).attr('class', 'hiddenText');
            } else
                $(this).attr('class', 'normalText');
            document.querySelectorAll('[name="'+track+'"]').forEach( (sel) => {
                sel.value = newVis;
            });
            
            cart.setVars([track], [$(this).val()]);
            imageV2.markAsDirtyPage();
            return false;
        });
        // Now we can rid the submt of the burden of all those vis boxes
        var form = $('form#TrackForm');
        $(form).on("submit", function () {
            $('select.normalText,select.hiddenText').prop('disabled',true);
        });
        $(form).attr('method','get');
    },

    restoreFromBackButton: function()
    // Re-enabling vis dropdowns is necessary because initForAjax() disables them on submit.
    {
        $('select.normalText,select.hiddenText').prop('disabled',false);
    }
};

  ////////////////////////////////////////////////////////////
 // dragSelect is also known as dragZoom or shift-dragZoom //
////////////////////////////////////////////////////////////
var dragSelect = {

    hlColor :       '#aac6ff', // current highlight color
    hlColorDefault: '#aac6ff', // default highlight color, if nothing specified
    areaSelector:    null, // formerly "imgAreaSelect". jQuery element used for imgAreaSelect
    originalCursor:  null,
    startTime:       null,
    escPressed :     false,  // flag is set when user presses Escape

    selectStart: function (img, selection)
    {
        initVars();
        dragSelect.escPressed = false;
        if (rightClick.menu) {
            rightClick.menu.hide();
        }
        var now = new Date();
        dragSelect.startTime = now.getTime();
        posting.blockMapClicks();
    },

    selectChange: function (img, selection)
    {
        if (selection.x1 !== selection.x2) {
            if (genomePos.check(img, selection)) {
                genomePos.update(img, selection, false);
                jQuery('body').css('cursor', dragSelect.originalCursor);
            } else {
                jQuery('body').css('cursor', 'not-allowed');
            }
        }
        return true;
    },

    findHighlightIdxForPos : function(findPos) {
        // return the index of the highlight string e.g. hg19.chrom1:123-345#AABBDCC that includes a chrom range findPos
        // mostly copied from drawHighlights()
        var currDb = getDb();
        if (hgTracks.highlight) {
            var hlArray = hgTracks.highlight.split("|"); // support multiple highlight items
            // Same list the drawer used, so the index it returns indexes hgTracks.highlight
            // too:  highlightSpace is one entry per cart entry, in cart order.  The server
            // sends it only in a multi-region space.  refs #37788
            if (hgTracks.highlightSpace)
                hlArray = hgTracks.highlightSpace.split("|");
            for (var i = 0; i < hlArray.length; i++) {
                hlString = hlArray[i];
                pos = parsePositionWithDb(hlString);
                imageV2.undisguiseHighlight(pos);

                if (!pos) 
                    continue; // ignore invalid position strings
                pos.start--;

                if (pos.chrom === hgTracks.chromName && pos.db === currDb
                &&  pos.start <= findPos.chromStart && pos.end >= findPos.chromEnd) {
                    return i;
                }
            }
        }
        return null;
    },

    saveHlColor : function (hlColor) 
    // save the current hlColor to the object and also the cart variable hlColor and return it.
    // hlColor is a 6-character hex string prefixed by #
    {
            dragSelect.hlColor = hlColor;
            cart.setVars(["prevHlColor"], [dragSelect.hlColor], null, false);
            hgTracks.prevHlColor = hlColor; // cart.setVars does not update the hgTracks-variables. The cart-variable system is a problem.
            return hlColor;
    },

    loadHlColor : function () 
    // load hlColor from prevHlColor in the cart, or use default color, set and return it
    // color is a 6-char hex string prefixed by #
    {
        if (hgTracks.prevHlColor)
            dragSelect.hlColor = hgTracks.prevHlColor;
        else
            dragSelect.hlColor = dragSelect.hlColorDefault;
        return dragSelect.hlColor;
    },

    highlightThisRegion: function(newPosition, doAdd, hlColor)
    // set highlighting newPosition in server-side cart and apply the highlighting in local UI.
    // hlColor can be undefined, in which case it defaults to the last used color or the default light blue
    // if hlColor is set, it is also saved into the cart.
    // if doAdd is true, the highlight is added to the current list. If it is false, all old highlights are deleted.
    {
        newPosition.replace("virt:", "multi:");
        var hlColorName = null;
        if (hlColor==="" || hlColor===null || hlColor===undefined)
            hlColorName = dragSelect.loadHlColor();
        else
            hlColorName = dragSelect.saveHlColor( hlColor );

        var pos = parsePosition(newPosition);
        var start = pos.start;
        var end = pos.end;
        var newHighlight = makeHighlightString(getDb(), pos.chrom, start, end, hlColorName);
        newHighlight = imageV2.disguiseHighlight(newHighlight);
        var oldHighlight = hgTracks.highlight;
        if (oldHighlight===undefined || doAdd===undefined || doAdd===false || oldHighlight==="") {
            // just set/overwrite the old highlight position, this used to be the default
            hgTracks.highlight = newHighlight;
            if (hgTracks.highlightSpace !== undefined)
                hgTracks.highlightSpace = newHighlight;
        }
        else {
            // add to the end of a |-separated list
            hgTracks.highlight = oldHighlight+"|"+newHighlight;
            // In a multi-region space the drawer reads highlightSpace, one entry per cart
            // entry.  The new entry is already in the image's coordinates, so it goes on
            // both lists; the server maps the cart's copy back to the source on the next
            // request.  refs #37788
            if (hgTracks.highlightSpace)
                hgTracks.highlightSpace = hgTracks.highlightSpace+"|"+newHighlight;
            else if (hgTracks.highlightSpace !== undefined)
                hgTracks.highlightSpace = newHighlight;
        }
        // we include enableHighlightingDialog because it may have been changed by the dialog
        var cartSettings = {             'highlight': hgTracks.highlight, 
                          'enableHighlightingDialog': hgTracks.enableHighlightingDialog ? 1 : 0 };

        if (hgTracks.windows && !hgTracks.virtualSingleChrom) {
            var nonVirtChrom = "";
            var nonVirtStart = -1; 
            var nonVirtEnd   = -1; 
            for (i=0,len=hgTracks.windows.length; i < len; ++i) {
                var w = hgTracks.windows[i];
                // overlap with new position?
                if (w.virtEnd > start && end > w.virtStart) {
                    var s = Math.max(start, w.virtStart);
                    var e = Math.min(end, w.virtEnd);
                    var cs = s - w.virtStart + w.winStart;
                    var ce = e - w.virtStart + w.winStart;
                    if (nonVirtChrom === "") {
                        nonVirtChrom = w.chromName;
                        nonVirtStart = cs; 
                        nonVirtEnd   = ce;
                    } else {
                        if (w.chromName === nonVirtChrom) {
                            nonVirtEnd = Math.max(ce, nonVirtEnd);
                        } else {
                            break;
                        }
                    }
                }
            }
            if (nonVirtChrom !== "")
                cartSettings.nonVirtHighlight = makeHighlightString(getDb(), nonVirtChrom, nonVirtStart, (nonVirtEnd+1), hlColorName);
        } else if (hgTracks.windows && hgTracks.virtualSingleChrom) {
                cartSettings.nonVirtHighlight = hgTracks.highlight;
        }
        // TODO if not virt, do we need to erase cart nonVirtHighlight ?
        cart.setVarsObj(cartSettings);
        imageV2.drawHighlights();
    },

    selectionEndDialog: function (newPosition)
    // Let user choose between zoom-in and highlighting.
    {   
        newPosition.replace("virt:", "multi:");
        // if the user hit Escape just before, do not show this dialo
        if (dragSelect.startTime===null)
            return;
        var dragSelectDialog = $("#dragSelectDialog")[0];
        if (!dragSelectDialog) {
            $("body").append("<div id='dragSelectDialog'>" + 
                             "<p><ul>"+
                             "<li>Hold <b>Shift+drag</b> to show this dialog" +
                             "<li>Hold <b>Alt+drag</b> (Windows) or <b>Option+drag</b> (Mac) to add a highlight" +
                             "<li>Hold <b>Ctrl+drag</b> (Windows) or <b>Cmd+drag</b> (Mac) to zoom" +
                             "<li>To cancel, press <tt>Esc</tt> anytime during the drag" +
                             "<li>Using the keyboard, highlight the current position with <tt>h then m</tt>" +
                             "<li>Clear all highlights with View - Clear Highlights or <tt>h then c</tt>" +
                             "<li>Clear specific highlights with right click &gt; Remove highlight" +
                             "<li>To merely save the color for the next keyboard or right-click &gt; Highlight operations, click 'Save Color' below" +
                             "</ul></p>");
            // Start the picker on the color the user last saved.  This dialog is removed from
            // the DOM on close when "don't show this again" is checked, so this runs again on
            // the next drag.  makeHighlightPicker's own loadHlColor() reads a different
            // prevHlColor than the one dragSelect.saveHlColor writes, so without the color
            // passed in here the rebuilt picker falls back to the default and the saved color
            // is lost.  Fourth argument stays undefined so the label keeps its default.
            makeHighlightPicker("hlColor", document.getElementById("dragSelectDialog"), null,
                                undefined, dragSelect.loadHlColor());
            $("#dragSelectDialog").append("<div style='padding-top: 4px'><input style='float:left' type='checkbox' id='disableDragHighlight'>" + 
                             "<span style='border:solid 1px #DDDDDD; padding:3px;display:inline-block' id='hlNotShowAgainMsg'>Don't show this again and always zoom with shift.<br>" + 
                             "Re-enable via 'View - Configure Browser' (<tt>c then f</tt>)</span></div>"+ 
                             "Selected chromosome position: <span id='dragSelectPosition'></span>");
            dragSelectDialog = $("#dragSelectDialog")[0];
            // reset value
            // allow to click checkbox by clicking on the label
            $('#hlNotShowAgainMsg').on("click", function() { $('#disableDragHighlight').trigger("click");});
            // click "add highlight" when enter is pressed in color input box
            $("#hlColorInput").on("keyup", function(event){
                if(event.keyCode == 13){
                    $(".ui-dialog-buttonset button:nth-child(3)").trigger("click");
                }
            });
        }

        if (hgTracks.windows) {
            var i,len;
            var newerPosition = newPosition;
            if (hgTracks.virtualSingleChrom && (newPosition.search("multi:")===0)) {
                newerPosition = genomePos.disguisePosition(newPosition);
            }
            var str = newerPosition + "<br>\n";
            var str2 = "<br>\n";
            str2 += "<ul style='list-style-type:none; max-height:200px; padding:0; width:80%; overflow:hidden; overflow-y:scroll;'>\n";
            var pos = parsePosition(newPosition);
            var start = pos.start - 1;
            var end = pos.end;
            var selectedRegions = 0;
            for (i=0,len=hgTracks.windows.length; i < len; ++i) {
                var w = hgTracks.windows[i];
                // overlap with new position?
                if (w.virtEnd > start && end > w.virtStart) {
                    var s = Math.max(start, w.virtStart);
                    var e = Math.min(end, w.virtEnd);
                    var cs = s - w.virtStart + w.winStart;
                    var ce = e - w.virtStart + w.winStart;
                    str2 += "<li>" + w.chromName + ":" + (cs+1) + "-" + ce + "</li>\n";
                    selectedRegions += 1;
                }
            }
            str2 += "</ul>\n";
            if (!(hgTracks.virtualSingleChrom && (selectedRegions === 1))) {
                str += str2;
            }
            $("#dragSelectPosition").html(str);
        } else {
            $("#dragSelectPosition").html(newPosition);
        }
        // Build the button set in two passes so that "Create Item" only
        // appears when myVariants is enabled in hg.conf.  doMyVariants is
        // emitted by the server only inside the gated hg.conf block, so on
        // a server with the feature off the variable is undefined and the
        // button is omitted entirely.
        let dragSelectButtons = {
            "Zoom In": function() {
                // Zoom to selection
                $(this).dialog("option", "revertToOriginalPos", false);
                if ($("#disableDragHighlight").prop('checked'))
                    hgTracks.enableHighlightingDialog = false;
                if (imageV2.inPlaceUpdate) {
                    if (hgTracks.virtualSingleChrom && (newPosition.search("multi:")===0)) {
                        newPosition = genomePos.disguisePosition(newPosition); // DISGUISE
                    }
                    var params = "db=" + getDb() + "&position=" + newPosition;
                    if (!hgTracks.enableHighlightingDialog)
                        params += "&enableHighlightingDialog=0";
                    imageV2.navigateInPlace(params, null, true);
                } else {
                    $('body').css('cursor', 'wait');
                    if (!hgTracks.enableHighlightingDialog)
                        cart.setVarsObj({'enableHighlightingDialog': 0 },null,false); // async=false
                    document.TrackHeaderForm.submit();
                }
                $(this).dialog("close");
            },
            "Single Highlight": function() {
                // Clear old highlight and Highlight selection
                $(imageV2.imgTbl).imgAreaSelect({hide:true});
                if ($("#disableDragHighlight").prop('checked'))
                    hgTracks.enableHighlightingDialog = false;
                var hlColor = $("#hlColorInput").val();
                dragSelect.highlightThisRegion(newPosition, false, hlColor);
                $(this).dialog("close");
            },
            "Add Highlight": function() {
                // Highlight selection
                if ($("#disableDragHighlight").prop('checked'))
                    hgTracks.enableHighlightingDialog = false;
                var hlColor = $("#hlColorInput").val();
                dragSelect.highlightThisRegion(newPosition, true, hlColor);
                $(this).dialog("close");
            },
            "Save Color": function() {
                // Honor "don't show this again", the same as every other button here.
                // The close handler already removes the dialog when the box is checked, but
                // saveHlColor only writes prevHlColor, so without this the setting is never
                // stored and the dialog comes back on the next drag.
                if ($("#disableDragHighlight").prop('checked'))
                    hgTracks.enableHighlightingDialog = false;
                var hlColor = $("#hlColorInput").val();
                dragSelect.saveHlColor( hlColor );
                if (!hgTracks.enableHighlightingDialog)
                    cart.setVarsObj({'enableHighlightingDialog': 0 },null,false); // async=false
                $(this).dialog("close");
            }
        };
        if (typeof doMyVariants !== 'undefined' && doMyVariants) {
            dragSelectButtons["Add Annotation"] = function() {
                // Open the create form on the region that was marked. The type,
                // the track and the rest of the annotation are the user's to
                // fill in, the same as any other way into the form.
                $(this).dialog("close");
                myVariants.showDialog({position: newPosition});
            };
        }
        dragSelectButtons.Cancel = function() {
            $(this).dialog("close");
        };
        $(dragSelectDialog).dialog({
                modal: true,
                title: "Drag-and-select",
                closeOnEscape: true,
                resizable: false,
                autoOpen: false,
                revertToOriginalPos: true,
                minWidth: 750,
                buttons: dragSelectButtons,

                open: function () { // Make zoom the focus/default action
                   $(this).parents('.ui-dialog-buttonpane button:eq(0)').trigger("focus");
                },

                close: function() {
                    // All exits to dialog should go through this
                    $(imageV2.imgTbl).imgAreaSelect({hide:true});
                    if ($(this).dialog("option", "revertToOriginalPos"))
                        genomePos.revertToOriginalPos();
                    if ($("#disableDragHighlight").prop('checked'))
                        $(this).remove();
                    else
                        $(this).hide();
                    $('body').css('cursor', ''); // Occasionally wait cursor got left behind
                    $("#hlColorPicker").spectrum("hide");
                }
        });
        $(dragSelectDialog).dialog('open');
        
    },

    selectEnd: function (img, selection, event)
    {
        var now = new Date();
        var doIt = false;
        var rulerClicked = selection.y1 <= hgTracks.rulerClickHeight; // = drag on base position track (no shift)
        // A single click on the grey side-label/config strip has its x clamped into the
        // data area by imgAreaSelect, so without this test it looks like a ruler click and
        // performs the zoom instead of opening the base-position track's config popup (#27113).
        // Use the raw mouse x (getXLimits gives the data-area bounds) to spot a label-strip
        // click and let it fall through to the normal config handler.
        if (rulerClicked && selection.event) {
            var dataXLimits = genomePos.getXLimits($(img), 0);
            if (selection.event.pageX < dataXLimits[0] || selection.event.pageX > dataXLimits[1])
                rulerClicked = false;
        }
        if (dragSelect.originalCursor)
            jQuery('body').css('cursor', dragSelect.originalCursor);
        if (dragSelect.escPressed)
            return false;
        // ignore releases outside of the image rectangle (allowing a 10 pixel slop)
        if (genomePos.check(img, selection)) {
            // ignore single clicks that aren't in the top of the image
            // (this happens b/c the clickClipHeight test in dragSelect.selectStart
            // doesn't occur when the user single clicks).
            doIt = (dragSelect.startTime !== null || rulerClicked);
        }

        if (doIt) {
            // dragSelect.startTime is null if mouse has never been moved
            var singleClick = (  (selection.x2 === selection.x1)
                              || dragSelect.startTime === null
                              || (now.getTime() - dragSelect.startTime) < 100);
            var newPosition = genomePos.update(img, selection, singleClick);
            newPosition.replace("virt:", "multi:");
            if (newPosition) {
                if (event.altKey) {
                    // with the alt-key, only highlight the region, do not zoom
                    dragSelect.highlightThisRegion(newPosition, true);
                    $(imageV2.imgTbl).imgAreaSelect({hide:true});
                } else {
                    if (hgTracks.enableHighlightingDialog && !(event.metaKey || event.ctrlKey) && !(rulerClicked && singleClick))
                        // don't show the dialog if: single-clicked on ruler, if dialog deactivated or meta/ctrl was pressed
                        dragSelect.selectionEndDialog(newPosition);
                    else {
                        // in every other case, show the dialog
                        $(imageV2.imgTbl).imgAreaSelect({hide:true});
                        if (imageV2.inPlaceUpdate) {
                            if (hgTracks.virtualSingleChrom && (newPosition.search("multi:")===0)) {
                                newPosition = genomePos.disguisePosition(newPosition); // DISGUISE
                            }
                            imageV2.navigateInPlace("db=" + getDb() + "&position=" + newPosition, null, true);
                        } else {
                            jQuery('body').css('cursor', 'wait');
                            document.TrackHeaderForm.submit();
                        }
                    }
                }
            } else {
                $(imageV2.imgTbl).imgAreaSelect({hide:true});
                genomePos.revertToOriginalPos();
            }
            dragSelect.startTime = null;
            // blockMapClicks/allowMapClicks() is necessary if selectEnd was over a map item.
            setTimeout(posting.allowMapClicks,50);
            return true;
        }
    },

    load: function (firstTime)
    {
        var imgHeight = 0;
        if (imageV2.enabled)
            imgHeight = imageV2.imgTbl.innerHeight() - 1; // last little bit makes border look ok
        

        // No longer disable without ruler, because shift-drag still works
        if (typeof(hgTracks) !== "undefined") {

            if (hgTracks.rulerClickHeight === undefined || hgTracks.rulerClickHeight === null)
                hgTracks.rulerClickHeight = 0; // will be zero if no ruler track
            var heights = hgTracks.rulerClickHeight;

            var xLimits = genomePos.getXLimits($(imageV2.imgTbl), 0);

            dragSelect.areaSelector = jQuery((imageV2.imgTbl).imgAreaSelect({
                minX : xLimits[0],
                maxX : xLimits[1],
                selectionColor:  'blue',
                outerColor:      '',
                minHeight:       imgHeight,
                maxHeight:       imgHeight,
                onSelectStart:   dragSelect.selectStart,
                onSelectChange:  dragSelect.selectChange,
                onSelectEnd:     dragSelect.selectEnd,
                autoHide:        false, // gets hidden after possible dialog
                movable:         false,
                clickClipHeight: heights
            }));

            // remove any ongoing drag-selects when the esc key is pressed anywhere for this document
            // This allows to abort zooming / highlighting
            $(document).on("keyup", function(e){
                if(e.keyCode === 27) {
                    $(imageV2.imgTbl).imgAreaSelect({hide:true});
                    dragSelect.escPressed = true;
                }
            });

            // hide and redraw all current highlights when the browser window is resized
            $(window).on("resize", function() {
                $(imageV2.imgTbl).imgAreaSelect({hide:true});
                imageV2.drawHighlights();
            });

        }
    }
};

  /////////////////////////////////////
 //// Chrom Drag/Zoom/Expand code ////
/////////////////////////////////////
jQuery.fn.chromDrag = function(){
this.each(function(){
    // Plan:
    // mouseDown: determine where in map: convert to img location: pxDown
    // mouseMove: flag drag
    // mouseUp: if no drag, then create href centered on bpDown loc with current span
    //          if drag, then create href from bpDown to bpUp
    //          if ctrlKey then expand selection to containing cytoBand(s)

    // Image dimensions all in pix
    var img = { top: -1, scrolledTop: -1, height: -1, left: -1, scrolledLeft: -1, width: -1 };  
    // chrom Dimensions beg,end,size in bases, rest in pix
    var chr = { name: "", reverse: false, beg: -1, end: -1, size: -1,
                top: -1, bottom: -1, left: -1, right: -1, width: -1 };   
    var pxDown = 0;     // pix X location of mouseDown
    var chrImg = $(this);
    var mouseIsDown   = false;
    var mouseHasMoved = false;
    var hilite = null;

    initialize();

    function initialize(){

        findDimensions();

        if (chr.top === -1)
            warn("chromIdeo(): failed to register "+this.id);
        else {
            hiliteSetup();

            $('area.cytoBand').off('mousedown');  // Make sure this is only bound once
            $('area.cytoBand').on("mousedown", function(e)
            {   // mousedown on chrom portion of image only (map items)
                updateImgOffsets();
                pxDown = e.clientX - img.scrolledLeft;
                var pxY = e.clientY - img.scrolledTop;
                if (mouseIsDown === false
                && isWithin(chr.left,pxDown,chr.right) && isWithin(chr.top,pxY,chr.bottom)) {
                    mouseIsDown = true;
                    mouseHasMoved = false;

                    $(document).on('mousemove',chromMove);
                    $(document).on( 'mouseup', chromUp);
                    hiliteShow(pxDown,pxDown);
                    return false;
                }
            });
        }
    }

    function chromMove(e)
    {   // If mouse was down, determine if dragged, then show hilite
        if ( mouseIsDown ) {
            var pxX = e.clientX - img.scrolledLeft;
            var relativeX = (pxX - pxDown);
            if (mouseHasMoved || (mouseHasMoved === false && Math.abs(relativeX) > 2)) {
                mouseHasMoved = true;
                if (isWithin(chr.left,pxX,chr.right))
                    hiliteShow(pxDown,pxX);
                else if (pxX < chr.left)
                    hiliteShow(pxDown,chr.left);
                else
                    hiliteShow(pxDown,chr.right);
            }
        }
    }
    function chromUp(e)
    {   // If mouse was down, handle final selection
        $(document).off('mousemove',chromMove);
        $(document).off('mouseup',chromUp);
        chromMove(e); // Just in case
        if (mouseIsDown) {
            updateImgOffsets();
            var bands;
            var pxUp = e.clientX - img.scrolledLeft;
            var pxY  = e.clientY - img.scrolledTop;
            if (isWithin(0,pxY,img.height)) {  // within vertical range or else cancel
                var selRange = { beg: -1, end: -1, width: -1 };
                var dontAsk = true;

                if (e.ctrlKey) {
                    bands = findCytoBand(pxDown,pxUp);
                    if (bands.end > -1) {
                        pxDown = bands.left;
                        pxUp   = bands.right;
                        mouseHasMoved = true;
                        dontAsk = false;
                        selRange.beg = bands.beg;
                        selRange.end = bands.end;
                        hiliteShow(pxDown,pxUp);
                    }
                }
                else if (mouseHasMoved) {
                    // bounded by chrom dimensions: but must remain within image!
                    if (isWithin(-20,pxUp,chr.left)) 
                        pxUp = chr.left;
                    if (isWithin(chr.right,pxUp,img.width + 20))
                        pxUp = chr.right;

                    if ( isWithin(chr.left,pxUp,chr.right+1) ) {

                        selRange.beg = convertToBases(pxDown);
                        selRange.end = convertToBases(pxUp);

                        if (Math.abs(selRange.end - selRange.beg) < 20)
                            mouseHasMoved = false; // Drag so small: treat as simple click
                        else
                            dontAsk = false;
                    }
                }
                if (mouseHasMoved === false) { // Not else because small drag turns this off

                    hiliteShow(pxUp,pxUp);
                    var curWidth = hgTracks.winEnd - hgTracks.winStart;
                    // Notice that beg is based upon up position
                    selRange.beg = convertToBases(pxUp) - Math.round(curWidth/2); 
                    selRange.end  = selRange.beg + curWidth;
                }
                if (selRange.end > -1) {
                    // prompt, then submit for new position
                    selRange = rangeNormalizeToChrom(selRange,chr);
                    if (mouseHasMoved === false) { // Update highlight by converting bp back to pix
                        pxDown = convertFromBases(selRange.beg);
                        pxUp = convertFromBases(selRange.end);
                        hiliteShow(pxDown,pxUp);
                    }
                    //if ((selRange.end - selRange.beg) < 50000)
                    //    dontAsk = true;
                    if (dontAsk
                    || confirm("Jump to new position:\n\n"+chr.name+":"+commify(selRange.beg)+
                               "-"+commify(selRange.end)+" size:"+commify(selRange.width)) ) {
                        genomePos.setByCoordinates(chr.name, selRange.beg, selRange.end);
                        // Stop the presses :0)
                        $('area.cytoBand').on("mousedown",  function(e) { return false; });
                        if (imageV2.backSupport) {
                            imageV2.navigateInPlace("db=" + getDb() + "&position=" +
                                    encodeURIComponent(genomePos.get().replace(/,/g,'')) + 
                                    "&findNearest=1",null,true);
                            hiliteCancel();
                        } else
                            document.TrackHeaderForm.submit();
                        return true; // Make sure the setTimeout below is not called.
                    }
                }
            }
            hiliteCancel();
            setTimeout(posting.allowMapClicks,50);
        }
        mouseIsDown = false;
        mouseHasMoved = false;
    }

    function isWithin(beg,here,end)
    {   // Simple utility
        return ( beg <= here && here < end );
    }
    function convertToBases(pxX)
    {   // Simple utility to convert pix to bases
        var offset = (pxX - chr.left)/chr.width;
        if (chr.reverse)
            offset = 1 - offset;
        return Math.round(offset * chr.size);
    }
    function convertFromBases(bases)
    {   // Simple utility to convert bases to pix
        var offset = bases/chr.size;
        if (chr.reverse)
            offset = 1 - offset;
        return Math.round(offset * chr.width) + chr.left;
    }

    function findDimensions()
    {   // Called at init: determine the dimensions of chrom from 'cytoband' map items
        var lastX = -1;
        $('area.cytoBand').each(function(ix) {
            var loc = this.coords.split(",");
            if (loc.length === 4) {
                var myLeft  = parseInt(loc[0]);
                var myRight = parseInt(loc[2]);
                if (chr.top === -1) {
                    chr.left   = myLeft;
                    chr.right  = myRight;
                    chr.top    = parseInt(loc[1]);
                    chr.bottom = parseInt(loc[3]);
                } else {
                    if (chr.left  > myLeft)
                        chr.left  = myLeft;
                    if (chr.right < parseInt(loc[2]))
                        chr.right = parseInt(loc[2]);
                }

                let title = this.getAttribute("data-tooltip") || this.getAttribute("title");
                var range = title.substr(title.lastIndexOf(':')+1);
                var pos = range.split('-');
                if (pos.length === 2) {
                    if (chr.name.length === 0) {
                        chr.beg = parseInt(pos[0]);
                        //chr.end = parseInt(pos[1]);
                        chr.name = title.substring(title.lastIndexOf(' ')+1,
                                                        title.lastIndexOf(':'));
                    } else {
                        if (chr.beg > parseInt(pos[0]))
                            chr.beg = parseInt(pos[0]);
                    }
                    if (chr.end < parseInt(pos[1])) {
                        chr.end = parseInt(pos[1]);
                        if (lastX === -1)
                            lastX = myRight;
                        else if (lastX > myRight)
                            chr.reverse = true;  // end is advancing, but X is not, so reverse
                    } else if (lastX !== -1 && lastX < myRight)
                        chr.reverse = true;      // end is not advancing, but X is, so reverse

                }
                $(this).css( 'cursor', 'text');
                $(this).attr("href","");
            }
        });
        chr.size  = (chr.end   - chr.beg );
        chr.width = (chr.right - chr.left);
    }

    function findCytoBand(pxDown,pxUp)
    {   // Called when mouseup and ctrl: Find the bounding cytoband dimensions (in pix and bases)
        var cyto = { left: -1, right: -1, beg: -1, end: -1 };
        $('area.cytoBand').each(function(ix) {
            var loc = this.coords.split(",");
            if (loc.length === 4) {
                var myLeft  = parseInt(loc[0]);
                var myRight = parseInt(loc[2]);
                var range;
                var pos;
                if (cyto.left === -1 || cyto.left > myLeft) {
                    if ( isWithin(myLeft,pxDown,myRight) || isWithin(myLeft,pxUp,myRight) ) {
                        cyto.left  = myLeft;
                        range = this.title.substr(this.title.lastIndexOf(':')+1);
                        pos = range.split('-');
                        if (pos.length === 2) {
                            cyto.beg  = (chr.reverse ? parseInt(pos[1]) : parseInt(pos[0]));
                        }
                    }
                }
                if (cyto.right === -1 || cyto.right < myRight) {
                    if ( isWithin(myLeft,pxDown,myRight) || isWithin(myLeft,pxUp,myRight) ) {
                        cyto.right = myRight;
                        range = this.title.substr(this.title.lastIndexOf(':')+1);
                        pos = range.split('-');
                        if (pos.length === 2) {
                            cyto.end  = (chr.reverse ? parseInt(pos[0]) : parseInt(pos[1]));
                        }
                    }
                }
            }
        });
        return cyto;
    }
    function rangeNormalizeToChrom(selection,chrom)
    {   // Called before presenting or using base range: make sure chrom selection
        // is within chrom range
        if (selection.end < selection.beg) {
            var tmp = selection.end;
            selection.end = selection.beg;
            selection.beg = tmp;
        }
        selection.width = (selection.end - selection.beg);
        selection.beg += 1;
        if (selection.beg < chrom.beg) {
            selection.beg = chrom.beg;
            selection.end = chrom.beg + selection.width;
        }
        if (selection.end > chrom.end) {
            selection.end = chrom.end;
            selection.beg = chrom.end - selection.width;
            if (selection.beg < chrom.beg) { // spans whole chrom
                selection.width = (selection.end - chrom.beg);
                selection.beg = chrom.beg + 1;
            }
        }
        return selection;
    }

    function hiliteShow(down,cur)
    {   // Called on mousemove, mouseup: set drag hilite dimensions
        var topY = img.top;
        var high = img.height;
        var begX = -1;
        var wide = -1;
        if (cur < down) {
            begX = cur + img.left;
            wide = (down - cur);
        } else {
            begX = down + img.left;
            wide = (cur - down);
        }
        $(hilite).css({ left: begX + 'px', width: wide + 'px', top: topY + 'px',
                        height: high + 'px', display:'' });
        $(hilite).show();
    }
    function hiliteCancel(left,width,top,height)
    {   // Called on mouseup: Make green drag hilite disappear when no longer wanted
        $(hilite).hide();
        $(hilite).css({ left: '0px', width: '0px', top: '0px', height: '0px' });
    }

    function hiliteSetup()
    {   // Called on init: setup of drag region hilite (but don't show yet)
        if (hilite === null) {  // setup only once
            hilite = jQuery("<div id='chrHi'></div>");
            $(hilite).css({ backgroundColor: 'green', opacity: 0.4, borderStyle: 'solid',
                            borderWidth: '1px', bordercolor: '#0000FF' });
            $(hilite).css({ display: 'none', position: 'absolute', overflow: 'hidden', zIndex: 1 });
            jQuery($(chrImg).parents('body')).append($(hilite));
        }
        return hilite;
    }

    function updateImgOffsets()
    {   // Called on mousedown: Gets the current offsets
        var offs = $(chrImg).offset();
        img.top  = Math.round(offs.top );
        img.left = Math.round(offs.left);
        img.scrolledTop  = img.top  - $("body").scrollTop();
        img.scrolledLeft = img.left - $("body").scrollLeft();
        if (theClient.isIePre11()) {
            img.height = $(chrImg).outerHeight();
            img.width  = $(chrImg).outerWidth();
        } else {
            img.height = $(chrImg).height();
            img.width  = $(chrImg).width();
        }
        return img;
    }
});
};



  //////////////////////////
 //// Drag Scroll code ////
//////////////////////////
jQuery.fn.panImages = function(){
    // globals across all panImages
    genomePos.original = genomePos.getOriginalPos(); // redundant but makes certain original is set.
    var leftLimit   = hgTracks.imgBoxLeftLabel * -1;
    var rightLimit  = (hgTracks.imgBoxPortalWidth - hgTracks.imgBoxWidth + leftLimit);
    var only1xScrolling = ((hgTracks.imgBoxWidth - hgTracks.imgBoxPortalWidth) === 0);
    var prevX       = (hgTracks.imgBoxPortalOffsetX + hgTracks.imgBoxLeftLabel) * -1;
    var portalWidth = 0;
    var portalAbsoluteX = 0;
    var savedPosition;
    var highlightAreas  = null; // Used to ensure dragSelect highlight will scroll.
    // quickLift draws its difference lines up into the center labels, but center labels do
    // not scroll with the data.  Rather than leave the lines standing still over an image
    // that is moving underneath them, these slices are swapped for a text stand-in of the
    // center label (written by hgTracks) while the image is being dragged.
    var cntrLabLines    = null;

    function cntrLabDragSwap(dragging) {
        if (cntrLabLines === null || cntrLabLines.length === 0)
            return;
        cntrLabLines.css( {'display': (dragging ? 'none' : '')} );
        cntrLabLines.siblings('.cntrLabStandIn').css( {'display': (dragging ? 'block':'none')});
    }

    this.each(function(){

    var pic;
    var pan;

    if ( $(this).is("img") ) {
        pan = $(this).parent("div");
        pic = $(this);
    }
    else if ( $(this).is("div.scroller")  ) {
        pan = $(this);
        pic = $(this).children("img#panImg"); // Get the real pic
    }

    if (!pan || !pic) {
        throw "Not a div with child image! 'panImages' can only be used with divs contain images.";
    }

    // globals across all panImages
    portalWidth     = $(pan).width();
    portalAbsoluteX = $(pan).offset().left;
    // globals to one panImage
    var newX        = 0;
    var mouseDownX  = 0;
    var mouseIsDown = false;
    var beyondImage = false;
    var atEdge      = false;

    initialize();

    function initialize(){

        $(pan).parents('td.tdData').on("mousemove", function(e) {
            if (e.shiftKey)
                $(this).css('cursor',"crosshair");  // shift-dragZoom
            else if ( theClient.isIePre11() )     // IE will override map item cursors if this gets set
                $(this).css('cursor',"");  // normal pointer when not over clickable item
        });

        panAdjustHeight(prevX);

        pan.on("mousedown", function(e){
             if (e.which > 1 || e.button > 1 || e.shiftKey || e.metaKey || e.altKey || e.ctrlKey)
                 return true;
            if (mouseIsDown === false) {
                if (rightClick.menu) {
                    rightClick.menu.hide();
                }
                mouseIsDown = true;
                mouseDownX = e.clientX;
                highlightAreas = $('.highlightItem');
                // quickLift lines in center labels.  ':visible' so that turning center
                // labels off leaves drag scrolling exactly as it was.
                cntrLabLines = $('img.cntrLabLines:visible');
                atEdge = (!beyondImage && (prevX >= leftLimit || prevX <= rightLimit));
                $(document).on('mousemove',panner);
                $(document).on('mouseup', panMouseUp);  // Will exec only once
                return false;
            }
        });
    }

    function panner(e) {
        //if (!e) e = window.event;
        if ( mouseIsDown ) {
            var relativeX = (e.clientX - mouseDownX);

            if (relativeX !== 0) {
                if (posting.mapClicksAllowed()) {
                    // need to throw up a z-index div.  Wait mask?
                    savedPosition = genomePos.get();
                    dragMaskShow();
                    posting.blockMapClicks();
                }
                var decelerator = 1;
                //var wingSize    = 1000; // 0 stops the scroll at the edges.
                // Remeber that offsetX (prevX) is negative
                newX = prevX + relativeX;
                if ( newX >= leftLimit ) { // scrolled all the way to the left
                    if (atEdge) {  // Do not drag straight off edge.  Force second drag
                        beyondImage = true;
                        newX = leftLimit + (newX - leftLimit)/decelerator;// slower
                        //if (newX >= leftLimit + wingSize) // Don't go too far over the edge!
                        //    newX =  leftLimit + wingSize;
                    } else
                        newX = leftLimit;

                } else if ( newX < rightLimit ) { // scrolled all the way to the right
                    if (atEdge) {  // Do not drag straight off edge.  Force second drag
                        beyondImage = true;
                        newX = rightLimit - (rightLimit - newX)/decelerator;// slower
                        //if (newX < rightLimit - wingSize) // Don't go too far over the edge!
                        //    newX = rightLimit - wingSize;
                    } else
                        newX = rightLimit;

                } else if (newX >= rightLimit && newX < leftLimit)
                    beyondImage = false; // could have scrolled back without mouse up

                posStatus = panUpdatePosition(newX,true);
                newX = posStatus.newX;
                // do not update highlights if we are at the end of a chromsome
                if (!posStatus.isOutsideChrom)
                    scrollHighlight(relativeX);

                cntrLabDragSwap(true);  // center label lines can't scroll: use the text
                var nowPos = newX.toString() + "px";
                $(".panImg").css( {'left': nowPos });
                $('.tdData').css( {'backgroundPosition': nowPos } );
                if (!only1xScrolling)
                    panAdjustHeight(newX);  // Will dynamically resize image while scrolling.
            }
        }
    }
    function panMouseUp(e) {  // Must be a separate function instead of pan.mouseup event.
        //if (!e) e = window.event;
        if (mouseIsDown) {

            dragMaskClear();
            $(document).off('mousemove',panner);
            $(document).off('mouseup',panMouseUp);
            mouseIsDown = false;
            // timeout incase the dragSelect.selectEnd was over a map item. select takes precedence.
            setTimeout(posting.allowMapClicks,50); 

            // Outside image?  Then abandon.
            var curY = e.pageY;
            var imgTbl = $('#imgTbl');
            var north = $(imgTbl).offset().top;
            var south = north + $(imgTbl).height();
            if (curY < north || curY > south) {
                atEdge = false;
                beyondImage = false;
                if (savedPosition)
                    genomePos.set(savedPosition);
                var oldPos = prevX.toString() + "px";
                $(".panImg").css( {'left': oldPos });
                $('.tdData').css( {'backgroundPosition': oldPos } );
                cntrLabDragSwap(false);  // image is back where it started, lines line up
                if (highlightAreas)
                    imageV2.drawHighlights();
                return true;
            }

            // Do we need to fetch anything?
            if (beyondImage) {
                if (imageV2.inPlaceUpdate) {
                    var pos = parsePosition(genomePos.get());
                    imageV2.navigateInPlace("db=" + getDb() + "&position=" +
                            encodeURIComponent(pos.chrom + ":" + pos.start + "-" + pos.end),
                            null, true);
                } else {
                    document.TrackHeaderForm.submit();
                }
                return true; // Make sure the setTimeout below is not called.
            }

            // Just a normal scroll within a >1X image
            if (prevX !== newX) {
                prevX = newX;
                if (!only1xScrolling) {
                    //panAdjustHeight(newX); // Will resize image AFTER scrolling.
                    // Important, since AJAX could lead to reinit after this within bounds scroll
                    hgTracks.imgBoxPortalOffsetX = (prevX * -1) - hgTracks.imgBoxLeftLabel;
                    hgTracks.imgBoxPortalLeft = newX.toString() + "px";
                }
                // No new image is coming, but the center label slices didn't move with the
                // data, so the quickLift lines hidden above can only come back in the right
                // place with a redraw.  Ask for one.
                if (cntrLabLines && cntrLabLines.length > 0) {
                    if (imageV2.inPlaceUpdate) {
                        var newPos = parsePosition(genomePos.get());
                        imageV2.navigateInPlace("db=" + getDb() + "&position=" +
                                encodeURIComponent(newPos.chrom + ":" + newPos.start + "-" +
                                                   newPos.end), null, true);
                    } else
                        cntrLabDragSwap(false);
                }
            } else
                cntrLabDragSwap(false);  // drag ended where it started, nothing moved
        }
    }
    });  // end of this.each(function(){

    function panUpdatePosition(newOffsetX,bounded)
    {
        // Updates the 'position/search" display with change due to panning
        var closedPortalStart = hgTracks.imgBoxPortalStart + 1;   // Correction for half open
        var portalWidthBases = hgTracks.imgBoxPortalEnd - closedPortalStart;
        var portalScrolledX  = hgTracks.imgBoxPortalOffsetX+hgTracks.imgBoxLeftLabel + newOffsetX;
        var recalculate = false;

        var newPortalStart = 0;
        if (hgTracks.revCmplDisp)
            newPortalStart = closedPortalStart +     // As offset goes down, so do bases seen.
                                Math.round(portalScrolledX*hgTracks.imgBoxBasesPerPixel);
        else
            newPortalStart = closedPortalStart -     // As offset goes down, bases seen goes up!
                                Math.round(portalScrolledX*hgTracks.imgBoxBasesPerPixel);
        if (newPortalStart < hgTracks.chromStart && bounded) {     // Stay within bounds
            newPortalStart = hgTracks.chromStart;
            recalculate = true;
        }
        var newPortalEnd = newPortalStart + portalWidthBases;
        if (newPortalEnd > hgTracks.chromEnd && bounded) {
            newPortalEnd = hgTracks.chromEnd;
            newPortalStart = newPortalEnd - portalWidthBases;
            recalculate = true;
        }
        if (newPortalStart > 0) {
            var newPos = hgTracks.chromName + ":" + newPortalStart + "-" + newPortalEnd;
            genomePos.set(newPos); // no need to change the size
        }
        if (recalculate && hgTracks.imgBoxBasesPerPixel > 0) { 
            // Need to recalculate X for bounding drag
            portalScrolledX = (closedPortalStart - newPortalStart) / hgTracks.imgBoxBasesPerPixel;
            newOffsetX = portalScrolledX - (hgTracks.imgBoxPortalOffsetX+hgTracks.imgBoxLeftLabel);
        }

        if (typeof (igv) !== "undefined") {
           igv.updateIgvStartPosition(newPortalStart);
        }


        ret = {};
        ret.newX = newOffsetX;
        ret.isOutsideChrom = recalculate;
        return ret;
    }
    function mapTopAndBottom(mapName,east,west)
    {
    // Find the top and bottom px given left and right boundaries
        var mapPortal = { top: -10, bottom: -10 };
        var items = $("map[name='"+mapName+"']").children();
        if ($(items).length>0) {
            $(items).each(function(t) {
                var loc = this.coords.split(",");
                var aleft   = parseInt(loc[0]);
                var aright  = parseInt(loc[2]);
                if (aleft < west && aright >= east) {
                    var atop    = parseInt(loc[1]);
                    var abottom = parseInt(loc[3]);
                    if (mapPortal.top    < 0 ) {
                        mapPortal.top    = atop;
                        mapPortal.bottom = abottom;
                    } else if (mapPortal.top > atop) {
                            mapPortal.top = atop;
                    } else if (mapPortal.bottom < abottom) {
                            mapPortal.bottom = abottom;
                    }
                }
            });
        }
        return mapPortal;
    }
    function panAdjustHeight(newOffsetX) {
        // Adjust the height of the track data images so that bed items scrolled off screen
        // do not waste vertical real estate

        // Is the > 1x?
        if (only1xScrolling)
            return;

        var east = newOffsetX * -1;
        var west = east + portalWidth;
        $(".panImg").each(function(t) {
            var mapid  = this.id.replace('img_','map_');
            var hDiv   = $(this).parent();
            var north  = parseInt($(this).css("top")) * -1;
            var south  = north + $(hDiv).height();

            var mapPortal = mapTopAndBottom(mapid,east,west);
            if (mapPortal.top > 0) {
                var topdif = Math.abs(mapPortal.top - north);
                var botdif = Math.abs(mapPortal.bottom - south);
                if (topdif > 2 || botdif > 2) {
                    $(hDiv).height( mapPortal.bottom - mapPortal.top );
                    north = mapPortal.top * -1;
                    $(this).css( {'top': north.toString() + "px" });

                    // Need to adjust side label height as well!
                    var imgId = this.id.split("_");
                    var titlePx = 0;
                    var center = $("#img_center_"+imgId[2]);
                    if (center.length > 0) {
                        titlePx = $(center).parent().height();
                        north += titlePx;
                    }
                    var side = $("#img_side_"+imgId[2]);
                    if (side.length > 0) {
                        $(side).parent().height( mapPortal.bottom - mapPortal.top + titlePx);
                        $(side).css( {'top': north.toString() + "px" });
                    }
                    var btn = $("#p_btn_"+imgId[2]);
                    if (btn.length > 0) {
                        $(btn).height( mapPortal.bottom - mapPortal.top + titlePx);
                    } else {
                        btn = $("#img_btn_"+imgId[2]);
                        if (btn.length > 0) {
                            $(btn).parent().height( mapPortal.bottom - mapPortal.top + titlePx);
                            $(btn).css( {'top': top.toString() + "px" });
                        }
                    }
                }
            }
        });
        dragMaskResize();  // Resizes the dragMask to match current image size
    }

    function dragMaskShow() 
    {   // Sets up the dragMask to show grabbing cursor within image
        // and not allowed north and south of image
        var imgTbl = $('#imgTbl');
        // Find or create the waitMask (which masks the whole page)
        var dragMask = normed($('div#dragMask'));
        if (!dragMask) {
            $("body").prepend("<div id='dragMask' class='waitMask'></div>");
            dragMask = $('div#dragMask');
        }

        $('body').css('cursor','not-allowed');
        $(dragMask).css('cursor',"url(../images/grabbing.cur),w-resize");
        $(dragMask).css({opacity:0.0,display:'block',
                        top: $(imgTbl).position().top.toString() + 'px',
                        height: $(imgTbl).height().toString() + 'px' });
    }

    function dragMaskResize() 
    {   // Resizes dragMask (called when image is dynamically resized in >1x scrolling)
        var imgTbl = $('#imgTbl');
        // Find or create the waitMask (which masks the whole page)
        var dragMask = normed($('div#dragMask'));
        if (dragMask) {
            $(dragMask).height( $(imgTbl).height() );
        }
    }

    function dragMaskClear() {        // Clears the dragMask
        $('body').css('cursor','auto');
        var  dragMask = normed($('#dragMask'));
        if (dragMask)
            $(dragMask).hide();
    }

    function scrollHighlight(relativeX) 
    // Scrolls the highlight region if one exists
    {        
        if (highlightAreas) {
            for (i=0; i<highlightAreas.length; i++) {
                highlightArea = highlightAreas[i];
                // Best to have a left and right, then min/max the edges, then set width
                var hiOffset = $(highlightArea).offset();
                var hiDefinedLeft  = $(highlightArea).data('leftPixels');
                var hiDefinedWidth = $(highlightArea).data('widthPixels');
                hiOffset.left = Math.max(hiDefinedLeft + relativeX,
                                         portalAbsoluteX);
                var right     = Math.min(hiDefinedLeft + hiDefinedWidth + relativeX,
                                         portalAbsoluteX + portalWidth);
                var newWidth = Math.max(right - hiOffset.left,0);
                if (hiDefinedWidth !== newWidth)
                    $(highlightArea).width(newWidth);
                $(highlightArea).offset(hiOffset);
            }
        }
    }

};

function removeTrackFromVisibleGroup(track, skipReflow) {
/* When a track has been hidden by the user, remove its select and label from
 * the visible tracks group.  With skipReflow the caller lays the group out
 * again itself, once for many removals.  Returns true if a cell was removed. */
    let rec = document.querySelector("[id^='visible-'] [data-track=\"" + track + "\"]");
    if (!rec)
        return false;
    rec.parentElement.remove();
    if (!skipReflow)
        reflowVisibleGroup();
    return true;
}

function reflowVisibleGroup() {
/* Removing cells leaves the rows of the visible tracks group ragged, so lay the remaining
 * cells out again, row by row, with as many columns as the other groups have */
    let rows = Array.from(document.querySelectorAll("tr[id^='visible-']"));
    if (rows.length === 0)
        return;
    let cols = 1;
    for (let td of document.querySelectorAll("td.trackLabelTd"))
        cols = Math.max(cols, td.parentElement.querySelectorAll(":scope > td.trackLabelTd").length);
    let cells = [];
    for (let row of rows)
        cells.push(...row.querySelectorAll(":scope > td"));
    cells.forEach((cell, i) => rows[Math.floor(i / cols)].appendChild(cell));
    let usedRows = Math.max(1, Math.ceil(cells.length / cols));
    for (let row of rows.slice(usedRows))
        row.remove();
}

function addTrackToVisibleGroup(track) {
/* When a hidden track has been turned on, copy its select and label from its
 * own group into the visible tracks group */
    let visibleRows = document.querySelectorAll("tr[id^='visible-']");
    if (visibleRows.length === 0)
        return;
    if (document.querySelector("[id^='visible-'] [data-track=\"" + track + "\"]"))
        return;
    let link = document.querySelector("tr:not([id^='visible-']) a.trackLink[data-track=\"" +
                                      track + "\"]");
    let cell = link ? link.closest("td") : null;
    if (!cell)
        return;
    let copy = $(cell).clone(true)[0];  // true keeps the vis select's change handler
    let lastRow = visibleRows[visibleRows.length - 1];
    // the group's header spans the full width of the grid
    let header = document.querySelector("th.visibleTracksToggleBar");
    let columns = header ? header.colSpan : visibleRows[0].cells.length;
    let filler = lastRow.querySelector("td:not(.trackLabelTd)");
    if (filler) {
        filler.replaceWith(copy);
    } else if (lastRow.cells.length < columns) {
        lastRow.appendChild(copy);
    } else {
        let newRow = lastRow.cloneNode(false);
        newRow.id = "visible-added-" + track;
        newRow.appendChild(copy);
        lastRow.after(newRow);
    }
}

  ///////////////////////////////////////
 //// rightClick (aka context menu) ////
///////////////////////////////////////
var rightClick = {

    menu: null,
    selectedMenuItem: null,   // currently choosen context menu item (via context menu).
    pinnedTrack:      null,   // id of the track pinned to the top of the window, or null
    currentMapItem:   null,
    supportZoomCodon: true,  // add zoom to exon and zoom to codon to right click menu
    clickedHighlightIdx : null,  // the index (0,1,...) of the highlight item that overlaps the last right-click

    moveTo : function(id, topOrBottom) {
        /* move a track to either "top" or "bottom" position */
        let newPos = "0.5";
        if (hgTracks.trackDb[0]!=="ruler")
            newPos = 0;

        if (topOrBottom==="bottom") {
            newPos = String(parseInt($(".imgOrd").last().attr("abbr"))+1);
        }

        let trEl = $(document.getElementById('tr_' + id));
        trEl.attr('abbr', newPos);

        dragReorder.sort($("#imgTbl"));
        dragReorder.setOrder($("#imgTbl"));
    },
    hideLegends : function() {
        /* if no pliBy track is shown, hide the pli legend */
        hasPliTracks = false;
        for (var trDomEl of $(".imgOrd")){
            var trackName = trDomEl.id.split("_")[1];
            if (trackName.startsWith("pliBy"))
                hasPliTracks = true;
        }
        if (!hasPliTracks)
            $("#gnomadColorKeyLegend").hide();
    },
    hideTracks: function (ids, keepTracks)
        /* Hide a list of tracks, in the image and in the cart. A superTrack or composite that would be
         * left with nothing in the image is hidden itself instead of its children, so it does not stay
         * switched on with nothing to show. If keepTracks is given, also hide everything else in the
         * visible tracks group that is not in keepTracks. */
    {
        var cartVars = [];
        var cartVals = [];
        var plan = tdbHidePlan(hgTracks.trackDb, ids);

        for (var parent in plan.parents) {
            for (var childName of plan.parents[parent]) {
                $(document.getElementById('tr_' + childName)).remove();
                // a subtrack's own visibility, e.g. set by a search hit, would turn the composite
                // back on at the next page load (cartTdbTreeReshapeIfNeeded), so remove it
                if (tdbIsSubtrack(hgTracks.trackDb[childName])) {
                    cartVars.push(childName);
                    cartVals.push('[]');
                }
                delete hgTracks.trackDb[childName]; // for the next right-click
            }
            cartVars.push(parent);
            cartVals.push('hide');  // need to explicitely set to "hide", not "[]", to hide the default tracks
            vis.update(parent, 'hide');
            removeTrackFromVisibleGroup(parent);
        }

        for (var id of plan.tracks) {
            cartHideAnyTrack(id, cartVars, cartVals);
            vis.update(id, 'hide');  // set its dropdown in the track list below the image too
            $(document.getElementById('tr_' + id)).remove();
            removeTrackFromVisibleGroup(id);
            delete hgTracks.trackDb[id]; // for the next right-click
        }
        rightClick.hideLegends();

        // tracks that are on but have nothing in the image, e.g. an empty composite with
        // hideEmptySubtracks, are not in hgTracks.trackDb, only in the visible tracks group
        if (keepTracks) {
            for (var el of document.querySelectorAll("[id^='visible-'] [data-track]")) {
                var visName = el.dataset.track;
                if (keepTracks.includes(visName))
                    continue;
                cartVars.push(visName);
                cartVals.push('hide');
                vis.update(visName, 'hide');
                removeTrackFromVisibleGroup(visName);
            }
        }

        imageV2.afterImgChange(true);
        cart.setVars( cartVars, cartVals );
    },

    hideOthers: function (id) {
        /* hide all tracks but 'id'. Hide parents of composites/folders, rather than their children */
        var keepTracks = [id, "ruler"].concat(tdbAncestors(hgTracks.trackDb[id]));

        var hideList = [];
        for (var otherId in hgTracks.trackDb) {
            if (otherId===id || otherId==="ruler")
                continue;

            hideList.push(otherId);
        }
        rightClick.hideTracks(hideList, keepTracks);
    },
    makeMapItem: function (id)
    {   // Create a dummy mapItem on the fly
        // (for objects that don't have corresponding entry in the map).
        if (id && id.length > 0 && hgTracks.trackDb) {
            var title;
            var rec = hgTracks.trackDb[id];
            if (rec) {
                title = rec.shortLabel;
            } else {
                title = id;
            }
            return {id: id, title: "configure " + title};
        } else {
            return null;
        }
    },

    findMapItem: function (e)
    {   // Find mapItem for given event; returns item object or null if none found.

        if (rightClick.currentMapItem) {
            return rightClick.currentMapItem;
        }

        // rightClick for non-map items that can be resolved to their parent tr and
        // then trackName (e.g. items in gray bar)
        var tr = $( e.target ).parents('tr.imgOrd');
        if ($(tr).length === 1) {
            var a = /tr_(.*)/.exec($(tr).attr('id'));  // voodoo
            if (a && a[1]) {
                var id = a[1];
                return rightClick.makeMapItem(id);
            }
        }
        return null;
    },

    windowOpenFailedMsg: function ()
    {
        warn("Your web browser prevented us from opening a new window.\n\n" +
             "Please change your browser settings to allow pop-up windows from " +
             document.domain + ".");
    },

    handleZoomCodon: function (response, status)
    {
        var json = JSON.parse(response);
        if (json.pos) {
            imageV2.navigateInPlace("db=" + getDb() + "&position="+json.pos);
        } else {
            alert(json.error);
        }
    },

    handleViewImg: function (response, status)
    {   // handles view image response, which must get new image without imageV2 gimmickery
        jQuery('body').css('cursor', '');
        var str = "<IMG[^>]*SRC='([^']+)'";
        var reg = new RegExp(str);
        var a = reg.exec(response);
        if (a && a[1]) {
            if ( ! window.open(a[1]) ) {
                rightClick.windowOpenFailedMsg();
            }
            return;
        }
        warn("Couldn't parse out img src");
    },

    myPrompt: function (msg, callback)
    {   // replacement for prompt; avoids misleading/confusing security warnings which are caused
        // by prompt in IE 7+.   Callback is called if user presses "OK".
        $("body").append("<div id = 'myPrompt'><div id='dialog' title='Basic dialog'><form>" +
                            msg + "<input id='myPromptText' value=''></form>");
        $('#myPromptText').on('keypress', function(e) {
            if (e.which === 13) {  // listens for return key
                e.preventDefault();   // prevents return from also submitting whole form
                $("#myPrompt").dialog("close");
                callback($("#myPromptText").val());
            }
        });
        $("#myPrompt").dialog({
                                modal: true,
                                closeOnEscape: true,
                                buttons: { "OK": function() {
                                                    var myPromptText = $("#myPromptText").val();
                                                    $(this).dialog("close");
                                                    callback(myPromptText);
                                                }
                                        }
                            });
    },

    hit: function (menuItemClicked, menuObject, cmd, args)
    {
        setTimeout( function() {
                        rightClick.hitFinish(menuItemClicked, menuObject, cmd, args);
                    }, 1);
    },

    hitFinish: function (menuItemClicked, menuObject, cmd, args)
    {   // dispatcher for context menu hits
        var id = rightClick.selectedMenuItem.id;
        var url = null;  // TODO: Break this giant routine with shared vars into some sub-functions
        var href = null;
        var rec = null;
        var row = null;
        var rows = null;
        var selectUpdated = null;
                function mySuccess() {}
        if (menuObject.shown) {
            // warn("Spinning: menu is still shown");
            setTimeout(function() { rightClick.hitFinish(menuItemClicked, menuObject, cmd, args); }, 10);
            return;
        }
        if (cmd === 'selectWholeGene' || cmd === 'getDna' || cmd === 'highlightItem' ||
                cmd === 'highlightThisRegion' || cmd === 'annotateItem') {
                // bring whole gene into view or redirect to DNA screen.
                let href = rightClick.selectedMenuItem.href;
                let url = URL.parse(rightClick.selectedMenuItem.href);
                let chrom = url.searchParams.get('hgg_chrom');
                if (!chrom)
                    chrom = url.searchParams.get('c');
                let chromStart = url.searchParams.get('hgg_start');
                if (!chromStart)
                    chromStart = url.searchParams.get('o');
                let chromEnd = url.searchParams.get('hgg_end');
                if (!chromEnd)
                    chromEnd = url.searchParams.get('t');
                chromStart = parseInt(chromStart) + 1;
                chromEnd = parseInt(chromEnd);
                // Many links leave out the chrom (b/c it's in the server side cart as "c")
                // var chrom = hgTracks.chromName; // This is no longer acceptable
                // with multi-window capability drawing multiple positions on multiple chroms.
                if (!chrom || chrom.length === 0 || !chromStart || !chromEnd) {// 1-based chromStart
                    warn("couldn't parse out genomic coordinates");
                } else {
                    if (cmd === 'getDna') {
                        // NOTE: this should be shared with URL generation for getDna blue bar menu
                        url = "../cgi-bin/hgc?g=getDna&i=mixed&c=" + chrom;
                        url += "&l=" + (chromStart - 1) + "&r=" + chromEnd;
                        url += "&db=" + getDb() + "&hgsid=" + getHgsid();
                        if ( ! window.open(url) ) {
                            rightClick.windowOpenFailedMsg();
                        }
                    } else if (cmd === 'highlightItem') {
                        if (hgTracks.windows && !hgTracks.virtualSingleChrom) {
                            // orig way only worked if the entire item was visible in the windows.
                            //var result = genomePos.chromToVirtChrom(chrom, parseInt(chromStart-1), parseInt(chromEnd));

                            var result = genomePos.convertChromPosToVirtCoords(chrom, parseInt(chromStart-1), parseInt(chromEnd));

                            if (result.chromStart != -1)
                                {
                                var newPos2 = hgTracks.chromName+":"+(result.chromStart+1)+"-"+result.chromEnd;
                                dragSelect.highlightThisRegion(newPos2, true);
                                }

                        } else if (hgTracks.inMultiRegionSpace) {
                            // In a multi-region space the link carries the item's SOURCE
                            // position, which is what the cart holds.  Only the server can
                            // place it on the synthetic image, so add it to the cart with
                            // the redraw request and let the redraw draw it.  refs #37788
                            var srcHighlight = makeHighlightString(getDb(), chrom, chromStart,
                                                                   chromEnd, dragSelect.loadHlColor());
                            var hlList = hgTracks.highlight ? hgTracks.highlight + "|" + srcHighlight
                                                            : srcHighlight;
                            imageV2.navigateInPlace("highlight=" + encodeURIComponent(hlList), null, true);
                        } else {
                            var newChrom = hgTracks.chromName;
                            if (hgTracks.windows && hgTracks.virtualSingleChrom) {
                                newChrom = hgTracks.windows[0].chromName;
                            }
                            var newPos3 = newChrom+":"+(parseInt(chromStart))+"-"+parseInt(chromEnd);
                            dragSelect.highlightThisRegion(newPos3, true);
                        }
                    } else if (cmd === 'highlightThisItem') {

                    } else if (cmd === 'annotateItem') {
                        // The link carries the item's real chrom, also in
                        // multi-region view. The form opens once the item's
                        // own fields are in, or without them when the lookup
                        // finds nothing.
                        let linkName = args ? args.linkName : "";
                        let options = {
                            position: chrom + ":" + chromStart + "-" + chromEnd,
                            name: myVariants.itemLabel(id, linkName, args ? args.name : ""),
                            itemType: myVariants.annotationTypeForItem(id, hgTracks.trackDb[id],
                                                                       chromStart, chromEnd)};
                        myVariants.fetchSourceItem(id, chrom, chromStart - 1, chromEnd, linkName,
                            function(model) {
                                options.model = model;
                                myVariants.showDialog(options);
                            });
                    } else {
                        var newPosition = genomePos.setByCoordinates(chrom, chromStart, chromEnd);
                        var reg = new RegExp("hgg_gene=([^&]+)");
                        var b = reg.exec(href);
                        var name;
                        // pull item name out of the url so we can set hgFind.matches (redmine 3062)
                        if (b && b[1]) {
                            name = b[1];
                        } else {
                            reg = new RegExp("[&?]i=([^&]+)");
                            b = reg.exec(href);
                            if (b && b[1]) {
                                name = b[1];
                            }
                        }
                        if (imageV2.inPlaceUpdate) {
                            // XXXX This attempt to "update whole track image in place" didn't work
                            // for a variety of reasons (e.g. safari doesn't parse map when we
                            // update on the client side), so this is currently dead code.
                            // However, this now works in all other browsers, so we may turn this
                            // on for non-safari browsers (see redmine #4667).
                            jQuery('body').css('cursor', '');
                            var data = "hgt.trackImgOnly=1&hgt.ideogramToo=1&position=" +
                                       newPosition + "&hgsid=" + getHgsid() + "&db=" + getDb();
                            if (name)
                                data += "&hgFind.matches=" + name;
                            $.ajax({
                                    type: "GET",
                                    url: "../cgi-bin/hgTracks",
                                    data: cart.addUpdatesToUrl(data),
                                    dataType: "html",
                                    trueSuccess: imageV2.updateImgAndMap,
                                    success: catchErrorOrDispatch,
                                    error: errorHandler,
                                    cmd: cmd,
                                    loadingId: showLoadingImage("imgTbl"),
                                    cache: false
                                });
                        } else {
                            // do a full page refresh to update hgTracks image
                            jQuery('body').css('cursor', 'wait');
                            var ele;
                            if (document.TrackForm)
                                ele = document.TrackForm;
                            else
                                ele = document.TrackHeaderForm;
                            if (name)
                                // Add or update form input with gene to highlight
                                suggestBox.updateFindMatches(name);
                            ele.submit();
                        }
                    }
                }
        } else if (cmd === 'itemCoordSystem') {
            // A full page load:  the whole view changes, not just the image.  refs #37788
            jQuery('body').css('cursor', 'wait');
            window.location.assign("../cgi-bin/hgTracks?" +
                cart.varsToUrlData({ 'hgsid': getHgsid(), 'db': getDb(),
                                     'virtModeType': 'singleTrans', 'singleTransId': args.name,
                                     'singleTransTable': args.table,
                                     'singleTransChrom': args.chrom,
                                     'singleTransCds': args.cds }));
        } else if (cmd === 'zoomCodon' || cmd === 'zoomExon') {
            var num, ajaxCmd, msg;
            if (cmd === 'zoomCodon') {
                msg = "Please enter the codon number to zoom to:";
                ajaxCmd = 'codonToPos';
            } else {
                msg = "Please enter the exon number to zoom to:";
                ajaxCmd = 'exonToPos';
            }
            rightClick.myPrompt(msg, function(results) {
                $.ajax({
                        type: "GET",
                        url: "../cgi-bin/hgApi",
                        data: cart.varsToUrlData({ 'hgsid': getHgsid(), 'db': getDb(), 'cmd': ajaxCmd, 'num': results,
                              'table': args.table, 'name': args.name, 'chrom': args.chrom}),
                        trueSuccess: rightClick.handleZoomCodon,
                        success: catchErrorOrDispatch,
                        error: errorHandler,
                        cache: true
                    });
                    });
        } else if (cmd === 'hgTrackUi_popup') {

            // Launches the popup but shields the ajax with a waitOnFunction
            popUp.hgTrackUi( rightClick.selectedMenuItem.id, false );  

        } else if (cmd === 'hgTrackUi_popup_description') {

            // Launches the popup but shields the ajax with a waitOnFunction
            popUp.hgTrackUi( rightClick.selectedMenuItem.id, true );

        } else if (cmd === 'changeTrackColor') {

            rightClick.showColorPicker(id);

        } else if (cmd === 'colorThisItem') {

            rightClick.colorThisItem();

        } else if (cmd === 'removeItemColor') {

            var itemToRemove = rightClick.itemFromHref(rightClick.selectedMenuItem.href);
            if (itemToRemove)
                rightClick.removeItemColor(itemToRemove.track, itemToRemove.name);

        } else if (cmd === 'clearItemColors') {

            rightClick.clearItemColors();

        } else if (cmd === 'clearSettings') {
            // Reset all settings of the track to the defaults but keep its visibility
            // and that of its subtracks. A subtrack's filters can be set on its
            // composite, so a subtrack clears the whole composite.
            rec = hgTracks.trackDb[id];
            var clearTrack = id;
            if (rec && tdbIsSubtrack(rec) && rec.parentTrack)
                clearTrack = rec.parentTrack;
            $.ajax({
                type: "GET",
                url: "../cgi-bin/hgTrackUi",
                data: cart.addUpdatesToUrl("hgsid=" + getHgsid() + "&db=" + getDb() +
                          "&hgTrackUi_op=clearSettings&g=" + encodeURIComponent(clearTrack)),
                dataType: "html",
                cache: false,
                success: function(response) {
                    // any other page, e.g. an error page, means nothing was reset
                    if ($.trim(response) === "OK")
                        rightClick.redrawClearedTracks(clearTrack);
                    else
                        warn("Could not reset the settings of this track.");
                },
                error: errorHandler
            });

        } else if (cmd === 'hgTrackUi_follow') {

            url = "hgTrackUi?hgsid=" + getHgsid() + "&g=";
            rec = hgTracks.trackDb[id];
            if (tdbHasParent(rec) && tdbIsLeaf(rec))
                url += rec.parentTrack;
            else if (tdbHasParent(rec) && tdbIsContainer(rec))
                // A container (e.g. multiWig) nested in a composite configures itself,
                // not its parent (whose link is on the shared row button).
                url += id;
            else {
                // The button already has the ref
                var link = normed($( 'td#td_btn_'+ rightClick.selectedMenuItem.id ).children('a'));
                if (link)
                    url = $(link).attr('href');
                else
                    url += rightClick.selectedMenuItem.id;
            }
            location.assign(url);

        } else if (cmd === 'hgTrackUi_followParent') {

            // Configure the parent container (e.g. the composite) of a nested container track.
            rec = hgTracks.trackDb[id];
            url = "hgTrackUi?hgsid=" + getHgsid() + "&g=" + rec.parentTrack;
            location.assign(url);

        } else if (cmd === 'newCollection') {
            $.ajax({
                type: "PUT",
                async: false,
                url: "../cgi-bin/hgCollection",
                data:  "cmd=newCollection&track=" + id + "&hgsid=" + getHgsid(),
                trueSuccess: mySuccess,
                success: catchErrorOrDispatch,
                error: errorHandler,
            });

            imageV2.fullReload();
        } else if (cmd === 'addCollection') {
            var shortLabel = $(menuItemClicked).text().substring(9).slice(0,-1); 
            var ii;
            var collectionName;
            for(ii=0; ii < hgTracks.collections.length; ii++) {
                if ( hgTracks.collections[ii].shortLabel === shortLabel) {
                    collectionName = hgTracks.collections[ii].track;
                    break;
                }
            }

            $.ajax({
                type: "PUT",
                async: false,
                url: "../cgi-bin/hgCollection",
                data: "cmd=addTrack&track=" + id + "&collection=" + collectionName + "&hgsid=" + getHgsid(),
                trueSuccess: mySuccess,
                success: catchErrorOrDispatch,
                error: errorHandler,
            });

            imageV2.fullReload();
        } else if (cmd === "hideOthers") {
            rightClick.hideOthers(id);
        } else if (cmd === "deleteCustomTrack") {
            if (deleteCustomTrack(id))
                // remove the track from the image in place (no page reload); hideTracks()
                // drops its row, updates hgTracks.trackDb and redraws via afterImgChange().
                rightClick.hideTracks([id]);
        } else if (cmd === "moveTop") {
            rightClick.moveTo(id, "top");
        } else if (cmd === "moveBottom") {
            rightClick.moveTo(id, "bottom");
        } else if ((cmd === 'sortExp') || (cmd === 'sortSim')) {
            url = "hgTracks?hgsid=" + getHgsid() + "&" + cmd + "=";
            rec = hgTracks.trackDb[id];
            if (tdbHasParent(rec) && tdbIsLeaf(rec))
                url += rec.parentTrack;
            else {
                // The button already has the ref
                var link2 = normed($( 'td#td_btn_'+ rightClick.selectedMenuItem.id ).children('a')); 
                if (link2)
                    url = $(link2).attr('href');
                else
                    url += rightClick.selectedMenuItem.id;
            }
            location.assign(url);

        } else if (cmd === 'viewImg') {
            // Fetch a new copy of track img and show it to the user in another window. This code
            // assume we have updated remote cart with all relevant chages (e.g. drag-reorder).
            jQuery('body').css('cursor', 'wait');
            $.ajax({
                    type: "GET",
                    url: "../cgi-bin/hgTracks",
                    data: cart.varsToUrlData({ 'hgt.imageV1': '1','hgt.trackImgOnly': '1', 
                                               'hgsid': getHgsid(), 'db': getDb() }),
                    dataType: "html",
                    trueSuccess: rightClick.handleViewImg,
                    success: catchErrorOrDispatch,
                    error: errorHandler,
                    cmd: cmd,
                    cache: false
                });
        } else if (cmd === 'openLink' || cmd === 'followLink') {
            href = rightClick.selectedMenuItem.href;
            var vars = new Array("c", "l", "r", "db");
            var valNames = new Array("chromName", "winStart", "winEnd");
            for (var i in vars) {
                // make sure the link contains chrom and window width info
                // (necessary b/c we are stripping hgsid and/or the cart may be empty);
                // but don't add chrom to wikiTrack links (see redmine #2476).
                var v = vars[i];
                var val;
                if (v === "db") {
                    val = getDb();
                } else {
                    val = hgTracks[valNames[i]];
                }
                if (val
                && id !== "wikiTrack"
                && (href.indexOf("?" + v + "=") === -1)
                && (href.indexOf("&" + v + "=") === -1)) {
                    href = href + "&" + v + "=" + val;
                }
            }
            if (cmd === 'followLink') {
                popUpHgcOrHgGene.hgc(rightClick.selectedMenuItem.id, href);
            } else {
                // XXXX This is blocked by Safari's popup blocker (without any warning message).
                href = removeHgsid(href);
                if ( ! window.open(href) ) {
                    rightClick.windowOpenFailedMsg();
                }
            }
        } else if (cmd === 'pinTrack') {
            // toggle: pinning the pinned track again unpins it; pinning another replaces it
            rightClick.setPinnedTrack(rightClick.pinnedTrack === id ? null : id, true);
        } else if (cmd === 'hideSet') {
            row = $( 'tr#tr_' + id );
            rows = dragReorder.getContiguousRowSet(row);
            if (rows && rows.length > 0) {
                var varsToUpdate = {};
                // from bottom up, just in case remove screws with us
                for (var ix=rows.length - 1; ix >= 0; ix--) { 
                    var rowId = $(rows[ix]).attr('id').substring('tr_'.length);
                    // Remove subtrack level vis and explicitly uncheck.
                    varsToUpdate[rowId]        = '[]';
                    varsToUpdate[rowId+'_sel'] = 0;
                    $(rows[ix]).remove();
                }
                if (objNotEmpty(varsToUpdate)) {
                    cart.setVarsObj(varsToUpdate);
                }
                imageV2.afterImgChange(true);
            }
        } else if (cmd === 'hideComposite') {
            rec = hgTracks.trackDb[id];
            if (tdbIsSubtrack(rec)) {
                let trid = id.replaceAll(".","\\.");
                row = $( 'tr#tr_' + trid );
                rows = dragReorder.getCompositeSet(row);
                // from bottom up, just in case remove screws with us
                if (rows && rows.length > 0) {
                    for (var rIx=rows.length - 1; rIx >= 0; rIx--) {
                        $(rows[rIx]).remove();
                    }
                selectUpdated = vis.update(rec.parentTrack, 'hide');
                cart.setVars( [rec.parentTrack], ['hide']);
                imageV2.afterImgChange(true);
                }
            }
        } else if (cmd === 'jumpToHighlight') { // If highlight exists for this assembly, jump to it
            if (hgTracks.highlight && rightClick.clickedHighlightIdx!==null) {
                var newPos = getHighlight(hgTracks.highlight, rightClick.clickedHighlightIdx);
                if (newPos && newPos.db === getDb()) {
                    if ( $('#highlightItem').length === 0) { // not visible? jump to it
                        var curPos = parsePosition(genomePos.get());
                        var diff = ((curPos.end - curPos.start) - (newPos.end - newPos.start));
                        if (diff > 0) { // new position is smaller then current, then center it
                            newPos.start = Math.max( Math.floor(newPos.start - (diff/2) ), 0 );
                            newPos.end   = newPos.start + (curPos.end - curPos.start);
                        }
                    }
                    if (imageV2.inPlaceUpdate) {
                        var params = "db=" + getDb() + "&position=" + newPos.chrom+':'+newPos.start+'-'+newPos.end;
                        imageV2.navigateInPlace(params, null, true);
                    } else {
                        genomePos.setByCoordinates(newPos.chrom, newPos.start, newPos.end);
                        jQuery('body').css('cursor', 'wait');
                        document.TrackHeaderForm.submit();
                    }
                }
            }

        } else if (cmd === 'removeHighlight') {

            var highlights = hgTracks.highlight.split("|");
            highlights.splice(rightClick.clickedHighlightIdx, 1); // splice = remove element from array
            hgTracks.highlight = highlights.join("|");
            // the same index in the drawer's list, which lines up with the cart's.  refs #37788
            if (hgTracks.highlightSpace) {
                var spaceHighlights = hgTracks.highlightSpace.split("|");
                spaceHighlights.splice(rightClick.clickedHighlightIdx, 1);
                hgTracks.highlightSpace = spaceHighlights.join("|");
            }
            cart.setVarsObj({'highlight' : hgTracks.highlight});
            imageV2.drawHighlights();
        } else if (cmd === 'toggleMerge') {
            // toggle both the cart (if the user goes to trackUi)
            // and toggle args[key], if the user doesn't leave hgTracks
            var key = id + ".doMergeItems";
            var updateObj = {};
            if (args[key] === 1) {
                args[key] = 0;
                updateObj[key] = 0;
                cart.setVarsObj(updateObj,null,false);
                imageV2.requestImgUpdate(id, id + ".doMergeItems=0");
            } else {
                args[key] = 1;
                updateObj[key] = 1;
                cart.setVarsObj(updateObj,null,false);
                imageV2.requestImgUpdate(id, id + ".doMergeItems=1");
            }
        } else {   // if ( cmd in 'hide','dense','squish','pack','full','show' )
            // Change visibility settings:
            //
            // First change the select on our form:
            rec = hgTracks.trackDb[id];
            selectUpdated = vis.update(id, cmd);

            // Now change the track image
            if (imageV2.enabled && cmd === 'hide') {
                // Hide local display of this track and update server side cart.
                // Subtracks controlled by 2 settings so del vis and set sel=0.
                rightClick.hideTracks([id]);
            } else if (!imageV2.mapIsUpdateable) {
                jQuery('body').css('cursor', 'wait');
                if (selectUpdated) {
                    // assert(document.TrackForm);
                    document.TrackForm.submit();
                } else {
                        // Add vis update to queue then submit
                        cart.setVars([id], [cmd], null, false); // synchronous
                        document.TrackHeaderForm.submit();
                }
            } else {
                imageV2.requestImgUpdate(id, id + "=" + cmd, "", cmd);
            }
        }
    },

    redrawClearedTracks: function (clearTrack)
    {   // Redraw the image rows of a track whose settings were just cleared: the track
        // itself or, for a composite, the rows of its subtracks. Too many rows, or an
        // image that cannot be updated in place, reload the page instead.
        var ids = [];
        for (var tid in hgTracks.trackDb) {
            var tRec = hgTracks.trackDb[tid];
            if ((tid === clearTrack || tRec.parentTrack === clearTrack)
            && document.getElementById('tr_' + tid))
                ids.push(tid);
        }
        if (!imageV2.mapIsUpdateable || ids.length === 0 || ids.length > 10) {
            imageV2.fullReload();
            return;
        }
        for (var ix = 0; ix < ids.length; ix++)
            imageV2.requestImgUpdate(ids[ix], "", "");
    },

    makeHitCallback: function (title)
    {   // stub to avoid problem with a function closure w/n a loop
        return function(menuItemClicked, menuObject) {
            rightClick.hit(menuItemClicked, menuObject, title); return true;
        };
    },

    setPinnedTrack: function (id, saveToCart)
    {   // Keep the image row of track 'id' at the top of the window while the page scrolls,
        // or unpin when id is null. Only one track can be pinned.
        // The rule lives in its own <style> element keyed by the row id, not in a class on the
        // row: imageV2.updateImgForId() resets the row's classes on every in-place update,
        // and a style rule also covers a row that is not drawn yet or is drawn again later.
        // Sticky table cells stay inside the table, so the row lets go past the image's end.
        rightClick.pinnedTrack = id;
        $('#pinnedTrackStyle').remove();
        if (id) {
            var sel = '#tr_' + CSS.escape(id) + ' > td';
            // !important: the button and label cells carry an inline position:relative.
            // sticky is a containing block for absolute children too, so nothing moves.
            $('<style id="pinnedTrackStyle"></style>').text(sel +
                ' { position:sticky !important; top:0; z-index:20; background-color:white;' +
                ' box-shadow:0 3px 4px -2px rgba(0,0,0,0.4); }').appendTo('head');
        }
        if (saveToCart)
            cart.setVars(['pinnedTrack'], [id ? id : '[]']);
    },

    initPinnedTrack: function ()
    {   // restore the pinned track saved in the cart (hg.conf pinTrackMenu=on)
        if (hgTracks.pinnedTrack)
            rightClick.setPinnedTrack(hgTracks.pinnedTrack, false);
    },

    makeImgTag: function (img)
    {   // Return img tag with explicit dimensions for img (dimensions are currently hardwired).
        // This fixes the "weird shadow problem when first loading the right-click menu"
        // seen in FireFox 3.X, which occurred b/c FF doesn't actually fetch the image until
        // the menu is being shown.
        return "<img style='width:16px; height:16px; border-style:none;' src='../images/" +
                img + "' />";
    },

    showColorPicker: function (trackName)
    {   // Show a small dialog with a spectrum color picker for changing track color
        var rec = hgTracks.trackDb[trackName];
        if (!rec || !rec.defaultColor)
            return;
        var currentColor = (rec.colorOverrideOn && rec.colorOverride) ?
                           rec.colorOverride : rec.defaultColor;
        var dialogId = "trackColorDialog";
        $("#" + dialogId).remove();
        // Build with static template + data injected via .text()/.val()/.prop() so that
        // hub-provided shortLabel cannot inject HTML.
        var $dlg = $("<div>").attr("id", dialogId).html(
            "<p>Pick a new color for <b></b>:</p>" +
            "<input type='text' id='trackColorText' size='8' />" +
            "&nbsp;<input id='trackColorPicker' />" +
            "<br><br><label><input type='checkbox' id='trackColorOn' /> " +
            "Use this color</label>");
        $dlg.find("label").after(createInfoIcon(
            "When checked, the whole track is drawn in the color above, instead of the " +
            "colors that the track normally uses, including any per-item colors. " +
            "Uncheck to go back to the track's own colors; the color you picked is " +
            "kept for next time."));
        $dlg.find("p b").text(rec.shortLabel);
        $dlg.find("#trackColorText").val(currentColor);
        $dlg.find("#trackColorOn").prop("checked", !!rec.colorOverrideOn);
        $("body").append($dlg);
        var hexColorRe = /^#[0-9a-fA-F]{6}$/;
        $("#trackColorPicker").spectrum({
            color: currentColor,
            showPalette: true,
            showSelectionPalette: true,
            showInitial: true,
            showInput: true,
            preferredFormat: "hex",
            localStorageKey: "genomebrowser",
            hideAfterPaletteSelect: true,
            change: function(color) {
                $("#trackColorText").val(color.toHexString());
                $("#trackColorOn").prop("checked", true);
            }
        });
        $("#trackColorText").on("change", function() {
            var val = $(this).val();
            if (!hexColorRe.test(val))
                return;
            $("#trackColorPicker").spectrum("set", val);
            $("#trackColorOn").prop("checked", true);
        });
        var applyColor = function() {
            var color = $("#trackColorText").val();
            if (!hexColorRe.test(color)) {
                warn("Invalid color '" + color + "'. Expected hex format like #1a2b3c.");
                return false;
            }
            var isOn = $("#trackColorOn").is(":checked") ? "1" : "0";
            rec.colorOverride = color;
            rec.colorOverrideOn = (isOn === "1");
            cart.setVars(
                [trackName + ".colorOverride", trackName + ".colorOverrideOn"],
                [color, isOn], null, false);
            imageV2.requestImgUpdate(trackName,
                trackName + ".colorOverride=" + encodeURIComponent(color) +
                "&" + trackName + ".colorOverrideOn=" + isOn);
            return true;
        };
        $("#" + dialogId).dialog({
            modal: true,
            title: "Change Track Color",
            closeOnEscape: true,
            resizable: false,
            minWidth: 400,
            buttons: {
                "Apply": function() { applyColor(); },
                "OK": function() {
                    if (applyColor())
                        $(this).dialog("close");
                }
            },
            close: function() {
                $("#trackColorPicker").spectrum("destroy");
                $(this).remove();
            }
        });
    },

    // ---- Per-item color (right-click "Color this item") ----
    // The itemColors cart variable holds db#track#mode#itemName#hexColor records joined by '|',
    // where mode is "item" (recolor the glyph) or "bg" (background highlight). db, track and mode
    // are the leading fields and the color is the last '#' field, so item names containing '#'
    // are tolerated.

    getItemColors: function ()
    {   // Current itemColors cart string, cached and seeded from the page's hgTracks json.
        if (rightClick.itemColorsCache === undefined) {
            rightClick.itemColorsCache =
                (typeof hgTracks !== "undefined" && typeof hgTracks.itemColors === "string") ?
                hgTracks.itemColors : "";
        }
        return rightClick.itemColorsCache;
    },

    parseItemColors: function (str)
    {   // Parse the itemColors string into an array of {db, track, mode, name, hex} records.
        var records = [];
        if (!str)
            return records;
        str.split("|").forEach(function (rec) {
            if (!rec)
                return;
            var firstHash = rec.indexOf("#");
            var secondHash = rec.indexOf("#", firstHash + 1);
            var thirdHash = rec.indexOf("#", secondHash + 1);
            var lastHash = rec.lastIndexOf("#");
            if (firstHash < 0 || secondHash < 0 || thirdHash < 0 || lastHash <= thirdHash)
                return;
            records.push({
                db:    rec.substring(0, firstHash),
                track: rec.substring(firstHash + 1, secondHash),
                mode:  rec.substring(secondHash + 1, thirdHash),
                name:  rec.substring(thirdHash + 1, lastHash),
                hex:   rec.substring(lastHash + 1)   // bare hex, no leading '#'
            });
        });
        return records;
    },

    serializeItemColors: function (records)
    {
        return records.map(function (r) {
            return r.db + "#" + r.track + "#" + r.mode + "#" + r.name + "#" + r.hex;
        }).join("|");
    },

    itemFromHref: function (href)
    {   // Identify the clicked item from its hgc/hgGene link. Use the real name when it has a usable
        // one (name field of the returned object), otherwise fall back to genomic position
        // ("pos:chrom:start-end"). Nameless items (e.g. bed3) all share a placeholder name, so
        // position - which both the link (c=/o=/t=) and the draw code can produce - identifies them.
        if (!href)
            return null;
        var track, name, m;
        m = /[&?]g=([^&]+)/.exec(href);
        if (m && m[1])
            track = decodeURIComponent(m[1]);
        m = /[&?]i=([^&]+)/.exec(href);
        if (m && m[1])
            name = decodeURIComponent(m[1].replace(/\+/g, " "));
        if (!name) {   // knownGene-style links
            m = /[&?]hgg_gene=([^&]+)/.exec(href);
            if (m && m[1])
                name = decodeURIComponent(m[1]);
            if (!track) {
                m = /[&?]hgg_type=([^&]+)/.exec(href);
                if (m && m[1])
                    track = decodeURIComponent(m[1]);
            }
        }
        if (!track)
            return null;
        // Custom tracks prefix the bed file path before the item name ("<path> <name>") and use the
        // literal "NoItemName" when the row has no name; treat empty or "NoItemName" as nameless.
        var nameless = !name || /(^|\s)NoItemName$/.test(name);
        if (!nameless)
            return {track: track, name: name};
        // o=/t= are 0-based start/end, matching tg->itemStart/itemEnd in the draw code
        var chrom, start, end;
        m = /[&?]c=([^&]+)/.exec(href);
        if (m && m[1]) chrom = decodeURIComponent(m[1]);
        m = /[&?]o=([^&]+)/.exec(href);
        if (m && m[1]) start = m[1];
        m = /[&?]t=([^&]+)/.exec(href);
        if (m && m[1]) end = m[1];
        if (chrom && start && end)
            return {track: track, name: "pos:" + chrom + ":" + start + "-" + end};
        return null;
    },

    findItemColor: function (track, name)
    {   // Return {hex (with leading '#'), mode} stored for this item, or null.
        var db = getDb();
        var records = rightClick.parseItemColors(rightClick.getItemColors());
        for (var i = 0; i < records.length; i++) {
            if (records[i].db === db && records[i].track === track && records[i].name === name)
                return {hex: "#" + records[i].hex, mode: records[i].mode};
        }
        return null;
    },

    updateItemColorsVar: function (newStr)
    {   // Persist the itemColors cart variable and keep the local cache in sync.
        rightClick.itemColorsCache = newStr;
        if (typeof hgTracks !== "undefined" && hgTracks)
            hgTracks.itemColors = newStr;
        cart.setVars(["itemColors"], [newStr], null, false);
    },

    setItemColor: function (track, name, hexWithHash, mode)
    {
        var db = getDb();
        var hex = hexWithHash.replace(/^#/, "");
        var records = rightClick.parseItemColors(rightClick.getItemColors());
        var found = false;
        for (var i = 0; i < records.length; i++) {
            if (records[i].db === db && records[i].track === track && records[i].name === name) {
                records[i].hex = hex;
                records[i].mode = mode;
                found = true;
                break;
            }
        }
        if (!found)
            records.push({db: db, track: track, mode: mode, name: name, hex: hex});
        rightClick.updateItemColorsVar(rightClick.serializeItemColors(records));
        imageV2.requestImgUpdate(track,
            "itemColors=" + encodeURIComponent(rightClick.getItemColors()));
    },

    removeItemColor: function (track, name)
    {
        var db = getDb();
        var records = rightClick.parseItemColors(rightClick.getItemColors()).filter(function (r) {
            return !(r.db === db && r.track === track && r.name === name);
        });
        rightClick.updateItemColorsVar(rightClick.serializeItemColors(records));
        imageV2.requestImgUpdate(track,
            "itemColors=" + encodeURIComponent(rightClick.getItemColors()));
    },

    hasItemColorsForCurrentDb: function ()
    {   // Are any item colors set for the database currently shown?
        var db = getDb();
        return rightClick.parseItemColors(rightClick.getItemColors()).some(function (r) {
            return r.db === db;
        });
    },

    clearItemColors: function ()
    {   // Clear item colors for the current database only, leaving other assemblies' colors alone.
        var db = getDb();
        var records = rightClick.parseItemColors(rightClick.getItemColors()).filter(function (r) {
            return r.db !== db;
        });
        var newStr = rightClick.serializeItemColors(records);
        rightClick.updateItemColorsVar(newStr);
        imageV2.fullReload("itemColors=" + encodeURIComponent(newStr));
    },

    colorThisItem: function ()
    {   // Open the per-item color dialog for the right-clicked item.
        var sel = rightClick.selectedMenuItem;
        var item = sel ? rightClick.itemFromHref(sel.href) : null;
        if (!item) {
            warn("Couldn't identify the item to color.");
            return;
        }
        var existing = rightClick.findItemColor(item.track, item.name);
        var currentColor = existing ? existing.hex : "#ff0000";
        var currentMode = existing ? existing.mode : "item";
        rightClick.showItemColorPicker(item.track, item.name, currentColor, currentMode);
    },

    showItemColorPicker: function (track, itemName, currentColor, currentMode)
    {   // Spectrum dialog to recolor a single item's glyph or draw a colored background behind it.
        var dialogId = "itemColorDialog";
        $("#" + dialogId).remove();
        var $dlg = $("<div>").attr("id", dialogId).html(
            "<p>Pick a color for <b></b>:</p>" +
            "<input type='text' id='itemColorText' size='8' />" +
            "&nbsp;<input id='itemColorPicker' />" +
            "<br><br><label><input type='radio' name='itemColorMode' value='item'> " +
            "Color whole item</label>" +
            "<br><label><input type='radio' name='itemColorMode' value='bg'> " +
            "Background highlight</label>");
        $dlg.find("p b").text(itemName);
        $dlg.find("#itemColorText").val(currentColor);
        $dlg.find("input[name='itemColorMode'][value='" +
                  (currentMode === "bg" ? "bg" : "item") + "']").prop("checked", true);
        $("body").append($dlg);
        var hexColorRe = /^#[0-9a-fA-F]{6}$/;
        $("#itemColorPicker").spectrum({
            color: currentColor,
            showPalette: true,
            showSelectionPalette: true,
            showInitial: true,
            showInput: true,
            preferredFormat: "hex",
            localStorageKey: "genomebrowser",
            hideAfterPaletteSelect: true,
            change: function(color) {
                $("#itemColorText").val(color.toHexString());
            }
        });
        $("#itemColorText").on("change", function() {
            var val = $(this).val();
            if (hexColorRe.test(val))
                $("#itemColorPicker").spectrum("set", val);
        });
        var applyColor = function() {
            var color = $("#itemColorText").val();
            if (!hexColorRe.test(color)) {
                warn("Invalid color '" + color + "'. Expected hex format like #1a2b3c.");
                return false;
            }
            var mode = $("input[name='itemColorMode']:checked").val() || "item";
            rightClick.setItemColor(track, itemName, color, mode);
            return true;
        };
        $("#" + dialogId).dialog({
            modal: true,
            title: "Color this item",
            closeOnEscape: true,
            resizable: false,
            minWidth: 400,
            buttons: {
                "Apply": function() { applyColor(); },
                "OK": function() {
                    if (applyColor())
                        $(this).dialog("close");
                }
            },
            close: function() {
                $("#itemColorPicker").spectrum("destroy");
                $(this).remove();
            }
        });
    },

    // CGIs now use HTML tags, e.g. "<b>Transcript:</b> ENST00000297261.7<br><b>Strand:</b>"
    mouseOverToLabel: function(title)
    {
        if (title.search(/<b>Transcript: ?<[/]b>/) !== -1) {
            title = title.split("<br>")[0].split("</b>")[1];
        }
        // the BLAT track's mouseover has a query coverage bar after the text
        if (title.search(/<svg/) !== -1) {
            title = title.split("<br>")[0];
        }
        // for older UCSC genes tracks, the protein name is forced onto the item name
        if (title.search(/&hgg_prot=/) !== -1) {
            title = title.split("&hgg_prot=")[0];
        }
        return title;
    },

    // when "exonNumbers on", the mouse over text is not a good item description for the right-click menu
    // "exonNumbers on" is the default for genePred/bigGenePred tracks but can also be actived for bigBed and others
    // We don't have the value of the tdb variable "exonNumbers" here, so just use a heuristic to see if it's on
    mouseOverToExon: function(title)
    {
        var exonNum = 0;
        var exonRe = /(Exon) (\d+) /;
        var matches = exonRe.exec(title);
        if (matches !== null && matches[2].length > 0)
            exonNum = matches[2];
        return exonNum;
    },

    load: function (img)
    {
        rightClick.menu = img.contextMenu(function() {
            popUp.cleanup();   // Popup box is not getting closed properly so must do it here
            if ( ! rightClick.selectedMenuItem )  // This is literally an edge case so ignore
                return;

            var o; // TODO: Break this giant routine with shared vars into some sub-functions
            var str;
            var rec = null;
            var menu = [];
            var selectedImg = rightClick.makeImgTag("greenChecksm.png");
            var blankImg    = rightClick.makeImgTag("invisible16.png");
            var done = false;
            if (rightClick.selectedMenuItem && rightClick.selectedMenuItem.id) {
                var href = rightClick.selectedMenuItem.href;
                var isHgc, isGene;
                if (href) {
                    isGene = href.match("hgGene");
                    isHgc = href.match("hgc");
                }
                var id = rightClick.selectedMenuItem.id;
                rec = hgTracks.trackDb[id];
                var offerHideSubset    = false;
                var offerHideComposite = false;
                var offerSingles       = true;
                let trid = id.replaceAll(".","\\.");
                var row = $( 'tr#tr_' + trid );
                if (row) {
                    var btn = $(row).find('p.btnBlue'); // btnBlue means cursor over left button
                    if (btn.length === 1) {
                        var compositeSet = dragReorder.getCompositeSet(row);
                        if (compositeSet && compositeSet.length > 0) {  // There is composite set
                            offerHideComposite = true;
                            $( compositeSet ).find('p.btn').addClass('blueButtons');// blue persists

                            var subSet = dragReorder.getContiguousRowSet(row);
                            if (subSet && subSet.length > 1) {
                                offerSingles = false;
                                if (subSet.length < compositeSet.length) {
                                    offerHideSubset = true;
                                    $( subSet ).addClass("greenRows"); // green persists
                                }
                            }
                        }
                    }
                }

                // First option is hide sets
                if (offerHideComposite) {
                    if (offerHideSubset) {
                        o = {};
                        o[blankImg + " hide track subset (green)"] = {
                                            onclick: rightClick.makeHitCallback('hideSet')};
                        menu.push(o);
                    }

                    o = {};
                    str = blankImg + " hide track set";
                    if (offerHideSubset)
                        str += " (blue)";
                    o[str] = {onclick: rightClick.makeHitCallback('hideComposite')};
                    menu.push(o);
                }

                // Second set of options: visibility for single track
                if (offerSingles) {
                    if (offerHideComposite)
                        menu.push($.contextMenu.separator);

                    // XXXX what if select is not available (b/c trackControlsOnMain is off)?
                    // Move functionality to a hidden variable?
                    var select = $("select[name=" + escapeJQuerySelectorChars(id) + "]");
                    if (select.length > 1)  
                        // Not really needed if $('#hgTrackUiDialog').html(""); has worked
                        select =  [ $(select)[0] ];
                    var cur = $(select).val();
                    if (cur) {
                        $(select).children().each(function(index, o) {
                            var title = $(this).val();
                            str = blankImg + " " + title;
                            if (title === cur)
                                str = selectedImg + " " + title;
                            o = {};
                            o[str] = {onclick: function (menuItemClicked, menuObject) {
                                        rightClick.hit(menuItemClicked, menuObject, title);
                                        return true;}};
                            menu.push(o);
                        });
                        done = true;
                    } else {
                        if (rec) {
                            // XXXX check current state from a hidden variable.
                            var visStrings = new Array("hide","dense","squish","pack","full");
                            for (var i in visStrings) {
                                // use maxVisibility and change hgTracks so it can hide subtracks
                                o = {};
                                str = blankImg + " " + visStrings[i];
                                if (rec.onlyVisibility) {
                                    if (visStrings[i] == "hide" || visStrings[i] === rec.onlyVisibility) {

                                        if (rec.localVisibility) {
                                            if (visStrings[i] === rec.localVisibility) {
                                                str = selectedImg + " " + visStrings[i];
                                            }
                                        } else if (visStrings[i] === vis.enumOrder[rec.visibility]) {
                                            str = selectedImg + " " + visStrings[i];
                                        }
                                        o[str] = { onclick:
                                                    rightClick.makeHitCallback(visStrings[i])
                                                 };
                                        menu.push(o);


                                    }
                                }
                                else {
                                    if (rec.canPack
                                    || (visStrings[i] !== "pack" && visStrings[i] !== "squish")) {
                                        if (rec.localVisibility) {
                                            if (visStrings[i] === rec.localVisibility) {
                                                str = selectedImg + " " + visStrings[i];
                                            }
                                        } else if (visStrings[i] === vis.enumOrder[rec.visibility]) {
                                            str = selectedImg + " " + visStrings[i];
                                        }
                                        o[str] = { onclick:
                                                    rightClick.makeHitCallback(visStrings[i])
                                                 };
                                        menu.push(o);
                                    }
                                }
                            }
                            done = true;
                        }
                    }
                }

                if (done) {
                    o = {};
                    var any = false;
                    var title = rightClick.selectedMenuItem.title || "feature";
                    var maxLength = 60;

                    if ((isGene || isHgc || id === "wikiTrack") && href.indexOf("i=mergedItem") === -1) {
                        // Add "Open details..." item
                        var displayItemFunctions = false;
                        if (rec) {
                            if (rec.type.indexOf("wig") === 0
                            ||  rec.type.indexOf("bigWig") === 0
                            ||  id === "wikiTrack") {
                                displayItemFunctions = false;
                            } else if (rec.type.indexOf("expRatio") === 0) {
                                displayItemFunctions = title !== "zoomInMore";
                            } else {
                                displayItemFunctions = true;
                            }
                            // For barChart mouseovers, replace title (which may be a category 
                            // name+value) with item name
                            if (rec.type.indexOf("barChart") === 0
                            || rec.type.indexOf("bigBarChart") === 0) {
                                let a = /i=([^&]+)/.exec(href);
                                if (a && a[1]) {
                                    title = a[1];
                                }
                            }
                        }

                        // pick out the exon number from the mouseover text
                        // Probably should be a data-exonNum tag on the DOM element
                        var exonNum = rightClick.mouseOverToExon(title);

                        // remove special genePred exon mouseover html text
                        // CGIs now use HTML tags, e.g. "<b>Transcript:</b> ENST00000297261.7<br><b>Strand:</b>"
                        // and hgGene needs the right item name instead of the full Transcript: XYZ,
                        // so extract it here. Note that hgc links just use the URL below
                        title = rightClick.mouseOverToLabel(decodeURIComponent(title));

                        if (title.length > maxLength) {
                            title = title.substring(0, maxLength) + "...";
                        }

                        // The name the mouseover shows, kept for a My Annotations copy.
                        let shownTitle = title;
                        let linkName = "";
                        if (isHgc) {
                            // For GTEx gene and UniProt mouseovers, replace title (which may be a tissue name) with
                            // item (gene) name. Also need to unescape the urlencoded characters and the + sign.
                            let a = /i=([^&]+)/.exec(href);
                            if (a && a[1]) {
                                linkName = decodeURIComponent(a[1].replace(/\+/g, " "));
                                title = linkName.trim();
                            }
                        }
                        var titleHtml = htmlEncode(title);

                        if (displayItemFunctions) {
                            o[rightClick.makeImgTag("magnify.png") + " Zoom to " +  titleHtml] = {
                                onclick: function(menuItemClicked, menuObject) {
                                            rightClick.hit(menuItemClicked, menuObject,
                                                    "selectWholeGene"); return true;
                                          }
                                };
                            o[rightClick.makeImgTag("highlight.png") + " Highlight " + titleHtml] =
                                {   onclick: function(menuItemClicked, menuObject) {
                                        rightClick.hit(menuItemClicked, menuObject,
                                                       "highlightItem");
                                        return true;
                                    }
                                };
                            var itemForColor = rightClick.itemFromHref(href);
                            if (hgTracks.canColorItems && itemForColor) {
                                o[rightClick.makeImgTag("palette.png") + " Color " + titleHtml + "..."] =
                                    {   onclick: function(menuItemClicked, menuObject) {
                                            rightClick.hit(menuItemClicked, menuObject,
                                                           "colorThisItem");
                                            return true;
                                        }
                                    };
                                if (rightClick.findItemColor(itemForColor.track,
                                                             itemForColor.name)) {
                                    o[rightClick.makeImgTag("palette.png") +
                                            " Remove color from " + titleHtml] =
                                        {   onclick: function(menuItemClicked, menuObject) {
                                                rightClick.hit(menuItemClicked, menuObject,
                                                               "removeItemColor");
                                                return true;
                                            }
                                        };
                                }
                            }
                            //o[rightClick.makeImgTag("highlight.png") + " Highlight THIS item"] = 
                            //    {   onclick: function(menuItemClicked, menuObject) {
                            //            rightClick.hit(menuItemClicked, menuObject,
                            //                           "highlightThisItem"); 
                            //            return true;
                            //        }
                            //    };
                            if (rightClick.supportZoomCodon &&
                                    (rec.type.indexOf("genePred") !== -1 || rec.type.indexOf("bigGenePred") !== -1)) {
                                // http://hgwdev-larrym.gi.ucsc.edu/cgi-bin/hgGene?hgg_gene=uc003tqk.2&hgg_prot=P00533&hgg_chrom=chr7&hgg_start=55086724&hgg_end=55275030&hgg_type=knownGene&db=hg19&c=chr7
                                var name, table;
                                // In multi-region view hgTracks.chromName is the virtual chrom
                                // ("multi"), so take the item's real chrom from its link.
                                var chrom = hgTracks.chromName;
                                var reg = new RegExp("hgg_gene=([^&]+)");
                                let a = reg.exec(href);
                                if (a && a[1]) {
                                    name = a[1];
                                    reg = new RegExp("hgg_type=([^&]+)");
                                    a = reg.exec(href);
                                    if (a && a[1]) {
                                        table = a[1];
                                    }
                                    reg = new RegExp("hgg_chrom=([^&]+)");
                                    a = reg.exec(href);
                                    if (a && a[1]) {
                                        chrom = a[1];
                                    }
                                } else {
                                    // http://hgwdev-larrym.gi.ucsc.edu/cgi-bin/hgc?o=55086724&t=55275031&g=refGene&i=NM_005228&c=chr7
                                    // http://hgwdev-larrym.gi.ucsc.edu/cgi-bin/hgc?o=55086713&t=55270769&g=wgEncodeGencodeManualV4&i=ENST00000455089&c=chr7
                                    reg = new RegExp("i=([^&]+)");
                                    a = reg.exec(href);
                                    if (a && a[1]) {
                                        name = a[1];
                                        reg = new RegExp("g=([^&]+)");
                                        a = reg.exec(href);
                                        if (a && a[1]) {
                                            table = a[1];
                                        }
                                    }
                                    reg = new RegExp("[?&]c=([^&]+)");
                                    a = reg.exec(href);
                                    if (a && a[1]) {
                                        chrom = a[1];
                                    }
                                }
                                if (name && table) {
                                    if (exonNum > 0) {
                                        o[rightClick.makeImgTag("magnify.png")+" Zoom to this exon"] = {
                                            onclick: function(menuItemClicked, menuObject) {
                                                $.ajax({
                                                        type: "GET",
                                                        url: "../cgi-bin/hgApi",
                                                        data: cart.varsToUrlData({ 'hgsid': getHgsid(), 'db': getDb(),
                                                                'cmd': "exonToPos", 'num': exonNum,
                                                                'table': table, 'name': name, 'chrom': chrom}),
                                                        trueSuccess: rightClick.handleZoomCodon,
                                                        success: catchErrorOrDispatch,
                                                        error: errorHandler,
                                                        cache: true
                                                    });
                                                return true; }
                                        };
                                    o[rightClick.makeImgTag("magnify.png")+" Enter codon to zoom to..."] =
                                    {   onclick: function(menuItemClicked, menuObject) {
                                            rightClick.hit(menuItemClicked, menuObject,
                                                        "zoomCodon",
                                                        {name: name, table: table, 'chrom': chrom});
                                            return true;}
                                    };
                                        o[rightClick.makeImgTag("magnify.png")+" Enter exon to zoom to..."] =
                                        {   onclick: function(menuItemClicked, menuObject) {
                                                rightClick.hit(menuItemClicked, menuObject,
                                                            "zoomExon",
                                                            {name: name, table: table, 'chrom': chrom});
                                                return true;}
                                        };
                                    }
                                    // Make this item's exons a multi-region space, whether or
                                    // not the view is already in one.  refs #37788
                                    if (hgTracks.multiRegionSpaces) {
                                        o[rightClick.makeImgTag("magnify.png")+" Make this my coordinate system"] =
                                        {   onclick: function(menuItemClicked, menuObject) {
                                                rightClick.hit(menuItemClicked, menuObject,
                                                            "itemCoordSystem",
                                                            {name: name, table: table, 'chrom': chrom, cds: 0});
                                                return true;}
                                        };
                                        o[rightClick.makeImgTag("magnify.png")+" Make this my coordinate system (coding exons only)"] =
                                        {   onclick: function(menuItemClicked, menuObject) {
                                                rightClick.hit(menuItemClicked, menuObject,
                                                            "itemCoordSystem",
                                                            {name: name, table: table, 'chrom': chrom, cds: 1});
                                                return true;}
                                        };
                                    }
                                }
                            }
                            o[rightClick.makeImgTag("dnaIcon.png")+" Get DNA for "+titleHtml] = {
                                onclick: function(menuItemClicked, menuObject) {
                                    rightClick.hit(menuItemClicked, menuObject, "getDna");
                                    return true; }
                            };
                            // Start a new My Annotations item from this one: the
                            // add dialog opens on its position, name and kind.
                            if (typeof doMyVariants !== 'undefined' && doMyVariants) {
                                let annotateLabel = myVariants.itemLabel(id, linkName || title,
                                                                         shownTitle);
                                let annotateArgs = {name: shownTitle, linkName: linkName || title};
                                // Font Awesome is loaded on hgTracks; the width
                                // lines it up with the 16px menu images.
                                o["<i class='fa fa-plus' style='width:16px; text-align:center;'></i>" +
                                        " Add annotation from " +
                                        htmlEncode(annotateLabel || "this item") + "..."] = {
                                    onclick: function(menuItemClicked, menuObject) {
                                        rightClick.hit(menuItemClicked, menuObject,
                                                       "annotateItem", annotateArgs);
                                        return true; }
                                };
                            }
                        }
                        o[rightClick.makeImgTag("bookOut.png")+
                                                " Open details page in new window..."] = {
                            onclick: function(menuItemClicked, menuObject) {
                                rightClick.hit(menuItemClicked, menuObject, "openLink");
                                return true; }
                        };
                        any = true;
                    }
                    if (href && href.length  > 0 && href.indexOf("i=mergedItem") === -1) {
                        // Add "Show details..." item
                        if (title.indexOf("Click to alter ") === 0) {
                            // suppress the "Click to alter..." items
                        } else if (rightClick.selectedMenuItem.href.indexOf("cgi-bin/hgTracks")
                                                                                        !== -1) {
                            // suppress menu items for hgTracks links (e.g. Next/Prev map items).
                        } else {
                            var item;
                            if (title === "zoomInMore")
                                // avoid showing menu item that says
                                // "Show details for zoomInMore..." (redmine 2447)
                                item = rightClick.makeImgTag("book.png") + " Show details...";
                            else
                                item = rightClick.makeImgTag("book.png")+" Show details for "+
                                       htmlEncode(title) + "...";
                            o[item] = {onclick: function(menuItemClicked, menuObject) {
                                       rightClick.hit(menuItemClicked,menuObject,"followLink");
                                       return true; }
                            };
                            any = true;
                        }
                    }
                    if (any) {
                        menu.push($.contextMenu.separator);
                        menu.push(o);
                    }
                }
            }

            // Base Position track (ruler, also draws the sequence when zoomed in):
            // offer the DNA download page for the current view, like View > DNA Sequence
            if (rightClick.selectedMenuItem.id === "ruler") {
                menu.push($.contextMenu.separator);
                o = {};
                o[rightClick.makeImgTag("dnaIcon.png") + " View DNA Sequence"] = {
                    onclick: function(menuItemClicked, menuObject) {
                        // #dnaLink in the View menu is kept current by genomePos.set()
                        // when the view is scrolled without a page reload
                        var dnaHref = $('#dnaLink').attr('href');
                        if (dnaHref && !hgTracks.inMultiRegionSpace)
                            window.location.href = dnaHref;
                        else
                            gotoGetDnaPage();
                        return true; }
                };
                menu.push(o);
            }

            menu.push($.contextMenu.separator);
            o = {};
            o[rightClick.makeImgTag("hiddenIcon.png") + " Hide all other tracks "] = {
                onclick: function(menuItemClicked, menuObject) {
                    rightClick.hit(menuItemClicked, menuObject, "hideOthers");
                    return true; }
            };  
            menu.push(o);

            // custom tracks (id starts with "ct_", matching isCustomTrack() in the C code)
            // can be deleted here, the same as clicking their trash icon in the track list.
            var ctId = rightClick.selectedMenuItem.id;
            if (ctId && ctId.startsWith("ct_")) {
                o = {};
                // trash-can icon, inlined from printTrashIcon() in hgTracks.c so we
                // don't pay an extra http round trip for a tiny PNG icon
                var trashSvg = "<svg xmlns='http://www.w3.org/2000/svg' " +
                    "style='height:16px;vertical-align:middle;' viewBox='0 0 448 512'>" +
                    "<path d='M135.2 17.7C140.6 6.8 151.7 0 163.8 0H284.2c12.1 0 23.2 6.8 28.6 " +
                    "17.7L320 32h96c17.7 0 32 14.3 32 32s-14.3 32-32 32H32C14.3 96 0 81.7 0 64S14.3 " +
                    "32 32 32h96l7.2-14.3zM32 128H416V448c0 35.3-28.7 64-64 64H96c-35.3 0-64-28.7-64-64V128zm96 " +
                    "64c-8.8 0-16 7.2-16 16V432c0 8.8 7.2 16 16 16s16-7.2 16-16V208c0-8.8-7.2-16-16-16zm96 " +
                    "0c-8.8 0-16 7.2-16 16V432c0 8.8 7.2 16 16 16s16-7.2 16-16V208c0-8.8-7.2-16-16-16zm96 " +
                    "0c-8.8 0-16 7.2-16 16V432c0 8.8 7.2 16 16 16s16-7.2 16-16V208c0-8.8-7.2-16-16-16z'/></svg>";
                o[trashSvg + " Delete Custom Track"] = {
                    onclick: function(menuItemClicked, menuObject) {
                        rightClick.hit(menuItemClicked, menuObject, "deleteCustomTrack");
                        return true; }
                };
                menu.push(o);

                // BLAT results tracks (blatResult=on): reopen their results table in hgBlat
                var ctRec = hgTracks.trackDb[ctId];
                if (ctRec && ctRec.blatResult) {
                    o = {};
                    o[rightClick.makeImgTag("magnify.png") + " Back to BLAT results"] = {
                        onclick: function(menuItemClicked, menuObject) {
                            window.location.href = "hgBlat?blatNewPage=1&db=" +
                                encodeURIComponent(getDb()) + "&blatCt=" +
                                encodeURIComponent(ctId) + "&hgsid=" + getHgsid();
                            return true; }
                    };
                    menu.push(o);
                }
            }

            o = {};
            o[rightClick.makeImgTag("ab_up.gif") + " Move to top "] = {
                onclick: function(menuItemClicked, menuObject) {
                    rightClick.hit(menuItemClicked, menuObject, "moveTop");
                    return true; }
            };  
            menu.push(o);

            o = {};
            o[rightClick.makeImgTag("ab_down.gif") + " Move to bottom "] = {
                onclick: function(menuItemClicked, menuObject) {
                    rightClick.hit(menuItemClicked, menuObject, "moveBottom");
                    return true; }
            };
            menu.push(o);

            // hgTracks.pinnedTrack is only sent when hg.conf has pinTrackMenu=on
            if (hgTracks.pinnedTrack !== undefined) {
                o = {};
                var pinSvg = "<svg xmlns='http://www.w3.org/2000/svg' " +
                    "style='height:16px;width:16px;vertical-align:middle;' viewBox='0 0 16 16'>" +
                    "<path fill='#444' d='M5 1h6v1.5l-1 .5v4l3 2.5V11H8.75v4L8 16l-.75-1v-4H3V9.5" +
                    "L6 7V3L5 2.5z'/></svg>";
                var isPinned = (rightClick.pinnedTrack === rightClick.selectedMenuItem.id);
                o[pinSvg + (isPinned ? " Unpin this track" : " Pin this track to top of window")] = {
                    onclick: function(menuItemClicked, menuObject) {
                        rightClick.hit(menuItemClicked, menuObject, "pinTrack");
                        return true; }
                };
                menu.push(o);
            }

            if (rightClick.selectedMenuItem && rec) {
                // Add cfg options at just shy of end...
                o = {};
                if (tdbIsLeaf(rec)) {

                    if (rec.configureBy !== 'none'
                    && (!tdbIsCompositeSubtrack(rec) || rec.configureBy !== 'clickThrough')) {
                        // Note that subtracks never do clickThrough because
                        // parentTrack cfg is the desired clickThrough
                        o[rightClick.makeImgTag("wrench.png")+" Configure "+htmlEncode(rec.shortLabel)] = {
                            onclick: function(menuItemClicked, menuObject) {
                                rightClick.hit(menuItemClicked, menuObject, "hgTrackUi_popup");
                                return true; }
                        };

                    }
                    if (rec.parentTrack) {
                        o[rightClick.makeImgTag("folderWrench.png")+" Configure "+
                          htmlEncode(rec.parentLabel) + " track set..."] = {
                            onclick: function(menuItemClicked, menuObject) {
                                rightClick.hit(menuItemClicked,menuObject,"hgTrackUi_follow");
                                return true; }
                          };
                    }
                } else {

                    o[rightClick.makeImgTag("folderWrench.png")+" Configure "+htmlEncode(rec.shortLabel) +
                      " track set..."] = {
                        onclick: function(menuItemClicked, menuObject) {
                            rightClick.hit(menuItemClicked, menuObject, "hgTrackUi_follow");
                            return true; }
                      };
                    if (rec.parentTrack) {
                        // A container (e.g. multiWig) nested in a composite: also offer
                        // the parent composite's configuration.
                        o[rightClick.makeImgTag("folderWrench.png")+" Configure "+
                          htmlEncode(rec.parentLabel) + " track set..."] = {
                            onclick: function(menuItemClicked, menuObject) {
                                rightClick.hit(menuItemClicked,menuObject,"hgTrackUi_followParent");
                                return true; }
                          };
                    }
                }
                // add a toggle to hide/show the merged item(s)
                mergeTrack = rightClick.selectedMenuItem.id + ".doMergeItems";
                if (rec.hasOwnProperty(mergeTrack)) {
                    var hasMergedItems = rec[mergeTrack] === 1;
                    titleStr = rightClick.makeImgTag("wrench.png") + " ";
                    if (hasMergedItems) {
                        titleStr += "Show merged items";
                    } else {
                        titleStr += "Merge items that span the current region";
                    }
                    o[titleStr] = {onclick: function(menuItemClick, menuObject) {
                        rightClick.hit(menuItemClick, menuObject, "toggleMerge", rec);
                        return true; }
                    };
                }

		o[rightClick.makeImgTag("book.png")+" Track Description "+htmlEncode(rec.shortLabel)] = {
		    onclick: function(menuItemClicked, menuObject) {
			rightClick.hit(menuItemClicked, menuObject, "hgTrackUi_popup_description");
			return true; }
		    };

                if (rec.defaultColor) {
                    o[rightClick.makeImgTag("palette.png")+" Change Track Color"] = {
                        onclick: function(menuItemClicked, menuObject) {
                            rightClick.hit(menuItemClicked, menuObject, "changeTrackColor");
                            return true; }
                    };
                }
                if (hgTracks.clearFiltersMenu) {
                    o[rightClick.makeImgTag("wrench.png")+" Reset filters to defaults"] = {
                        onclick: function(menuItemClicked, menuObject) {
                            rightClick.hit(menuItemClicked, menuObject, "clearSettings");
                            return true; }
                    };
                }
                if (hgTracks.canColorItems && rightClick.hasItemColorsForCurrentDb()) {
                    o[rightClick.makeImgTag("palette.png")+" Clear all item colors"] = {
                        onclick: function(menuItemClicked, menuObject) {
                            rightClick.hit(menuItemClicked, menuObject, "clearItemColors");
                            return true; }
                    };
                }

                menu.push($.contextMenu.separator);
                menu.push(o);
            }

            menu.push($.contextMenu.separator);
            if (hgTracks.highlight && rightClick.clickedHighlightIdx!==null) {
                var currentlySeen = ($('#highlightItem').length > 0); 
                o = {};
                // Jumps to highlight when not currently seen in image
                var text = (currentlySeen ? " Zoom" : " Jump") + " to highlight";
                o[rightClick.makeImgTag("highlightZoom.png") + text] = {
                    onclick: rightClick.makeHitCallback('jumpToHighlight')
                };

                if ( currentlySeen ) {   // Remove only when seen
                    o[rightClick.makeImgTag("highlightRemove.png") + 
                                                               " Remove highlight"] = {
                        onclick: rightClick.makeHitCallback('removeHighlight')
                    };
                }
                menu.push(o);
            }

            if (rec.isCustomComposite)
                {
                // add delete from composite
                }
            else if ((!rec.type.startsWith("wigMaf")) &&
                (rec.type.startsWith("bigWig") || rec.type.startsWith("multiWig") || rec.type.startsWith("wig") || rec.type.startsWith("bedGraph"))) {
                o = {};
                o[" Make a New Collection with \"" + htmlEncode(rec.shortLabel) + "\""] = {
                    onclick: rightClick.makeHitCallback("newCollection")
                };  
                menu.push(o);

                if (hgTracks.collections) {
                    var ii;
                    for(ii=0; ii < hgTracks.collections.length; ii++) {
                        o = {};
                        o[" Add to \"" + htmlEncode(hgTracks.collections[ii].shortLabel) + "\""] = {
                            onclick: rightClick.makeHitCallback("addCollection")
                        };  
                        menu.push(o);
                    }
                }
                menu.push($.contextMenu.separator);
            }

            // add sort options if this is a custom composite or a wiggle-only composite
            if ((rec.isCustomComposite || parentIsAllWiggle(rec)) && tdbHasParent(rec) && tdbIsLeaf(rec)) {

                o = {};
                o[" Sort by Magnitude "] = {
                    onclick: function(menuItemClicked, menuObject) {
                        rightClick.hit(menuItemClicked, menuObject, "sortExp");
                        return true; }
                };  
                menu.push(o);

                o = {};
                o[" Sort by Similarity "] = {
                    onclick: function(menuItemClicked, menuObject) {
                        rightClick.hit(menuItemClicked, menuObject, "sortSim");
                        return true; }
                };  
                menu.push(o);

                menu.push($.contextMenu.separator);
            }

            // Add view image at end
            o = {};
            o[rightClick.makeImgTag("eye.png") + " View image"] = {
                onclick: function(menuItemClicked, menuObject) {
                    rightClick.hit(menuItemClicked, menuObject, "viewImg");
                    return true; }
            };
            menu.push(o);

            return menu;
        },
        {
            beforeShow: function(e) {
                // console.log(mapItems[rightClick.selectedMenuItem]);
                rightClick.selectedMenuItem = rightClick.findMapItem(e);
                
                // find the highlight that was clicked
                var imageX = (imageV2.imgTbl[0].getBoundingClientRect().left) + imageV2.LEFTADD;
                var xDiff = (e.clientX) - imageX;
                var clickPos = genomePos.pixelsToBases(img, xDiff, xDiff+1, hgTracks.winStart, hgTracks.winEnd, false);
                rightClick.clickedHighlightIdx = dragSelect.findHighlightIdxForPos(clickPos);

                // XXXX? posting.blockUseMap = true;
                return true;
            },
            hideTransition:'hide', // hideCallback fails if these are not defined.
            hideSpeed:10,
            hideCallback: function() {
                $('p.btn.blueButtons').removeClass('blueButtons');
                $('tr.trDraggable.greenRows').removeClass('greenRows');
            }
        });
        return;
    }
};

  //////////////////////////////////
 //// external tools           ////
//////////////////////////////////

function showExtToolDialog() {
        /* show the 'send to external tool' dialog */
        // information about external tools is stored in the extTools global list
        // defined by a <script> at the end of the body

        // remove an existing dialog box
        var extToolDialog = $("#extToolDialog").remove();

        // construct the contents
        var htmlLines = ["<ul class='indent'>"];
        var winSize = hgTracks.winEnd - hgTracks.winStart;
        for (i = 0; i < extTools.length; i++) {
            var tool = extTools[i];
            var toolId = tool[0];
            var shortLabel = tool[1];
            var longLabel = tool[2];
            var maxSize = tool[3];
            if ((maxSize===0) || (winSize < maxSize))
                {
                var url = "hgTracks?hgsid="+getHgsid()+"&hgt.redirectTool="+toolId;
                //var onclick = "$('#extToolDialog').dialog('close');";
                //htmlLines.push("<li><a onclick="+'"'+onclick+'"'+"id='extToolLink' target='_BLANK' href='"+url+"'>"+shortLabel+"</a>: <small>"+longLabel+"</small></li>");
		// onclick js code moved to jsInline
                htmlLines.push("<li><a class='extToolLink2' target='_BLANK' href='"+url+"'>"+shortLabel+"</a>: <small>"+longLabel+"</small></li>");
                }
            else
                {
                note = "<br><b>Needs zoom to &lt; "+maxSize/1000+" kbp.</b></small></span></li>";
                htmlLines.push('<li><span style="color:grey">'+shortLabel+": <small>"+longLabel+note);
                }
        }
        htmlLines.push("</ul>");
        content = htmlLines.join("");
            
        var title = hgTracks.chromName + ":" + (hgTracks.winStart+1) + "-" + hgTracks.winEnd;
        if (hgTracks.nonVirtPosition)
            title = hgTracks.nonVirtPosition;
        title += " on another website";
        $("body").append("<div id='extToolDialog' title='"+title+"'><p>" + content + "</p>");

	$('a.extToolLink2').on("click", function(){$('#extToolDialog').dialog('close');});

        // copied from the hgTrackUi function below
        var popMaxHeight = ($(window).height() - 40);
        var popMaxWidth  = ($(window).width() - 40);
        var popWidth     = 600;
        if (popWidth > popMaxWidth)
            popWidth = popMaxWidth;

        // also copied from the hgTrackUi code below
        $('#extToolDialog').dialog({
            resizable: false,
            height: popMaxHeight,
            width: popWidth,
            minHeight: 200,
            minWidth: 600,
            maxHeight: popMaxHeight,
            maxWidth: popMaxWidth,
            modal: true,
            closeOnEscape: true,
            autoOpen: false,
            buttons: { "Close": function() {
                    $(this).dialog("close");
            }},
        });
        
        $('#extToolDialog').dialog('open');
}

  /////////////////////////////////////////////////////////
 //// popupHgt popup for hgTracks  (aka modal dialog) ////
/////////////////////////////////////////////////////////
var popUpHgt = {

    whichHgTracksMethod: "",
    title: "",

    cleanup: function ()
    {  // Clean out the popup box on close
        if ($('#hgTracksDialog').html().length > 0 ) {
            // clear out html after close to prevent problems caused by duplicate html elements
            $('#hgTracksDialog').html("");
            popUpHgt.whichHgTracksMethod = "";
            popUpHgt.title = "";
        }
    },

    _uiDialogRequest: function (whichHgTracksMethod)
    { // popup cfg dialog
        popUpHgt.whichHgTracksMethod = whichHgTracksMethod;
        var myLink = "../cgi-bin/hgTracks?hgsid=" + getHgsid() + "&db=" + getDb();
        if (popUpHgt.whichHgTracksMethod === "multi-region config") {
            myLink += "&hgTracksConfigMultiRegionPage=multi-region";
            popUpHgt.title = "Configure Multi-Region View";
        }

        $.ajax({
                    type: "GET",
                    url: cart.addUpdatesToUrl(myLink),
                    dataType: "html",
                    trueSuccess: popUpHgt.uiDialog,
                    success: catchErrorOrDispatch,
                    error: errorHandler,
                    cache: false
                });
    },

    hgTracks: function (whichHgTracksMethod)
    {   // Launches the popup but shields the ajax with a waitOnFunction
        if (whichHgTracksMethod === "multi-region config" && hgTracks.mrState) {
            multiRegionDialog.open();   // hg.conf multiRegionNewUi:  built here, no request
            return;
        }
        waitOnFunction( popUpHgt._uiDialogRequest, whichHgTracksMethod);
    },

    uiDialogOk: function (popObj)
    {   // When popup closes with ok

    },

    uiDialog: function (response, status)
    {
    // Take html from hgTracks and put it up as a modal dialog.

        // make sure all links (e.g. help links) open up in a new window
        response = response.replace(/<a /ig, "<a target='_blank' ");

        var cleanHtml = response;
        //cleanHtml = stripCspHeader(cleanHtml,false); // DEBUG msg with true
        cleanHtml = stripJsFiles(cleanHtml,false);   // DEBUG msg with true
        cleanHtml = stripCssFiles(cleanHtml,false);  // DEBUG msg with true
        //cleanHtml = stripJsEmbedded(cleanHtml,false);// DEBUG msg with true // Obsolete by CSP2?
        var nonceJs = {};
        cleanHtml = stripCSPAndNonceJs(cleanHtml, false, nonceJs); // DEBUG msg with true

        cleanHtml = stripMainMenu(cleanHtml,false);  // DEBUG msg with true

        $('#hgTracksDialog').html("<div id='pop' style='font-size:.9em;'>"+ cleanHtml +"</div>");

        appendNonceJsToPage(nonceJs);


        // Strategy for popups with js:
        // - jsFiles and CSS should not be included in html.  Here they are shluped out.
        // - The resulting files ought to be loadable dynamically (with getScript()), 
        //   but this was not working nicely with the modal dialog
        //   Therefore include files must be included with hgTracks CGI !
        // - embedded js should not be in the popup box.
        // - Somethings should be in a popup.ready() function, and this is emulated below, 
        //   as soon as the cleanHtml is added
        //   Since there are many possible popup cfg dialogs, the ready should be all inclusive.

        // -- popup.ready() -- Here is the place to do things that might otherwise go
        //                     into a $('#pop').ready() routine!

        // Searching for some semblance of size suitability
        var popMaxHeight = ($(window).height() - 40);
        var popMaxWidth  = ($(window).width() - 40);
        var popWidth     = 700;
        if (popWidth > popMaxWidth)
            popWidth = popMaxWidth;

        $('#hgTracksDialog').dialog({
            ajaxOptions: {
                // This doesn't work
                cache: true
            },
            resizable: false,
            height: 'auto',
            width: popWidth,
            minHeight: 200,
            minWidth: 400,
            maxHeight: popMaxHeight,
            maxWidth: popMaxWidth,
            modal: true,
            closeOnEscape: true,
            autoOpen: false,
            buttons: { 
                /* NOT NOW
                "OK": function() {
                    popUpHgt.uiDialogOk($('#pop'));
                    $(this).dialog("close");
                }
                */
            },
            // popup.ready() doesn't seem to work in open.

            //create: function () { 
                //$(this).siblings().find(".ui-dialog-title").html('<span style="">Test </span>'); 
                //$(this).siblings().find(".ui-dialog-title").html('<span style="       visibility: hidden;"></span>'); 
            //},
            
            open: function () {
                $('#hgTracksDialog').find('.filterBy,.filterComp').each(
                    function(i) {  // ddcl.js is dropdown checklist lib support
                        if ($(this).hasClass('filterComp'))
                            ddcl.setup(this);
                        else
                            ddcl.setup(this, 'noneIsAll');
                    }
                );

            },

            close: function() {
                popUpHgt.cleanup();
            }
        });
        
    
        $('#hgTracksDialog').dialog('option' , 'title' , popUpHgt.title);
        $('#hgTracksDialog').dialog('open');

        // Initialize autocomplete for alt/fix sequence names
        autocompleteCat.init($('#singleAltHaploId'),
                             { baseUrl: 'hgSuggest?db=' + getDb() + '&type=altOrPatch&prefix=',
                               enterSelectsIdentical: true });
        // Make multi-region option inputs select their associated radio buttons
        $('input[name="manePadding"]').on("keyup", function() {
            $('#virtModeType[value="maneExons"]').prop('checked', true); });
        $('input[name="emPadding"]').on("keyup", function() {
            $('#virtModeType[value="exonMostly"]').prop('checked', true); });
        $('input[name="gmPadding"]').on("keyup", function() {
            $('#virtModeType[value="geneMostly"]').prop('checked', true); });
        $('#multiRegionsBedInput').on("keyup", function() {
            $('#virtModeType[value="customUrl"]').prop('checked', true); });
        $('#singleAltHaploId').on("keyup", function() {
            $('#virtModeType[value="singleAltHaplo"]').prop('checked', true); });

        // Customize message based on current mode
        var msg = "<em>Select a multi-region viewing mode below.</em>";  // default
        if (hgTracks.virtModeType) {
            msg = "The display is currently in <em><b> ";
            var mode = "unknown";
            if (hgTracks.virtModeType === "exonMostly") {
                msg += "exon";
            } else if (hgTracks.virtModeType == "maneExons") {
                msg += "MANE exon";
            } else if (hgTracks.virtModeType == "geneMostly") {
                msg += "gene";
            } else if (hgTracks.virtModeType == "customUrl") {
                msg += "custom regions";
            } else if (hgTracks.virtModeType == "singleAltHaplo") {
                msg += "alt haplotype";
            } 
            msg += " </b></em> view. &nbsp;&nbsp;"
                + "<em>Select a different viewing mode, or exit and return to normal view</em>.";
        }
        $('#multiRegionConfigStatusMsg').html(msg);

        // Make 'Cancel' button close dialog
        $('input[name="Cancel"]').on("click", function() {
            $('#hgTracksDialog').dialog('close');
        });
    }
};

var multiRegionDialog = {
    // The multi-region dialog behind hg.conf multiRegionNewUi, refs #38830.  It is built
    // here, from hgTracks.mrState, so that it opens without a request.  The user picks what
    // to show (exons, genes, one transcript, the items of a track, own regions, an alt
    // haplotype), a track and a padding; Show regions posts that to hgTracks as
    // virtModeType and the variables of that mode.  Three lists are asked from hgTracks
    // when they are needed:  the gene tracks (hgt.mrGeneTracks), the transcripts in view
    // (hgt.mrTranscripts) and the track search (hgt.mrTrackSearch).

    selectizes: [],     // the Selectize objects of the open dialog

    // "TP53 exons" in the Load example menu:  the 11 exons of TP53 (NM_000546), per assembly
    bedExamples: {
        hg38: "chr17 7668420 7669690 TP53_exon11\nchr17 7670608 7670715 TP53_exon10\n" +
              "chr17 7673534 7673608 TP53_exon9\nchr17 7673700 7673837 TP53_exon8\n" +
              "chr17 7674180 7674290 TP53_exon7\nchr17 7674858 7674971 TP53_exon6\n" +
              "chr17 7675052 7675236 TP53_exon5\nchr17 7675993 7676272 TP53_exon4\n" +
              "chr17 7676381 7676403 TP53_exon3\nchr17 7676520 7676622 TP53_exon2\n" +
              "chr17 7687376 7687490 TP53_exon1\n",
        hg19: "chr17 7571738 7573008 TP53_exon11\nchr17 7573926 7574033 TP53_exon10\n" +
              "chr17 7576852 7576926 TP53_exon9\nchr17 7577018 7577155 TP53_exon8\n" +
              "chr17 7577498 7577608 TP53_exon7\nchr17 7578176 7578289 TP53_exon6\n" +
              "chr17 7578370 7578554 TP53_exon5\nchr17 7579311 7579590 TP53_exon4\n" +
              "chr17 7579699 7579721 TP53_exon3\nchr17 7579838 7579940 TP53_exon2\n" +
              "chr17 7590694 7590808 TP53_exon1\n"
    },
    // "Fusion gene BCR-ABL1" in the Load example menu:  the two derivative chromosomes of the Philadelphia
    // translocation t(9;22), der(22) with the BCR-ABL1 fusion gene and der(9) with ABL1-BCR.
    // Breakpoints in BCR intron 14 (e14a2, NM_004327.4) and ABL1 intron 1 (NM_007313.3).
    // Both genes are on +; the strand is written out anyway, so the syntax is easy to see.
    svExamples: {
        hg38: "chr22:23,180,509-23,290,413 der22_BCR_exon1-14 +\n" +
              "chr9:130,854,064-130,887,675 der22_ABL1_exon2-11 +\n" +
              "chr9:130,713,043-130,854,063 der9_ABL1_exon1 +\n" +
              "chr22:23,290,414-23,318,037 der9_BCR_exon15-23 +\n",
        hg19: "chr22:23,522,696-23,632,600 der22_BCR_exon1-14 +\n" +
              "chr9:133,729,451-133,763,062 der22_ABL1_exon2-11 +\n" +
              "chr9:133,588,430-133,729,450 der9_ABL1_exon1 +\n" +
              "chr22:23,632,601-23,660,224 der9_BCR_exon15-23 +\n"
    },
    // "Fusion gene EML4-ALK" in the Load example menu:  variant 1, from inversion inv(2)(p21p23) in
    // lung cancer.  EML4 exons 1-13 (NM_019063.5, + strand) are joined to ALK exons 20-29
    // (NM_004304.5, - strand), so the ALK part is shown on the - strand.  Only shown when
    // the multi-region space is on, the only drawing that can reverse a region.
    // Written as BED6 (0-based start, strand in column 6), to show that format too.
    invExamples: {
        hg38: "chr2 42169352 42295516 EML4_exon1-13 0 +\n" +
              "chr2 29192773 29223528 ALK_exon20-29 0 -\n",
        hg19: "chr2 42396492 42522656 EML4_exon1-13 0 +\n" +
              "chr2 29415639 29446394 ALK_exon20-29 0 -\n"
    },
    geneList: null,     // the answer of hgt.mrGeneTracks, kept for the next opening

    st: function ()
    {   // the state the page was drawn with
        return hgTracks.mrState || {};
    },

    esc: function (s)
    {
        return htmlEncode(s === undefined || s === null ? "" : String(s));
    },

    card: function (value, label, descr, checked)
    {   // one choice of the Show section
        return "<label class='mrCard" + (checked ? " mrCardOn" : "") + "'>" +
               "<input type='radio' name='mrShow' value='" + value + "'" +
               (checked ? " checked" : "") + ">" +
               "<span class='mrCardLabel'>" + label + "</span>" +
               "<span class='mrCardDescr'>" + descr + "</span></label>";
    },

    exampleMenu: function (st)
    {   // the "Load example" menu above the regions box:  the examples this assembly has
        var db = getDb();
        var opts = [["bedExamples", "TP53 exons"], ["svExamples", "Fusion gene BCR-ABL1"]];
        if (st.strands)     // only the multi-region space can show the - strand
            opts.push(["invExamples", "Fusion gene EML4-ALK"]);
        opts = opts.filter(function (o) { return multiRegionDialog[o[0]][db]; });
        if (opts.length === 0)
            return "";
        return " <label for='mrExampleSel'>Load example:</label> " +
               "<select id='mrExampleSel' class='mrExampleSel'><option value=''></option>" +
               opts.map(function (o) {
                   return "<option value='" + o[0] + "'>" + o[1] + "</option>";
               }).join("") + "</select>";
    },

    section: function (cls, title, body)
    {
        return "<div class='" + cls + "'><div class='mrSection'>" + title + "</div>" +
               "<div class='mrBody'>" + body + "</div></div>";
    },

    html: function ()
    {   // the whole dialog
        var st = multiRegionDialog.st();
        var esc = multiRegionDialog.esc;
        var mode = st.mode || "default";
        // in the normal view, the choices of the last multi-region view
        var lastMode = st.lastMode || mode;
        var show = {geneMostly: "genes", maneGenes: "genes", customUrl: "regions",
                    singleAltHaplo: "altHaplo", trackItems: "track",
                    singleTrans: "transcript"}[lastMode] || "exons";
        // the last mode can be from another assembly, or need a feature that is off here:
        // then no card would be picked
        if ((show === "altHaplo" && !st.altLoc && !st.fixLoc) ||
            (show === "transcript" && !st.transcript)) {
            show = "exons";
            lastMode = "default";
        }
        var pad = {geneMostly: st.gmPadding, maneExons: st.manePadding,
                   maneGenes: st.manePadding, trackItems: st.trackPadding}[lastMode];
        if (pad === undefined)
            pad = st.emPadding;
        var h = "<div id='mrDialog' class='mrDialog'>";
        h += "<p class='mrIntro'>Show several parts of the genome side by side in one image " +
             "and hide what lies between them, for example only the exons of the genes, " +
             "without the introns. <a href='../goldenPath/help/multiRegionHelp.html' " +
             "target='_blank'>Help</a></p>";
        h += "<div class='mrSection'>Show</div><div class='mrCards'>";
        h += multiRegionDialog.card("exons", "Exons", "Show only the exons of all " +
                     "transcripts in the gene track, hide the introns", show === "exons");
        h += multiRegionDialog.card("genes", "Genes", "Show only whole genes, including " +
                     "introns, and hide the space between genes", show === "genes");
        if (st.transcript)
            h += multiRegionDialog.card("transcript", "Single transcript",
                     "Show the exons of a single transcript", show === "transcript");
        h += multiRegionDialog.card("track", "Track items",
                     "Show the items of another track, for example ENCODE cCREs or promoters",
                     show === "track");
        h += multiRegionDialog.card("regions", "My regions",
                     "Show your own list of regions", show === "regions");
        if (st.altLoc || st.fixLoc)
            h += multiRegionDialog.card("altHaplo", "Alt haplotype",
                     "Show an alternate haplotype" + (st.fixLoc ? " or fix patch" : "") +
                     ", placed on its chromosome", show === "altHaplo");
        h += "</div>";

        h += multiRegionDialog.section("mrGeneOpts", "Gene track",
             "<label for='mrGeneTrackSel'>Take the gene models from</label> " +
             "<select id='mrGeneTrackSel' class='mrSelect'>" +
             "<option value=''>Loading the gene tracks...</option></select>" +
             "<div class='mrQuickPicks'></div>");

        h += multiRegionDialog.section("mrTransOpts", "Transcript",
             "<label for='mrTranscriptSel'>Show the exons of</label> " +
             "<select id='mrTranscriptSel' class='mrTranscriptSel'>" +
             (st.transId ? "<option value='" + esc(st.transId) + "' data-chrom='" +
                           esc(st.transChrom) + "' selected>" + esc(st.transId) + "</option>"
                         : "") +
             "</select>" +
             "<div class='mrHint'>Lists the transcripts of the selected gene track that " +
             "overlap the current position.</div>" +
             "<div><input type='checkbox' id='mrTransCds'" + (st.transCds ? " checked" : "") +
             "> <label for='mrTransCds'>Coding exons only</label></div>");

        h += multiRegionDialog.section("mrTrackOpts", "Track",
             "<label for='mrTrackSel'>Take the items of</label> " +
             "<select id='mrTrackSel' class='mrSelect'>" +
             (st.track ? "<option value='" + esc(st.track) + "' selected>" +
                         esc(st.trackLabel) + "</option>" : "") +
             "</select>" +
             "<div class='mrHint'>Type a few letters of the track name. Your custom tracks " +
             "and the tracks of your hubs are included. Filters set on the track are not " +
             "applied. Tracks with more than " +
             (st.maxRegions ? Number(st.maxRegions).toLocaleString() : "500,000") +
             " items on the current chromosome cannot be used, for example dbSNP and " +
             "gnomAD.</div>");

        h += multiRegionDialog.section("mrPadOpts", "Padding",
             "<label for='mrPadding'><span class='mrPadExons'>Keep this much intron on each " +
             "side of every exon</span><span class='mrPadGenes'>Keep this much on each side " +
             "of every gene</span><span class='mrPadTrack'>Keep this much on each side of " +
             "every item</span></label> " +
             "<input type='number' id='mrPadding' class='mrPadding' min='0' value='" +
             esc(pad) + "'> bp" +
             "<div class='mrHint mrPadExons'>6 bp keeps the splice sites.</div>");

        h += multiRegionDialog.section("mrRegionOpts", "Regions",
             "<label for='mrBedInput'>Paste regions, one per line, as positions " +
             "(chr17:7,661,780-7,687,538) or as BED, or a URL to a BED file:</label>" +
             multiRegionDialog.exampleMenu(st) + "<br>" +
             "<textarea id='mrBedInput' rows='6' class='mrTextarea' " +
             "placeholder='chr17:7,661,780-7,687,538'>" + esc(st.bedText) + "</textarea>" +
             "<div class='mrHint'>A position line can have a name after it, e.g. " +
             "<code>chr17:7,661,780-7,687,538 TP53</code>. " +
             "The regions are shown in the order of your list, so you " +
             "can also show a fusion gene or a structural variant, e.g. the parts of a " +
             "translocation side by side." +
             (st.strands ?
                 " Add <code>-</code> after the name to show a region on " +
                 "the reverse strand, e.g. the inverted part of a fusion gene." : "") +
             "</div>" +
             (st.showAll ? "<div><input type='checkbox' id='mrShowAll'" +
                           (st.showAllRegions ? " checked" : "") + "> <label for='mrShowAll'>" +
                           "Zoom out to show all regions at once</label></div>" : ""));

        if (st.altLoc || st.fixLoc)
            h += multiRegionDialog.section("mrAltOpts", "Alternate haplotype",
                 "<label for='singleAltHaploId'>Name of the alternate haplotype" +
                 (st.fixLoc ? " or fix patch" : "") + ":</label> " +
                 "<input type='text' id='singleAltHaploId' size='40' value='" +
                 esc(st.haplo) + "'>");

        h += multiRegionDialog.section("mrDisplayOpts", "Display",
             "<div class='mrExonNumOpt'><input type='checkbox' id='mrExonNumbers'" +
             (st.exonNumbers !== false ? " checked" : "") +
             "> <label for='mrExonNumbers'>Number the exons above the ruler</label></div>" +
             "<div class='mrRegionLabelOpt'><input type='checkbox' id='mrRegionLabels'" +
             (st.regionLabels !== false ? " checked" : "") +
             "> <label for='mrRegionLabels'>Label each region above the ruler with its " +
             "name or position</label></div>" +
             "<div><input type='checkbox' id='mrAltHighlight'" +
             (st.altHighlight ? " checked" : "") +
             "> <label for='mrAltHighlight'>Shade every other region light blue</label></div>");

        h += "<div class='mrFooter'>";
        if (mode !== "default")
            h += "<button type='button' id='mrExit' class='gbButton' title='Go back to the " +
                 "normal view of one region of the genome'>Exit multi-region view</button>";
        h += "<span class='mrFooterButtons'>" +
             "<button type='button' id='mrCancel'>Cancel</button> " +
             "<button type='button' id='mrSubmit' title='Show the genome as set above'>" +
             "Show regions</button></span></div>";
        h += "</div>";
        return h;
    },

    show: function ()
    {   // which card is picked
        return $('#mrDialog input[name="mrShow"]:checked').val();
    },

    update: function ()
    {   // show the sections that belong to the picked card
        var show = multiRegionDialog.show();
        var gene = (show === "exons" || show === "genes" || show === "transcript");
        $('#mrDialog .mrCard').each(function () {
            $(this).toggleClass('mrCardOn', $(this).find('input').prop('checked'));
        });
        $('#mrDialog .mrGeneOpts').toggle(gene);
        $('#mrDialog .mrTransOpts').toggle(show === "transcript");
        $('#mrDialog .mrTrackOpts').toggle(show === "track");
        $('#mrDialog .mrPadOpts').toggle(show === "exons" || show === "genes" || show === "track");
        $('#mrDialog .mrPadExons').toggle(show === "exons");
        $('#mrDialog .mrPadGenes').toggle(show === "genes");
        $('#mrDialog .mrPadTrack').toggle(show === "track");
        $('#mrDialog .mrExonNumOpt').toggle(show === "exons" || show === "transcript");
        $('#mrDialog .mrRegionLabelOpt').toggle(show === "regions" || show === "track");
        $('#mrDialog .mrRegionOpts').toggle(show === "regions");
        $('#mrDialog .mrAltOpts').toggle(show === "altHaplo");
        $('#mrDialog .mrError').remove();
        $('#mrSubmit').text(show === "altHaplo" ? "Show haplotype" :
                            (show === "transcript" ? "Show transcript" : "Show regions"));
        if (show === "transcript")
            multiRegionDialog.loadTranscripts();
    },

    error: function (where, msg)
    {   // show msg under the element where
        $('#mrDialog .mrError').remove();
        $('<div class="mrError"></div>').text(msg).insertAfter(where);
    },

    padding: function ()
    {   // the padding box as a number, 0 if empty or negative
        var pad = parseInt($('#mrPadding').val(), 10);
        return (isNaN(pad) || pad < 0) ? 0 : pad;
    },

    geneValue: function ()
    {   // the gene track picked:  B|track for a bigGenePred track, T|table for a genePred one
        return $('#mrGeneTrackSel').val() || "";
    },

    vars: function (exit)
    {   // The variables to send to hgTracks, or null if something is missing.
        var v = {};
        v.emAltHighlight = $('#mrAltHighlight').prop('checked') ? 1 : 0;
        v.mrExonNumbers = $('#mrExonNumbers').prop('checked') ? 1 : 0;
        v.mrRegionLabels = $('#mrRegionLabels').prop('checked') ? 1 : 0;
        if (exit) {
            v.virtModeType = "default";
            return v;
        }
        var show = multiRegionDialog.show();
        if (v.mrRegionLabels && (show === "regions" || show === "track")) {
            // the labels are drawn by the base position track:  switch it on, and without
            // a choice of the user, leave its three-frame translation off
            var st = multiRegionDialog.st();
            if (st.rulerHidden)
                v.ruler = "dense";
            if (!st.codonsInCart)
                v["hgt.baseShowCodons"] = 0;
        }
        var pad = multiRegionDialog.padding();
        var gene = multiRegionDialog.geneValue();
        var isBig = gene.startsWith("B|");
        var geneName = gene.substring(2);
        if ((show === "exons" || show === "genes" || show === "transcript") && gene === "") {
            multiRegionDialog.error($('#mrGeneTrackSel').parent(), "Please pick a gene track first.");
            return null;
        }
        if (show === "exons" || show === "genes") {
            if (isBig) {
                v.virtModeType = (show === "exons" ? "maneExons" : "maneGenes");
                v.mrBigGeneTrack = geneName;
                v.manePadding = pad;
            } else {
                v.virtModeType = (show === "exons" ? "exonMostly" : "geneMostly");
                v.emGeneTable = geneName;
                v[show === "exons" ? "emPadding" : "gmPadding"] = pad;
            }
        } else if (show === "transcript") {
            var opt = $('#mrTranscriptSel option:selected');
            if (opt.length === 0 || !opt.val()) {
                multiRegionDialog.error($('#mrTranscriptSel'), "Please pick a transcript first.");
                return null;
            }
            v.virtModeType = "singleTrans";
            v.singleTransId = opt.val();
            v.singleTransTable = geneName;
            v.singleTransChrom = opt.attr('data-chrom');
            v.singleTransCds = $('#mrTransCds').prop('checked') ? 1 : 0;
        } else if (show === "track") {
            var track = $('#mrTrackSel').val();
            if (!track) {
                multiRegionDialog.error($('#mrTrackSel').parent(), "Please pick a track first.");
                return null;
            }
            v.virtModeType = "trackItems";
            v.mrTrack = track;
            v.mrTrackPadding = pad;
        } else if (show === "regions") {
            v.virtModeType = "customUrl";
            v.multiRegionsBedInput = multiRegionDialog.positionsToBed($('#mrBedInput').val());
            if ($('#mrShowAll').length)
                v.virtWinFull = $('#mrShowAll').prop('checked') ? 1 : 0;
        } else if (show === "altHaplo") {
            v.virtModeType = "singleAltHaplo";
            v.singleAltHaploId = $('#singleAltHaploId').val();
        }
        return v;
    },

    positionsToBed: function (text)
    {   // Lines like chr17:7,661,780-7,687,538, optionally with a name after them, become
        // BED lines (start minus one), refs #25750.  Other lines (BED, a URL) are kept.
        // hgTracks wants the same number of columns on every line, so when one position
        // has a name, the others are named by their position.  A "+" or "-" after the
        // name (or after the position) is the strand, and makes every line BED6.
        var anyName = false, anyStrand = false;
        var lines = text.split(/\r?\n/).map(function (line) {
            // the name is one word, as in BED
            var m = line.trim().match(/^([^\s:]+):([\d,]+)-([\d,]+)(?:\s+(\S+))?(?:\s+(\S+))?.*$/);
            if (!m)
                return line;
            var start = parseInt(m[2].replace(/,/g, ''), 10);
            var end = parseInt(m[3].replace(/,/g, ''), 10);
            if (isNaN(start) || isNaN(end) || start < 1 || end < start)
                return line;    // hgTracks says what is wrong with it
            var name = m[4], strand = m[5];
            if (name === "+" || name === "-") {
                strand = name;
                name = undefined;
            }
            if (strand !== "+" && strand !== "-")
                strand = undefined;
            if (name)
                anyName = true;
            if (strand)
                anyStrand = true;
            return {chrom: m[1], start: start - 1, end: end, name: name, strand: strand};
        });
        return lines.map(function (b) {
            if (typeof b === "string")
                return b;
            var bed = b.chrom + "\t" + b.start + "\t" + b.end;
            if (anyName || anyStrand)
                bed += "\t" + (b.name || b.chrom + ":" + (b.start + 1) + "-" + b.end);
            if (anyStrand)
                bed += "\t0\t" + (b.strand || "+");
            return bed;
        }).join("\n");
    },

    submit: function (exit)
    {   // post the dialog to hgTracks
        var v = multiRegionDialog.vars(exit);
        if (v === null)
            return;
        v.hgsid = getHgsid();
        v.db = getDb();
        var form = $('<form method="POST"></form>').attr('action', '../cgi-bin/hgTracks');
        Object.keys(v).forEach(function (name) {
            $('<input type="hidden">').attr('name', name).val(v[name]).appendTo(form);
        });
        form.appendTo('body').trigger('submit');
    },

    fetchJson: function (params)
    {   // ask hgTracks for one of the dialog's lists
        var url = '../cgi-bin/hgTracks?hgsid=' + encodeURIComponent(getHgsid()) +
                  '&db=' + encodeURIComponent(getDb());
        Object.keys(params).forEach(function (name) {
            url += '&' + name + '=' + encodeURIComponent(params[name]);
        });
        return fetch(url, {credentials: 'same-origin'}).then(function (resp) {
            if (!resp.ok)
                throw new Error('HTTP ' + resp.status);
            return resp.json();
        });
    },

    loadGeneTracks: function ()
    {   // fill the gene track menu and the quick picks
        if (multiRegionDialog.geneList)
            multiRegionDialog.fillGeneTracks(multiRegionDialog.geneList);
        else
            multiRegionDialog.fetchJson({'hgt.mrGeneTracks': 1})
                .then(function (data) {
                    if (data.error)
                        throw new Error(data.error);
                    multiRegionDialog.geneList = data;
                    multiRegionDialog.fillGeneTracks(data);
                })
                .catch(function (err) {
                    $('#mrGeneTrackSel').html("<option value=''>Could not load the gene tracks</option>");
                    if (window.console)
                        console.log("multi-region gene tracks: " + err);
                });
    },

    fillGeneTracks: function (data)
    {
        if (!$('#mrDialog').length)
            return;     // closed meanwhile
        var esc = multiRegionDialog.esc;
        var items = data.items || [];
        if (items.length === 0) {
            // no gene track here:  the gene choices go, own regions is picked
            $('#mrDialog input[name="mrShow"]').filter('[value="exons"],[value="genes"],' +
                '[value="transcript"]').closest('.mrCard').remove();
            if (!multiRegionDialog.show())
                $('#mrDialog input[name="mrShow"][value="regions"]').prop('checked', true);
            multiRegionDialog.update();
            return;
        }
        // the gene track picked now; without B| or T| either kind
        var cur = multiRegionDialog.st().gene || "";
        var curValue = "";
        items.forEach(function (it) {
            if (curValue === "" && (it.value === cur || it.value.substring(2) === cur))
                curValue = it.value;
        });
        if (curValue === "")
            curValue = items[0].value;
        var h = "", group = null;
        items.forEach(function (it) {
            if (it.group !== group) {
                h += (group === null ? "" : "</optgroup>") +
                     "<optgroup label='" + esc(it.group) + "'>";
                group = it.group;
            }
            h += "<option value='" + esc(it.value) + "'" +
                 (it.value === curValue ? " selected" : "") + ">" + esc(it.text) + "</option>";
        });
        $('#mrGeneTrackSel').html(h + "</optgroup>");
        var q = (data.quick || []).map(function (it) {
            return "<a href='#' class='mrQuickPick' data-value='" + esc(it.value) +
                   "' title='" + esc(it.title) + "'>" + esc(it.label) + "</a>";
        });
        $('#mrDialog .mrQuickPicks').html(q.length ? "Quick pick: " + q.join(" | ") : "");
        $('#mrDialog .mrQuickPick').on('click', function (ev) {
            ev.preventDefault();
            var value = $(this).attr('data-value');
            var ss = $('#mrGeneTrackSel')[0].selectize;
            if (ss)
                ss.setValue(value);
            else
                $('#mrGeneTrackSel').val(value).trigger('change');
        });
        var geneChanged = function () {
            multiRegionDialog.markQuickPick();
            if (multiRegionDialog.show() === "transcript")
                multiRegionDialog.loadTranscripts();
        };
        $('#mrGeneTrackSel').on('change', geneChanged);
        multiRegionDialog.makeSelectize($('#mrGeneTrackSel'), {
            maxOptions: 100000,
            respect_word_boundaries: false
        });
        // Selectize does not always pass its changes on to the select element, e.g. after
        // a quick pick, so the transcript menu kept the list of the old track.
        var geneSs = $('#mrGeneTrackSel')[0].selectize;
        if (geneSs)
            geneSs.on('change', geneChanged);
        multiRegionDialog.markQuickPick();
        if (multiRegionDialog.show() === "transcript")
            multiRegionDialog.loadTranscripts();
    },

    markQuickPick: function ()
    {   // the quick pick of the gene track that is picked is bold
        var value = multiRegionDialog.geneValue();
        $('#mrDialog .mrQuickPick').each(function () {
            $(this).toggleClass('mrQuickOn', $(this).attr('data-value') === value);
        });
    },

    viewPosition: function ()
    {   // the part of the genome in view, as chrom:start-end
        var pos = $('#positionDisplay').text().replace(/,/g, '').trim();
        if (pos.startsWith("multi:") && hgTracks.nonVirtPosition)
            return hgTracks.nonVirtPosition;    // the server wants a real chromosome
        return pos;
    },

    loadTranscripts: function ()
    {   // fill the transcript menu with the transcripts of the gene track in view
        var gene = multiRegionDialog.geneValue();
        if (gene === "")
            return;
        var sel = $('#mrTranscriptSel');
        var keep = sel.val() || multiRegionDialog.st().transId;
        if (sel.attr('data-for') === gene)
            return;     // already the list of this track
        sel.attr('data-for', gene);
        sel.html("<option value=''>Loading the transcripts...</option>");
        multiRegionDialog.fetchJson({'hgt.mrTranscripts': gene.substring(2),
                                     'hgt.mrPos': multiRegionDialog.viewPosition()})
            .then(function (data) {
                if (data.error)
                    throw new Error(data.error);
                var esc = multiRegionDialog.esc;
                var items = data.items || [];
                if (items.length === 0) {
                    sel.html("<option value=''>No transcripts of this track in view</option>");
                    return;
                }
                var h = "";
                items.forEach(function (it) {
                    h += "<option value='" + esc(it.value) + "' data-chrom='" + esc(it.chrom) +
                         "'" + (it.value === keep ? " selected" : "") + ">" + esc(it.text) +
                         "</option>";
                });
                if (data.more)
                    h += "<option value='' disabled>More transcripts in view, zoom in to " +
                         "see them</option>";
                sel.html(h);
            })
            .catch(function (err) {
                sel.html("<option value=''>Could not load the transcripts</option>");
                if (window.console)
                    console.log("multi-region transcripts: " + err);
            });
    },

    trackLoader: function (query, callback)
    {   // Selectize load function of the track menu:  ask hgTracks for the matching tracks
        var self = this;
        multiRegionDialog.fetchJson({'hgt.mrTrackSearch': query})
            .then(function (data) {
                // Answers can arrive out of order, e.g. the list for the empty box (asked
                // for on focus) after the one for what was typed since.  Drop a stale one.
                if (query !== self.$control_input.val()) {
                    callback();
                    return;
                }
                var items = data.items || [];
                if (data.total > items.length)
                    items.push({value: '\u0000more', disabled: true, descr: '',
                                text: (data.total - items.length).toLocaleString() +
                                      ' more, type more to narrow the list'});
                // only show this answer, but keep the selected track
                Object.keys(self.options).forEach(function (value) {
                    if (self.items.indexOf(value) < 0)
                        delete self.options[value];
                });
                self.sifter.items = self.options;
                self.renderCache = {};
                self.loadedSearches = {};
                callback(items);
            })
            .catch(function () {
                callback();
            });
    },

    makeSelectize: function (sel, config)
    {   // make sel a Selectize dropdown, if Selectize is loaded
        if (typeof $.fn.selectize === 'undefined' || typeof tbTypeToSearch === 'undefined')
            return;
        sel.selectize(tbTypeToSearch(config));
        var ss = sel[0].selectize;
        if (ss) {
            multiRegionDialog.selectizes.push(ss);
            tbDropdowns.push(ss);   // so that opening one closes the other
        }
    },

    cleanup: function ()
    {   // remove the Selectize dropdowns, which live in the body, and the dialog
        multiRegionDialog.selectizes.forEach(function (ss) {
            var i = tbDropdowns.indexOf(ss);
            if (i >= 0)
                tbDropdowns.splice(i, 1);
            ss.destroy();
        });
        multiRegionDialog.selectizes = [];
        $('#mrDialogBox').remove();
    },

    open: function ()
    {   // build the dialog and show it
        multiRegionDialog.cleanup();
        var box = $("<div id='mrDialogBox'></div>").html(multiRegionDialog.html());
        $('body').append(box);
        box.dialog({
            title: "Multi-region view",
            modal: true,
            resizable: false,
            width: Math.min(Math.round($(window).width() * 0.9), $(window).width() - 40),
            height: 'auto',
            maxHeight: Math.round($(window).height() * 0.95),
            closeOnEscape: true,
            close: function () {
                multiRegionDialog.cleanup();
            }
        });
        $('#mrDialog input[name="mrShow"]').on('change', multiRegionDialog.update);
        $('#mrDialog .mrPadding').on('keydown', function (ev) {
            if (ev.key === "Enter") {
                ev.preventDefault();
                multiRegionDialog.submit(false);
            }
        });
        $('#mrSubmit').on('click', function () { multiRegionDialog.submit(false); });
        $('#mrExit').on('click', function () { multiRegionDialog.submit(true); });
        $('#mrCancel').on('click', function () { box.dialog('close'); });
        $('#mrExampleSel').on('change', function () {
            var examples = multiRegionDialog[$(this).val()];
            if (examples)
                $('#mrBedInput').val(examples[getDb()]);
            $(this).val("");    // the menu is a row of buttons, not a setting
        });
        multiRegionDialog.makeSelectize($('#mrTrackSel'), {
            placeholder: 'Type to search all tracks',
            valueField: 'value',
            labelField: 'text',
            searchField: ['text', 'descr'],
            maxOptions: 1000,
            preload: 'focus',
            loadThrottle: 250,
            load: multiRegionDialog.trackLoader,
            // the server has matched every word already, show all it sent
            score: function () { return function () { return 1; }; },
            render: {
                option: function (item, escape) {
                    return '<div class="option"><b>' + escape(item.text) + '</b>' +
                           (item.descr ? '<br><span class="mrOptDescr">' + escape(item.descr) +
                                         '</span>' : '') + '</div>';
                }
            }
        });
        if ($('#singleAltHaploId').length)
            autocompleteCat.init($('#singleAltHaploId'),
                                 { baseUrl: 'hgSuggest?db=' + getDb() + '&type=altOrPatch&prefix=',
                                   enterSelectsIdentical: true, hideGenomeRequest: true });
        multiRegionDialog.update();
        multiRegionDialog.fixHeight(box);
        multiRegionDialog.loadGeneTracks();
    },

    fixHeight: function (box)
    {   // the sections differ in length; give the dialog the height of the longest card,
        // so it does not grow and shrink while the user clicks through the cards
        var radios = $('#mrDialog input[name="mrShow"]');
        var picked = radios.filter(':checked');
        var maxH = 0;
        radios.each(function () {
            $(this).prop('checked', true);
            multiRegionDialog.update();
            maxH = Math.max(maxH, box.height());
        });
        radios.prop('checked', false);
        picked.prop('checked', true);
        multiRegionDialog.update();
        var room = Math.round($(window).height() * 0.95) -
                   (box.parent().outerHeight() - box.outerHeight());    // title and buttons
        box.css('min-height', Math.min(maxH, room) + 'px');
        box.dialog('option', 'position', {my: 'center', at: 'center', of: window});
    }
};

var popUpHgcOrHgGene = {

    whichHgcMethod: "", // either hgc or hgGene or whatever else
    table: "", // the g= parameter
    title: "",
    saveAllVars: null, // when a click brings up hgTrackUi or something else with a form
    loadingId: null, // the id of the loading overlay
    href: "", // the link we're populating the pop up with

    cleanup: function ()
    {  // Clean out the popup box on close
        if ($('#hgcDialog').html().length > 0 ) {
            // clear out html after close to prevent problems caused by duplicate html elements
            $('#hgcDialog').html("");
            popUpHgcOrHgGene.whichHgcMethod = "";
            popUpHgcOrHgGene.title = "";
            popUpHgcOrHgGene.table = "";
            if (loadingId) {
                hideLoadingImage(loadingId);
            }
        }
    },

    _uiDialogRequest: function (table, href)
    { // popup cfg dialog
        let cgi = parseUrl(href).pathInfo.split('/')[1];
        popUpHgcOrHgGene.whichHgcMethod = cgi;
        // the table name gets passed in
        popUpHgcOrHgGene.table = table;
        popUpHgcOrHgGene.title  = hgTracks.trackDb[table].shortLabel;
        popUpHgcOrHgGene.href = href;
        var rec = hgTracks.trackDb[table];
        if (popUpHgcOrHgGene.whichHgcMethod === "hgTrackUi" && rec && rec.configureBy) {
            if (rec.configureBy === 'none')
                return;
            else if (rec.configureBy === 'clickThrough') {
                window.location = cart.addUpdatesToUrl(href);
                return;
            }  // default falls through to configureBy popup
        }
        loadingId = showLoadingImage("imgTbl");
        $.ajax({
                    type: "GET",
                    url: cart.addUpdatesToUrl(href),
                    dataType: "html",
                    trueSuccess: popUpHgcOrHgGene.uiDialog,
                    success: catchErrorOrDispatch,
                    error: errorHandler,
                    loadingId: loadingId,
                    cache: true
                });
    },

    hgc: function (table, url)
    {   // Launches the popup but shields the ajax with a waitOnFunction
        if (typeof doHgcInPopUp !== 'undefined' && doHgcInPopUp === true) {
            waitOnFunction(popUpHgcOrHgGene._uiDialogRequest, table, url);
        } else {
            window.location = cart.addUpdatesToUrl(url);
        }
    },

    uiDialogOk: function (trackName)
    {
        // See popUp.uiDialogOk for a detailed explanation of the below vis-setting
        // code
        var rec = hgTracks.trackDb[trackName];
        var subtrack = tdbIsSubtrack(rec) ? trackName : undefined;  // subtrack vis rules differ
        var allVars = getAllVars($('#hgcDialog'), subtrack );
        var changedVars = varHashChanges(allVars,popUpHgcOrHgGene.saveAllVars);

        // special case these hprc tracks that allow you to turn on different tracks
        if (trackName.startsWith("hprcDeletions") || trackName.startsWith("hprcInserts") ||
                trackName.startsWith("hprcArr") || trackName.startsWith("hprcDouble")) {
            trackName = "chainHprc";
        }
        var newVis = changedVars[trackName];
        // subtracks do not have "hide", thus '[]'
        var hide = (newVis && (newVis === 'hide' || newVis === '[]'));
        if ( ! normed($('#imgTbl')) ) { // On findTracks or config page
            if (objNotEmpty(changedVars))
                cart.setVarsObj(changedVars);
        }
        else {  // On image page
            if (hide) {
                if (objNotEmpty(changedVars))
                    cart.setVarsObj(changedVars);
                $(document.getElementById('tr_' + trackName)).remove();
                imageV2.afterImgChange(true);
                cart.updateSessionPanel();
            } else {
                // Keep local state in sync if user changed visibility
                if (newVis) {
                    vis.update(trackName, newVis);
                }
                if (objNotEmpty(changedVars)) {
                    var urlData = cart.varsToUrlData(changedVars);
                    if (imageV2.mapIsUpdateable) {
                        imageV2.requestImgUpdate(trackName,urlData,"fake");
                    } else {
                        window.location = "../cgi-bin/hgTracks?" + urlData + "&hgsid=" + getHgsid();
                    }
                }
            }
        }
    },

    uiDialog: function (response, status)
    {
    // Take html from hgc/hgGene and put it up as a modal dialog.

        // make sure all links (e.g. help links) open up in a new window
        //response = response.replace(/<a /ig, "<a target='_blank' ");

        var cleanHtml = response;
        cleanHtml = stripJsFiles(cleanHtml,false);   // DEBUG msg with true
        cleanHtml = stripCssFiles(cleanHtml,false);  // DEBUG msg with true
        var nonceJs = {};
        cleanHtml = stripCSPAndNonceJs(cleanHtml, false, nonceJs); // DEBUG msg with true
        cleanHtml = stripMainMenu(cleanHtml, false, nonceJs); // DEBUG msg with true

        // this is dumb but all relative links need to be stripped of _target = blank so we
        // can jump down the page rather than out to a new tab
        cleanHtml = cleanHtml.replace(/_target ?= ?["']blank["']/g,"");

        // "Share a link" at the top of the popup: shares a link to this details page
        // (the hgc URL with the hgsid stripped), handled by topLinks.js.
        var shareBar = "<div id='hgcShareBar' style='margin:0 0 8px 0; text-align:right;'>" +
            "<a id='hgcShareLink' href='#'>Share a link</a></div>";
        $('#hgcDialog').html("<div id='pop' style='font-size:1.1em;'>"+ shareBar + cleanHtml +"</div>");
        $('#hgcShareLink').on("click", function(e) {
            e.preventDefault();
            // Share the details-page URL with hgsid stripped; keep (or add) db so it opens
            // standalone, and note that the link shows the page, not the user's active tracks.
            // If this track lives inside superTracks, force each of them to "show" in the
            // link too -- superTracks default to hide, so without this the linked-to track
            // would come up invisible on a fresh page load.
            if (window.topLinks && window.topLinks.shareUrl) {
                var rec = hgTracks.trackDb[popUpHgcOrHgGene.table];
                window.topLinks.shareUrl(popUpHgcOrHgGene.href,
                    {ensureDb: getDb(), pageNote: true, superTrack: rec && rec.superTrack});
            }
        });
        appendNonceJsToPage(nonceJs);
        let subtrack = tdbIsSubtrack(hgTracks.trackDb[popUpHgcOrHgGene.table]) ? popUpHgcOrHgGene.table : "";
        popUpHgcOrHgGene.saveAllVars = getAllVars( $('#hgcDialog'), subtrack );



        // Strategy for popups with js:
        // - jsFiles and CSS should not be included in html.  Here they are shluped out.
        // - The resulting files ought to be loadable dynamically (with getScript()),
        //   but this was not working nicely with the modal dialog
        //   Therefore include files must be included with hgc CGI !
        // - embedded js should not be in the popup box.
        // - Somethings should be in a popup.ready() function, and this is emulated below,
        //   as soon as the cleanHtml is added
        //   Since there are many possible popup cfg dialogs, the ready should be all inclusive.

        // -- popup.ready() -- Here is the place to do things that might otherwise go
        //                     into a $('#pop').ready() routine!

        // Searching for some semblance of size suitability
        var popMaxHeight = (window.innerHeight - (window.innerHeight * 0.15)); // make 15% of the bottom of the screen still visible
        var popMaxWidth     = (window.innerWidth - (window.innerWidth * 0.1)); // take up 90% of the window

        // Create dialog buttons for UI popup
        // this could be more buttons later
        var uiDialogButtons = {};
        uiDialogButtons.Close = function() {
            // if there was a form to submit, submit it:
            popUpHgcOrHgGene.uiDialogOk(popUpHgcOrHgGene.table);
            $(this).dialog("close");
        };

        let openIcon = "<a class='dialogNewWindowIcon' target='_blank' href='" + popUpHgcOrHgGene.href + "'><svg xmlns='http://www.w3.org/2000/svg' width='15' height='15' viewBox='0 0 512 512'><!--!Font Awesome Free 6.5.2 by @fontawesome - https://fontawesome.com License - https://fontawesome.com/license/free Copyright 2024 Fonticons, Inc.--><path d='M320 0c-17.7 0-32 14.3-32 32s14.3 32 32 32h82.7L201.4 265.4c-12.5 12.5-12.5 32.8 0 45.3s32.8 12.5 45.3 0L448 109.3V192c0 17.7 14.3 32 32 32s32-14.3 32-32V32c0-17.7-14.3-32-32-32H320zM80 32C35.8 32 0 67.8 0 112V432c0 44.2 35.8 80 80 80H400c44.2 0 80-35.8 80-80V320c0-17.7-14.3-32-32-32s-32 14.3-32 32V432c0 8.8-7.2 16-16 16H80c-8.8 0-16-7.2-16-16V112c0-8.8 7.2-16 16-16H192c17.7 0 32-14.3 32-32s-14.3-32-32-32H80z'/></svg></a>";
        let titleText = htmlEncode(hgTracks.trackDb[popUpHgcOrHgGene.table].shortLabel) +
                        " (Item Details)" + openIcon;

        $('#hgcDialog').dialog({
            resizable: false,
            height: popMaxHeight,
            width: popMaxWidth,
            minHeight: 200,
            minWidth: 400,
            modal: true,
            closeOnEscape: true,
            autoOpen: false,
            buttons: uiDialogButtons,

            open: function (event) {
                // fix popup to a location -- near the top and somewhat centered on the browser image
                $(event.target).parent().css('position', 'fixed');
                $(event.target).parent().css('top', '10%');
                $('#hgcDialog').find('.filterBy,.filterComp').each(
                    function(i) {  // ddcl.js is dropdown checklist lib support
                        if ($(this).hasClass('filterComp'))
                            ddcl.setup(this);
                        else
                            ddcl.setup(this, 'noneIsAll');
                    }
                );
            },

            close: function() {
                popUpHgcOrHgGene.cleanup();
            },
            title: function() {
                this.innerHTML = titleText;
            }
        });

        // override the _title function to show custom html:
        //$('#hgcDialog').dialog('option' , 'title', titleText);
        $('#hgcDialog').dialog('open');
        // if there is anything on the hgc page that would normally run
        // on document.ready, run it now
        hgc.initPage();
        document.addEventListener('click', e => {
            // if we clicked outside of the pop up, close the popup
            // Use contains() instead of coordinates because native browser
            // dropdowns (select elements) render outside the dialog bounds
            let dialogEl = document.getElementById("hgcDialog");
            if (!dialogEl) return;
            let dialogContainer = dialogEl.parentElement;
            if (dialogContainer && !dialogContainer.contains(e.target)) {
                $("#hgcDialog").dialog("close");
            }
        });

        // Customize message based on current mode
        // Make 'Cancel' button close dialog
        $('input[name="Cancel"]').on("click", function() {
            $('#hgcDialog').dialog('close');
        });
    }
};

// Show the exported data hubs popup
function showExportedDataHubsPopup() {
    let popUp = document.getElementById("exportedDataHubsPopup");
    title = popUp.title;
    if (title.length === 0 && popUp.getAttribute("mouseovertext") !== "") {title = popUp.getAttribute("mouseovertext");}
    $('#exportedDataHubsPopup').dialog({resizable: false, width:'650', title: title});
}

// Show the recommended track sets popup
function showRecTrackSetsPopup() {
    // Update links with current position
    $('a.recTrackSetLink').each(function() {
        var $this = $(this);
        var link = $this.attr("href").replace(/position=.*/, 'position=');
        $this.attr("href", link + genomePos.original);
    });
    $('#recTrackSetsPopup').dialog({resizable: false, width:'650'});
}

function removeSessionPanel() {
    $('#recTrackSetsPanel').remove();
    setCartVar("hgS_otherUserSessionLabel", "off", null, false);
}

// A function to show the keyboard help dialog box, bound to ? and called from the menu bar
function showHotkeyHelp() {
    $("#hotkeyHelp").dialog({width:'600', resizable: false});
}

// A function to add an entry for the keyboard help dialog box to the menubar 
// and add text that indicates the shortcuts to many static menubar items as suggested by good old IBM CUA/SAA
function addKeyboardHelpEntries() {
    var html = '<li><a id="keybShorts" title="List all possible keyboard shortcuts" href="#">Keyboard Shortcuts</a><span class="shortcut">?</span></li>';
    $('#help .last').before(html);
    $("#keybShorts").on("click", function(){showHotkeyHelp();} );

    html = '<span class="shortcut">s s</span>';
    $('#sessionsMenuLink').after(html);

    html = '<span class="shortcut">p s</span>';
    $('#publicSessionsMenuLink').after(html);

    html = '<span class="shortcut">c t</span>';
    $('#customTracksMenuLink').after(html);

    html = '<span class="shortcut">t c</span>';
    $('#customCompositeMenuLink').after(html);

    html = '<span class="shortcut">t h</span>';
    $('#trackHubsMenuLink').after(html);

    html = '<span class="shortcut">t b</span>';
    $('#blatMenuLink').after(html);

    html = '<span class="shortcut">t t</span>';
    $('#tableBrowserMenuLink').after(html);

    html = '<span class="shortcut">t i</span>';
    $('#ispMenuLink').after(html);

    html = '<span class="shortcut">t s</span>';
    $('#trackSearchMenuLink').after(html);

    html = '<span class="shortcut">c f</span>';
    $('#configureMenuLink').after(html);

    html = '<span class="shortcut">c r</span>';
    $('#cartResetMenuLink').after(html);
}

// The hgc Get DNA URL for the view, or null if the position cannot be read.
function getDnaPageUrl() {
    // hgc's l= is 0-based.  hgTracks.winStart already is; the position box and
    // nonVirtPosition are 1-based, as a user reads them, so take one off those.
    var position = hgTracks.chromName+":"+hgTracks.winStart+"-"+hgTracks.winEnd;
    var oneBased = false;
    if (hgTracks.virtualSingleChrom && (hgTracks.chromName.search("multi") === 0)) {
        position = genomePos.get().replace(/,/g,'');
        oneBased = true;
    } else if ((hgTracks.windows || hgTracks.inMultiRegionSpace) && hgTracks.nonVirtPosition) {
        // a multi-region space is drawn on "multi", which hgc has no sequence for, so
        // ask for the source position the position box shows.  refs #37788
        position = hgTracks.nonVirtPosition;
        oneBased = true;
    }
    var pos = parsePosition(position);
    if (pos) {
        var start = oneBased ? pos.start - 1 : pos.start;
        // The same shape as the View menu link, &o= included, so genomePos.set() can
        // still rewrite the link after this has replaced it.
        var url = "hgc?hgsid="+getHgsid()+"&o="+start+"&g=getDna&i=mixed&c="+pos.chrom+
                  "&l="+start+"&r="+pos.end+"&db="+getDb();
        // In a space, hgc reads the regions on screen out of the space's chain and gives
        // each in the strand it is drawn in, rather than the whole source span from the
        // first region to the last.  refs #37788
        if (hgTracks.inMultiRegionSpace && hgTracks.multiRegionSpaceChain)
            url += "&mrSpaceDna=" + encodeURIComponent(hgTracks.multiRegionSpaceChain + ":" +
                   hgTracks.multiRegionSpaceSeq + ":" + hgTracks.winStart + "-" +
                   hgTracks.winEnd);
        return url;
    }
    return null;
}

// A function for the keyboard shortcut:
// View DNA
function gotoGetDnaPage() {
    var url = getDnaPageUrl();
    if (url)
        window.location.href = url;
    return false;
}

function hubQuickConnect() {
    /* open a little dialog window that accepts a URL to a hub.txt file */
    const dialogHtml = 
        '<div id="hubQuickDialog" title="Track hub quick connect">'+
        '<b>Track hub URL:</b><br>'+
        '<form action="hgTracks" method="GET">'+
        '<input type="text" name="hubUrl" maxlength="1024" size="60" />'+
        '<input type="hidden" hgsid="'+getHgsid()+'"/>'+
        '<input type="submit" value="OK" />'+
        '</form>'+
        'To connect to public hubs, more options when connecting via URL or hub development tools, select from the menu My Data &gt; Track Hubs.'+
        '</div>';
    $('body').append(dialogHtml);

    // Initialize the dialog
    $("#hubQuickDialog").dialog({
        autoOpen: false,
        width: 600,
        height: 400,
        modal: true,
        // not showing a Cancel button, the standard X should be sufficient and the user can always use Esc
    });

    // Show dialog
    $("#hubQuickDialog").dialog("open");
}

function gotoConfigurePage() {
    let inp = $('input[name="hgTracksConfigPage"]');
    if (inp.length) {
        inp.submit().click();
    } else {
        // form a url to go there manually
        let url = window.location.href;
        url += "&hgTracksConfigPage=configure";
        window.location.assign(url);
    }
}

function onHideAllGroupButtonClick(ev) {
    /* called when 'hide all' button is clicked on group blue bar menu */
    let groupName = ev.target.getAttribute("data-group-name");
    let visSelects = document.querySelectorAll(`tr[id^="${groupName}"] select`);
    let trackNames = [];
    let values = [];
    for (let sel of visSelects) {
        sel.value = "hide";
        trackNames.push(sel.name);
        values.push("hide");
    }
    cart.setVars(trackNames, values, null, false);
    imageV2.fullReload();
}

// A function for the keyboard shortcuts "zoom to x bp"
function zoomTo(zoomSize) {
    var flankSize = Math.floor(zoomSize/2);
    var posStr = genomePos.get();
    posStr = posStr.replace("virt:", "multi:");
    var pos = parsePosition(posStr);
    var mid = pos.start+(Math.floor((pos.end-pos.start)/2));
    var newStart = Math.max(mid - flankSize, 0);
    var newEnd = mid + flankSize - 1;
    if (pos.chrom === "multi") {
        // hgTracks does not accept a range that ends past the end of the regions
        newStart = Math.max(newStart, 1);
        newEnd = Math.min(newEnd, hgTracks.chromEnd);
    }
    var newPos = genomePos.setByCoordinates(pos.chrom, newStart, newEnd);
    if (hgTracks.virtualSingleChrom && (newPos.search("multi:")===0))
        newPos = genomePos.disguisePosition(newPosition); // DISGUISE?
    imageV2.navigateInPlace("db=" + getDb() + "&position="+newPos, null, true);
}

// A function for the keyboard shortcuts "highlight add/clear/new"
function highlightCurrentPosition(mode) {
    var pos = genomePos.get();
    if (mode=="new")
        dragSelect.highlightThisRegion(pos, false);
    else if (mode=="add")
        dragSelect.highlightThisRegion(pos, true);
    else {
        hgTracks.highlight = "";
        if (hgTracks.highlightSpace !== undefined)
            hgTracks.highlightSpace = "";
        var cartSettings = {'highlight': ""};
        cart.setVarsObj(cartSettings);
        imageV2.drawHighlights();
    }
}

function deleteCustomTrack (trackName) {
    /* Tell hgCustom to delete the given custom track. Shared by the trash icon
     * and the right-click context menu so there is only one deletion code path.
     * Returns false when the user was asked to confirm and declined. */
    // https://genome.ucsc.edu/cgi-bin/hgCustom?hgsid=1645697744_i0Yp2Di71NytSDdb6r0vUbupIvKO&hgct_do_delete=delete&hgct_del_ct_UserTrack_3545=on
    // Deleting a My Annotations track drops the project's table, so name what
    // goes first. The count is this assembly's; other assemblies go too.
    var proj = (typeof myVariants !== 'undefined') ?
               myVariants.projectForTrack(trackName) : null;
    if (proj && !confirm(myVariantsProjectDeleteMessage(proj.label, proj.itemCount)))
        return false;
    var hgsid = getHgsid();
    var url = 'hgCustom?hgsid='+hgsid+'&hgct_do_delete=delete&hgct_del_'+trackName+'=on';
    var xhttp = new XMLHttpRequest();
    // this cannot be asyncronous, as users can click quickly here and the hgCustom calls above cannot run in parallel
    // since we store custom tracks as a text file, not mysql tables
    // A POST, because removing a My Annotations track needs the write token in the body.
    xhttp.open("POST", url, false);
    xhttp.setRequestHeader("Content-Type", "application/x-www-form-urlencoded");
    var body = (typeof myVariants !== 'undefined') ? myVariants.postBody().toString() : "";
    xhttp.send(body);
    if (xhttp.status !== 200) {
        alert("Could not remove the track (HTTP " + xhttp.status + "). Please try again.");
        return false;
    }
    removeCustomTrackCells(trackName);
    return true;
}

function removeCustomTrackCells (trackName) {
    /* Remove this custom track from the track list under the image. A visible track is
     * listed twice, once in its own group and once in the Visible Tracks group, so drop
     * every cell that carries its delete icon, not just the one that was clicked. */
    var selector = 'div.trackDeleteIcon[data-track="' + trackName + '"]';
    document.querySelectorAll(selector).forEach(function(d) {
        var td = d.closest("td");
        if (td)
            td.remove();
    });
}

function deleteAllBlatTracks () {
    /* Tell hgCustom to delete every BLAT result custom track at once (those tagged blatResult=on),
     * then reload so the BLAT Results group updates. Triggered by the group's "Delete all" button. */
    var hgsid = getHgsid();
    var url = 'hgCustom?hgsid='+hgsid+'&hgct_do_delete_blat=1';
    var xhttp = new XMLHttpRequest();
    // synchronous, for the same reason as deleteCustomTrack: custom tracks live in a text file, not
    // in parallel-safe mysql rows
    xhttp.open("GET", url, false);
    xhttp.send();
    window.location.reload();
}

function onTrackDelIconClick (ev) {
    /* delete custom track if user clicks its trash icon */
    var divEl = ev.target.closest("div"); // must use .closest(), as user can click on either the SVG or the DIV space.
    var trackName = divEl.getAttribute("data-track");
    if (!deleteCustomTrack(trackName))
        return;
    // Reload rather than clean up in place, as deleteAllBlatTracks does. A track is
    // listed in more than one group (its own group and Visible Tracks) and only the
    // clicked listing is in reach here, and hideTracks() would write the track back
    // into the cart as hidden, which outlives the track for anything that can come
    // back under the same name.
    window.location.reload();
}

function onQuickLiftDelIconClick (ev) {
    /* Remove this track's stanza from the quickLift hub in trash, and
     * remove all rows referencing it from the page (it can appear both in
     * its hub group and in the Visible Tracks group). */
    var divEl = ev.target.closest("div");
    var trackName = divEl.getAttribute("data-track");
    var sourceDb = divEl.getAttribute("data-sourcedb");
    var hgsid = getHgsid();
    var url = 'hgTrackUi?hgsid=' + hgsid +
              '&hgTrackUi_op=quickLiftRemove' +
              '&g=' + encodeURIComponent(trackName) +
              '&qlSourceDb=' + encodeURIComponent(sourceDb);
    var xhttp = new XMLHttpRequest();
    // synchronous: the hub file is a shared text file, parallel rewrites would race
    xhttp.open("GET", url, false);
    xhttp.send();
    var selector = 'div.quickLiftDelIcon[data-track="' + trackName + '"]';
    document.querySelectorAll(selector).forEach(function(d) {
        var td = d.closest("td");
        if (td) td.remove();
    });
}


  //////////////////////////////////
 //// popup (aka modal dialog) ////
//////////////////////////////////
var popUp = {

    trackName:            "",
    trackDescriptionOnly: false,
    saveAllVars:          null,

    cleanup: function ()
    {  // Clean out the popup box on close
        if ($('#hgTrackUiDialog').html().length > 0 ) {
            // clear out html after close to prevent problems caused by duplicate html elements
            $('#hgTrackUiDialog').html("");
            popUp.trackName = ""; //set to defaults
            popUp.trackDescriptionOnly = false;
            popUp.saveAllVars = null;
        }
    },

    _uiDialogRequest: function (trackName,descriptionOnly)
    { // popup cfg dialog
        popUp.trackName = trackName;
        var myLink = "../cgi-bin/hgTrackUi?g=" + trackName + "&hgsid=" + getHgsid() +
                     "&db=" + getDb();
        popUp.trackDescriptionOnly = descriptionOnly;
        if (popUp.trackDescriptionOnly)
            myLink += "&descriptionOnly=1";

        var rec = hgTracks.trackDb[trackName];
        if (!descriptionOnly && rec && rec.configureBy) {
            if (rec.configureBy === 'none')
                return;
            else if (rec.configureBy === 'clickThrough') {
                jQuery('body').css('cursor', 'wait');
                window.location = cart.addUpdatesToUrl(myLink);
                return;
            }  // default falls through to configureBy popup
        }
        myLink += "&ajax=1";
        $.ajax({
                    type: "GET",
                    url: cart.addUpdatesToUrl(myLink),
                    dataType: "html",
                    trueSuccess: popUp.uiDialog,
                    success: catchErrorOrDispatch,
                    error: errorHandler,
                    cmd: rightClick.selectedMenuItem,
                    cache: false
                });
    },

    hgTrackUi: function (trackName,descriptionOnly)
    {   // Launches the popup but shields the ajax with a waitOnFunction
        waitOnFunction( popUp._uiDialogRequest, trackName, descriptionOnly );  
    },

    uiDialogOk: function (popObj, trackName)
    {   // When hgTrackUi Cfg popup closes with ok, then update cart and refresh parts of page
        var rec = hgTracks.trackDb[trackName];
        var subtrack = tdbIsSubtrack(rec) ? trackName : undefined;  // subtrack vis rules differ
        // For unknown reasons IE8 fails to find $('#pop'), occasionally
        var allVars = getAllVars($('#hgTrackUiDialog'), subtrack );
        //  Since 2010, when Tim changed this to only report changed vars instead of all form vars,
        // it no longer matches the behavior of hgTrackUi when called the non-popup way.
        // A few places in the hgTracks C code have been patched to explicitly set the cart vars
        // for some default checkboxes. So now this still means that QA must explicitly test
        // both paths through the code: as a separate full hgTracksUi page, and as a popup config window.
        // hgTrackUi always sends in its form all variables causing them to be explicitly set in the cart.  
        // The popup only sends things that have changed, causing those changes to appear explicitly
        // and even then it skips over disabled form items.
        // There is some C code that was written before the popup config, 
        // and it expects all the variables are set or none are.
        // If just some are set, and not the default ones, it gets confused.
        // I fixed just such a bug in the code that handles refSeq.
        // See commit daf92c0f9eb331ea60740e6802aabd241d4be363.
        var changedVars = varHashChanges(allVars,popUp.saveAllVars);
        // A My Annotations rename goes out as its own POST, and comes out of
        // changedVars, which end up in the cart or in a GET.
        if (typeof myVariants !== 'undefined')
            myVariants.renameFromSettings(changedVars);
         // DEBUG Examples:
        //debugDumpFormCollection("saveAllVars", popUp.saveAllVars);
        //debugDumpFormCollection("allVars", allVars);
        //debugDumpFormCollection("changedVars", changedVars);
        var newVis = changedVars[trackName];
        // subtracks do not have "hide", thus '[]'
        var hide = (newVis && (newVis === 'hide' || newVis === '[]'));  
        if ( ! normed($('#imgTbl')) ) { // On findTracks or config page
            if (objNotEmpty(changedVars))
                cart.setVarsObj(changedVars);
        }
        else {  // On image page
            if (hide) {
                if (objNotEmpty(changedVars))
                    cart.setVarsObj(changedVars);
                $(document.getElementById('tr_' + trackName)).remove();
                imageV2.afterImgChange(true);
                cart.updateSessionPanel();
            } else {
                // Keep local state in sync if user changed visibility
                if (newVis) {
                    vis.update(trackName, newVis);
                }
                if (objNotEmpty(changedVars)) {
                    var urlData = cart.varsToUrlData(changedVars);
                    if (imageV2.mapIsUpdateable) {
                        imageV2.requestImgUpdate(trackName,urlData,"");
                    } else {
                        window.location = "../cgi-bin/hgTracks?" + urlData + "&hgsid=" + getHgsid();
                    }
                }
            }
        }
    },

    uiDialog: function (response, status)
    {
    // Take html from hgTrackUi and put it up as a modal dialog.

        // make sure all links (e.g. help links) open up in a new window
        response = response.replace(/<a /ig, "<a target='_blank' ");

        var cleanHtml = response;
        cleanHtml = stripJsFiles(cleanHtml,false);   // DEBUG msg with true
        cleanHtml = stripCssFiles(cleanHtml,false);  // DEBUG msg with true
        //cleanHtml = stripJsEmbedded(cleanHtml,false);// DEBUG msg with true // OBSOLETE BY CSP2?
	var nonceJs = {};
	cleanHtml = stripCSPAndNonceJs(cleanHtml, false, nonceJs); // DEBUG msg with true

	//alert(cleanHtml);  // DEBUG REMOVE
        $('#hgTrackUiDialog').html("<div id='pop' style='font-size:.9em;'>"+ cleanHtml +"</div>");

        // the description page inside carries no session id of its own, so add it to the
        // links in it that stay on this server, and put a rel on the ones that do not --
        // the replace above has already given every link in it a target
        var popDiv = document.getElementById('pop');
        addHgsidToLinks(popDiv);
        offsiteLinksToNewTab(popDiv);

	appendNonceJsToPage(nonceJs);

        // Strategy for popups with js:
        // - jsFiles and CSS should not be included in html.  Here they are shluped out.
        // - The resulting files ought to be loadable dynamically (with getScript()), 
        //   but this was not working nicely with the modal dialog
        //   Therefore include files must be included with hgTracks CGI !
        // - embedded js should not be in the popup box.
        // - Somethings should be in a popup.ready() function, and this is emulated below, 
        //   as soon as the cleanHtml is added
        //   Since there are many possible popup cfg dialogs, the ready should be all inclusive.

        if ( ! popUp.trackDescriptionOnly ) {
            // If subtrack then vis rules differ
            var subtrack = tdbIsSubtrack(hgTracks.trackDb[popUp.trackName]) ? popUp.trackName :"";  
            // Saves the original vars (and vals) that may get changed by the popup cfg.
            popUp.saveAllVars = getAllVars( $('#hgTrackUiDialog'), subtrack ); 

            // -- popup.ready() -- Here is the place to do things that might otherwise go
            //                     into a $('#pop').ready() routine!
        }

        // Searching for some semblance of size suitability
        var popMaxHeight = ($(window).height() - 40);
        var popMaxWidth  = ($(window).width() - 40);
        var popWidth     = 640;
        if (popWidth > popMaxWidth)
            popWidth = popMaxWidth;

        // Create dialog buttons for UI popup
        var uiDialogButtons = {};
        if (popUp.trackDescriptionOnly) {
            uiDialogButtons.OK = function() {
                $(this).dialog("close");
            };
        } else {
            uiDialogButtons.Apply = function() {
                 popUp.uiDialogOk($('#pop'), popUp.trackName);
                 // thanks to JAT for this cleverness to keep button functioning
                 popUp.saveAllVars = getAllVars( $('#hgTrackUiDialog'), popUp.trackName);
                 if (popUp.saveAllVars[popUp.trackName+"_sel"] === 0) {       // hide
                    // NOTE: once hidden, can't be unhidden by popup, so shut it down
                    $(this).dialog("close");
                }
            };
            uiDialogButtons.OK = function() {
                popUp.uiDialogOk($('#pop'), popUp.trackName);
                $(this).dialog("close");
            };
        }

        $('#hgTrackUiDialog').dialog({
            resizable: true,               // Let description scroll vertically
            height: (popUp.trackDescriptionOnly ? popMaxHeight : 'auto'),
            width: popWidth,
            minHeight: 200,
            minWidth: 400,
            maxHeight: popMaxHeight,
            maxWidth: popMaxWidth,
            modal: true,
            closeOnEscape: true,
            autoOpen: false,
            buttons: uiDialogButtons,

            // popup.ready() doesn't seem to work in open.
            open: function(event) {
                // fix popup to a location -- near the top and somewhat centered on the browser image
                $(event.target).parent().css('position', 'fixed');
                $(event.target).parent().css('top', '18%');
                if (popUp.trackDescriptionOnly) {
                    $(event.target).parent().css('left', '15%');
                } else {
                    $(event.target).parent().css('left', '30%');
                }
                var offsetTop = $(event.target).parent()[0].offsetTop;
                // from popMaxHeight calculation above:
                var offsetBottom = 40;
                var maxContainerHeight = $(window).height() - offsetTop - offsetBottom;
                $(event.target).css('max-height', maxContainerHeight - 100);

                if (!popUp.trackDescriptionOnly) {
                    $('#hgTrackUiDialog').find('.filterBy,.filterComp').each(
                        function(i) {
                            if ($(this).hasClass('filterComp'))
                                ddcl.setup(this);
                            else
                                ddcl.setup(this, 'noneIsAll');
                        }
                    );
                }
            },
            close: function() {
                popUp.cleanup();
            }
        });
        
        $(".ui-dialog").on("keypress", function(e) {
            var key = e.charCode || e.keyCode || 0;     
            if (key == 13) {
                e.preventDefault();
                $(".ui-button:contains('OK')").click();
            }
        });

        // FIXME: Why are open and close no longer working!!!
        if (popUp.trackDescriptionOnly) {
            var myWidth =  $(window).width() - 300;
            if (myWidth > 900)
                myWidth = 900;
            $('#hgTrackUiDialog').dialog("option", "maxWidth", myWidth);
            $('#hgTrackUiDialog').dialog("option", "width", myWidth);
            $('#hgTrackUiDialog').dialog('option' , 'title' ,
                               hgTracks.trackDb[popUp.trackName].shortLabel+" Track Description");
            $('#hgTrackUiDialog').dialog('open');
        } else {
            $('#hgTrackUiDialog').dialog('option' , 'title' ,
                                  hgTracks.trackDb[popUp.trackName].shortLabel+" Track Settings");
            $('#hgTrackUiDialog').dialog('open');
        }
        var buttOk = $('button.ui-state-default');
        $(buttOk).trigger("focus");
    }
};

  ///////////////////////////////
 //// imageV2  (aka imgTbl) ////
///////////////////////////////
var imageV2 = {

    enabled:        false,  // Will be set to true unless advancedJavascriptFeatures
                            // is turned off OR if track search of config page
    imgTbl:         null,   // formerly "trackImgTbl"  The imgTbl or null if non-imageV2.
    inPlaceUpdate:  false,  // modified based on value of hgTracks.inPlaceUpdate & mapIsUpdateable
    mapIsUpdateable:true,
    lastTrack:      null,   // formerly (lastMapItem) this is used to try to keep what the
                            // last track the cursor passed.

    LEFTADD: 3,             // when going from pixels to chrom coords, these 3 pixels
                            // are somehow used for "borders or cgi item calc ?" (original comment)

    markAsDirtyPage: function ()
    {   // Page is marked as dirty so that the back-button knows page doesn't match cart
        var dirty = normed($('#dirty'));
        if (dirty)
            $(dirty).val('true');
    },

    markAsCleanPage: function ()
    {   // Clears signal that history may be out of sync with cart.
        var dirty = normed($('#dirty'));
        if (dirty)
            $(dirty).val('false');
    },

    isDirtyPage: function ()
    { // returns true if page was marked as dirty
    // This will allow the backbutton to be overridden

        var dirty = normed($('#dirty'));
        if (dirty && $(dirty).val() === 'true')
            return true;
        return false;
    },
    
    manyTracks: function ()
    {   // image-reload is slower than whole page reload when there are too many tracks
        if (!hgTracks || !hgTracks.trackDb || objKeyCount(hgTracks.trackDb) > 50)
            return true;
        return false;
    },

    moveTiming: function() 
    {    // move measure timing messages to the end of the page
        if ($(".timing").length > 0) {
            $("body").append("<div id='timingDiv'></div>");
            $(".timing").detach().appendTo('#timingDiv');
        }
    },

    updateTiming: function (response)
    {   // update measureTiming text on current page based on what's in the response
        var reg = new RegExp("(<span class='timing'>.+?</span>)", "g");
        var strs = [];
        for (var a = reg.exec(response); a && a[1]; a = reg.exec(response)) {
            strs.push(a[1]);
        }
        if (strs.length > 0) {
            $('.timing').remove();
            for (var ix = strs.length; ix > 0; ix--) {
                $('#timingDiv').append(strs[ix - 1]);
            }
        }
        reg = new RegExp("(<span class='trackTiming'>[\\S\\s]+?</span>)");
        a = reg.exec(response);
        if (a && a[1]) {
            $('.trackTiming').replaceWith(a[1]);
        }
    },

    loadSuggestBox: function ()
    {
        if ($('#positionInput').length) {
            if (!suggestBox.initialized) { // only call init once
                suggestBox.init(getDb(),
                            $("#suggestTrack").length > 0,
                            function (item) {
                                if (item.type === "geneExon") {
                                    // Complete "GENE exon N" — resolve via hgApi and navigate
                                    $.ajax({
                                        type: "GET",
                                        url: "../cgi-bin/hgApi",
                                        data: cart.varsToUrlData({ 'hgsid': getHgsid(), 'db': getDb(),
                                              'cmd': 'geneExonToPos', 'symbol': item.symbol,
                                              'num': item.num, 'offset': item.offset || 0 }),
                                        trueSuccess: rightClick.handleZoomCodon,
                                        success: catchErrorOrDispatch,
                                        error: function() {
                                            window.location.assign("../cgi-bin/hgSearch?search=" +
                                                encodeURIComponent(item.value.trim()) + "&hgsid=" + getHgsid());
                                        },
                                        cache: false
                                    });
                                    return;
                                } else if (item.type === "geneExonHint") {
                                    // Partial — input is now "GENE exon "; keep focus so user types the number
                                    $('#positionInput').focus();
                                    return;
                                } else if (["helpDocs", "publicHubs", "trackDb"].includes(item.type) ||
                                        item.id.startsWith("hgc")) {
                                    if (item.geneSymbol) {
                                        selectedGene = item.geneSymbol;
                                        // Overwrite item's long value with symbol after the autocomplete plugin is done:
                                        window.setTimeout($('#positionInput').val(item.geneSymbol), 0);
                                    } else {
                                        selectedGene = item.value;
                                    }
                                    window.location.assign(item.id);
                                } else if (item.type === "hgvs") {
                                    // The box now holds coordinates, so remember what was picked.
                                    myVariants.pickedSearchTerm = item.geneSymbol || item.value;
                                    let newPos = genomePos.setByCoordinates(item.chrom, item.start, item.end);
                                    dragSelect.highlightThisRegion(newPos, true, "#fcfcac");
                                    let withPadding = genomePos.setByCoordinates(item.chrom, item.start-5, item.end+5);
                                    $("#goButton").trigger("click");
                                } else {
                                    myVariants.pickedSearchTerm = item.geneSymbol || item.value;
                                    genomePos.set(item.id, getSizeFromCoordinates(item.id));
                                    if ($("#suggestTrack").length && $('#hgFindMatches').length) {
                                        // Set cart variables to open the hgSuggest gene track and highlight
                                        // the chosen transcript.  These variables will be submittted by the goButton
                                        // click handler.
                                        vis.makeTrackVisible($("#suggestTrack").val());
                                        cart.addVarsToQueue(["hgFind.matches"],[$('#hgFindMatches').val()]);
                                    }
                                    $("#goButton").trigger("click");
                                }
                            },
                            function (position) {
                                // In a multi-region space the range in the position box can
                                // cover more bases, or fewer, than are on screen.  The click
                                // does not move the view, so leave the size.  refs #37788
                                genomePos.set(position, hgTracks.inMultiRegionSpace ? null :
                                                            getSizeFromCoordinates(position));
                            }
                );
            }
        }
    },
    
    afterImgChange: function (dirty)
    {   // Standard things to do when manipulations change image without ajax update.
        dragReorder.init();
        dragSelect.load(false);
        imageV2.drawHighlights();
        if (dirty)
            imageV2.markAsDirtyPage();
    },
    
    afterReload: function (id)
    {   // Reload various UI widgets after updating imgTbl map.
        dragReorder.init();
        dragSelect.load(false);
        // Do NOT reload context menu (otherwise we get the "context menu sticks" problem).
        // rightClick.load($('#tr_' + id));
        if (imageV2.imgTbl.tableDnDUpdate)
            imageV2.imgTbl.tableDnDUpdate();
        // Turn on drag scrolling.
        if (hgTracks.imgBoxPortal) {
            $("div.scroller").panImages();
        }
        if (imageV2.backSupport) {
            if (id) { // The remainder is only needed for full reload
                imageV2.markAsDirtyPage(); // vis of cfg change
                imageV2.drawHighlights();
                convertTitleTagsToMouseovers();
                return;
            }
        }
        
        imageV2.loadRemoteTracks();
        imageV2.loadSuggestBox();
        imageV2.drawHighlights();

        if (imageV2.backSupport) {
            // try/catch: browser extensions that proxy history.pushState can throw
            // "Permission denied to access property apply" under Firefox cross-origin
            // security. Swallow it so zoom/drag still complete; only the URL-bar
            // position update is lost.
            try {
                imageV2.setInHistory(false);    // Set this new position into History stack
            } catch (e) {
                console.warn("setInHistory failed, continuing:", e);
            }
        } else {
            imageV2.markAsDirtyPage();
        }
        convertTitleTagsToMouseovers();
        if(typeof window.igvBrowser !== "undefined") {
           window.igvBrowser.search(genomePos.get());
        }

        if (typeof doMyVariants !== 'undefined' && doMyVariants) {
            myVariants.init();
        }
    },

    updateImgForId: function (html, id, fullImageReload, newJsonRec)
    {   // update row in imgTbl for given id.
        // return true if we successfully pull slice for id and update it in imgTrack.
        var newTr = $(html).find("tr[id='tr_" + id + "']");
        if (newTr.length > 0) {
            var tr = $(document.getElementById("tr_" + id));
            if (tr.length > 0) {
                $(tr).html(newTr.children());

                // Need to update tr class list too
                var classes = $(html).find("tr[id='tr_"+ id + "']")[0].className;
                if (classes && classes.length > 0) {
                    $(tr).removeClass();
                    $(tr).addClass(classes);
                }

                // NOTE: Want to examine the png? Uncomment:
                //var img = $('#tr_' + id).find("img[id^='img_data_']").attr('src');
                //warn("Just parsed image:<BR>"+img);

                // >1x dragScrolling needs some extra care.
                if (hgTracks.imgBoxPortal && (hgTracks.imgBoxWidth > hgTracks.imgBoxPortalWidth)) {
                    if (hgTracks.imgBoxPortalLeft !== undefined
                    &&  hgTracks.imgBoxPortalLeft !== null) {
                        $(tr).find('.panImg').css({'left': hgTracks.imgBoxPortalLeft });
                        $(tr).find('.tdData').css(
                                {'backgroundPosition': hgTracks.imgBoxPortalLeft});
                    }
                }

                // Need to update vis box (in case this is reached via back-button)
                if (imageV2.backSupport && fullImageReload) {
                    // Update abbr so that rows can be resorted properly
                    var abbr = $(newTr).attr('abbr');

                    if (abbr) {
                        $(tr).attr('abbr', abbr);
                    }

                    if (newJsonRec)
                        vis.update(id, vis.enumOrder[newJsonRec.visibility]);
                }
                // hg.conf will turn this on 2020-10 - Hiram
                if (window.mouseOverEnabled) { mouseOver.updateMouseOver(id, newJsonRec); }
                return true;
            }
        }
        return false;
    },

    updateImgForAllIds: function (response, oldJson, newJson)
    {   // update all rows in imgTbl based upon navigateInPlace response.
        var imgTbl = $('#imgTbl');

        // We update rows one at a time 
        // (b/c updating the whole imgTbl at one time doesn't work in IE).
        var id;
        for (id in newJson.trackDb) {
            var newJsonRec = newJson.trackDb[id];
            var oldJsonRec = oldJson.trackDb[id];
            
            // use limitedVis as visibility if set
            if (newJsonRec.limitedVis !== undefined)
                newJsonRec.visibility = newJsonRec.limitedVis;
            if (newJsonRec.visibility === 0)  // hidden 'ruler' is in newJson.trackDb!
                continue;
            if (newJsonRec.type === "remote")
                continue;
            var escapedId = id.replace('.', '\\.');
            if (oldJsonRec &&  oldJsonRec.visibility !== 0 && $('tr#tr_' + escapedId).length === 1) {
                // New track replacing old:
                if (!imageV2.updateImgForId(response, id, true, newJsonRec))
                    warn("Couldn't parse out new image for id: " + id);
            } else { //if (!oldJsonRec || oldJsonRec.visibility === 0)
                // New track seen for the first time
                if (imageV2.backSupport) {
                    $(imgTbl).append("<tr id='tr_" + id + "' abbr='0'" + // abbr gets filled in
                                        " class='imgOrd trDraggable'></tr>");
                    if (!imageV2.updateImgForId(response, id, true, newJsonRec)) {
                        warn("Couldn't insert new image for id: " + id);
                    } else {
                        cart.updateSessionPanel();
                    }
                }
            }
        }
        if (imageV2.backSupport) {
            // Removes OLD: those in oldJson but not in newJson
            for (id in oldJson.trackDb) {
                if ( ! newJson.trackDb[id] )
                    $(document.getElementById('tr_' + id)).remove();
            }
            
            // Need to reorder the rows based upon abbr
            dragReorder.sort($(imgTbl));
        }
    },
    
    updateChromImg: function (response)
    {   // Parse out new chrom 'ideoGram' (if available)
        // e.g.: <IMG SRC = "../trash/hgtIdeo/hgtIdeo_hgwdev_larrym_61d1_8b4a80.gif"
        //                BORDER=1 WIDTH=1039 HEIGHT=21 USEMAP=#ideoMap id='chrom' style='display: inline;'>
        // If the ideo is hidden or missing, we supply a place-holder for dynamic update later.
        // e.g.: <IMG SRC = ""
        //                BORDER=1 WIDTH=1039 HEIGHT=0 USEMAP=#ideoMap id='chrom' style='display: none'>
        // Larry's regex voodoo:
        var a = /<IMG([^>]+SRC[^>]+id='chrom'[^>]*)>/.exec(response);
        if (a && a[1]) {
            var b = /SRC\s*=\s*"([^")]*)"/.exec(a[1]);
            if (b) { // tolerate empty SRC= string when no ideo
                $('#chrom').attr('src', b[1]);
                var c = /style\s*=\s*'([^')]+)'/.exec(a[1]);
                if (c && c[1]) {
                    $('#chrom').attr('style', c[1]);
                }
                var d = /HEIGHT\s*=\s*(\d*)/.exec(a[1]);
                if (d && d[1]) {
                    $('#chrom').attr('HEIGHT', d[1]);
                }
                // Even if we're on the same chrom, ideoMap may change because the label
                // on the left changes width depending on band name, and that changes px scaling.
                var ideoMapMatch = /<MAP Name=ideoMap>[\s\S]+?<\/MAP>/.exec(response);
                if (ideoMapMatch) {
                    var $oldMap = $("map[name='ideoMap']");
                    var $container = $oldMap.parent();
                    $oldMap.remove();
                    $container.append(ideoMapMatch[0]);
                }
                if (imageV2.backSupport) {
                    // Reinit chrom dragging.
                    if ($('area.cytoBand').length >= 1) {
                        $('img#chrom').chromDrag();
                    }
                }
            }
        }
    },

    updateBackground: function (response)
    {
        // Added by galt to update window separators
        // Parse out background image url
        // background-image:url("../trash/hgt/blueLines1563-118-12_hgwdev_galt_9df9_e33b30.png")
        // background-image:url("../trash/hgt/winSeparators_hgwdev_galt_5bcb_baff60.png")
        // This will only need to update when multi-region is on and is using winSeparators.

        var a = /background-image:url\("(..\/trash\/hgt\/winSeparators[^"]+[.]png)"\)/.exec(response);
        if (a && a[1]) {
            $('td.tdData').css("background-image", "url("+a[1]+")");
        }

    },

        
    requestImgUpdate: function (trackName,extraData,loadingId,newVisibility)
    {
        // extraData, loadingId and newVisibility are optional
        var data = "hgt.trackImgOnly=1&hgsid=" + getHgsid() + "&hgt.trackNameFilter=" + trackName + "&db=" + getDb();
        if (extraData && extraData !== "")
            data += "&" + extraData;
        if (!loadingId || loadingId === "")
            loadingId = showLoadingImage("tr_" + trackName);
        var getOrPost = "GET";
        if ((data.length) > 2000) // extraData could contain a bunch of changes from the cfg dialog
            getOrPost = "POST";
        $.ajax({
                    type: getOrPost,
                    url: "../cgi-bin/hgTracks",
                    data: cart.addUpdatesToUrl(data),
                    dataType: "html",
                    trueSuccess: imageV2.updateImgAndMap,
                    success: catchErrorOrDispatch,
                    error: errorHandler,
                    cmd: 'refresh',
                    loadingId: loadingId,
                    id: trackName,
                    newVisibility: newVisibility,
                    cache: false
                });
    },

    fullReload: function(extraData)
    {
        // force reload of whole page via trackform submit
        // This function does not return
        jQuery('body').css('cursor', 'wait');
        if (extraData || cart.updatesWaiting()) {
            var url = cart.addUpdatesToUrl(window.location.href);
            if (extraData) {
                // The page URL can already carry a variable in extraData, such as
                // position, and the CGI reads only one of the two, so replace it.
                let urlObj = new URL(url, window.location.href);
                let extra = new URLSearchParams(extraData);
                extra.forEach(function(val, key) { urlObj.searchParams.delete(key); });
                extra.forEach(function(val, key) { urlObj.searchParams.append(key, val); });
                url = urlObj.toString();
            }
            window.location.assign(url);
            return false;
        }
        document.TrackHeaderForm.submit();
        if (window.igv && typeof window.igv.initUcsc === "function")
            window.igv.initUcsc();
    },

    updateImgAndMap: function (response, status)
    {   // Handle ajax response with an updated trackMap image, map and optional ideogram. 
        //    and maybe the redLines background too.
        // this.cmd can be used to figure out which menu item triggered this.
        // this.id === appropriate track if we are retrieving just a single track.

        // update local hgTracks.trackDb to reflect possible side-effects of ajax request.

        var newJson = scrapeVariable(response, "hgTracks");

        //alert(JSON.stringify(newJson)); // DEBUG Example

        var oldJson = hgTracks;
        var valid = false;
        var stripped = {};
        if (!newJson) {
            stripJsEmbedded(response, true, stripped);
            if ( ! stripped.warnMsg )
                warn("An unexpected error has occurred. Please consider letting us know " +
                     "by emailing genome-www@soe.ucsc.edu with the steps that resulted in " +
                     "this state and any info on how we could reproduce it. Using the " +
                     "sessions (My Data > My Sessions) tool can simplify the process by " +
                     "saving all configuration settings.");
        } else {
            if (this.id) {
                if (newJson.trackDb[this.id]) {
                    var visibility = vis.enumOrder[newJson.trackDb[this.id].visibility];
                    var limitedVis;
                    if (newJson.trackDb[this.id].limitedVis)
                        limitedVis = vis.enumOrder[newJson.trackDb[this.id].limitedVis];
                    if (this.newVisibility && limitedVis && this.newVisibility !== limitedVis)
                        // see redmine 1333#note-9
                        alert("There are too many items to display the track in " +
                                this.newVisibility + " mode.");
                    var rec = oldJson.trackDb[this.id];
                    rec.limitedVis = newJson.trackDb[this.id].limitedVis;
                    rec.imgOffsetY = newJson.trackDb[this.id].imgOffsetY;
                    vis.update(this.id, visibility);
                    if (visibility === "hide")
                        cart.updateSessionPanel(); // notify when vis change to hide track
                    valid = true;
                } else {
                    // what got returned from the AJAX request was a different
                    // set of tracks.  Let's do a reload and hope for the best
                    imageV2.fullReload();
                }
            } else {
                valid = true;
            }

            suggestBox.restoreWatermark(getDb(), $("#suggestTrack").length > 0);

            // the ajax request may have generated an error or warning in the warnbox
            // so make sure those warnings still get to the user
            stripJsEmbedded(response, false, stripped);
        }
        if (valid) {
            if (imageV2.enabled
            && this.id
            && this.cmd
            && this.cmd !== 'wholeImage'
            && this.cmd !== 'selectWholeGene'
            && !newJson.virtChromChanged) {
                // Extract <TR id='tr_ID'>...</TR> and update appropriate row in imgTbl;
                // this updates src in img_left_ID, img_center_ID and img_data_ID
                // and map in map_data_ID
                var id = this.id;
                if (imageV2.updateImgForId(response, id, false, newJson)) {
                    imageV2.afterReload(id);
                    imageV2.updateBackground(response);  // Added by galt to update window separators
                } else {
                    warn("Couldn't parse out new image for id: " + id);
                    // Very helpful when debugging and alert doesn't render the html:
                    //alert("Couldn't parse out new image for id: " + id+"BR"+response);
                }
            } else {
                if (imageV2.enabled) {
                    // Implement in-place updating of hgTracks image
                    // GALT delaying this until after newJson updated in hgTracks so disguising works
                    //genomePos.setByCoordinates(newJson.chromName, newJson.winStart + 1, newJson.winEnd);
                    $("input[name='c']").val(newJson.chromName);
                    $("input[name='l']").val(newJson.winStart);
                    $("input[name='r']").val(newJson.winEnd);

                    if (newJson.cgiVersion !== oldJson.cgiVersion || newJson.virtChromChanged) {
                        // Must reload whole page because of a new version on the server;
                        // this should happen very rarely. Note that we have already updated 
                        // position based on the user's action.
                        imageV2.fullReload();
                    } else {
                        // Will rebuild image adding new, removing old and resorting tracks
                        imageV2.updateImgForAllIds(response,oldJson,newJson);
                        imageV2.updateChromImg(response);
                        imageV2.updateBackground(response);  // Added by galt to update window separators
                        // The multi-region dialog's state is only in the whole page, not in
                        // this image-only answer.  Keep it, or the dialog falls back to the
                        // old one after a zoom.  refs #38830
                        if (oldJson.mrState && !newJson.mrState)
                            newJson.mrState = oldJson.mrState;
                        hgTracks = newJson;
                        genomePos.original = undefined;
                        genomePos.setByCoordinates(hgTracks.chromName, hgTracks.winStart + 1, hgTracks.winEnd); // MOVED HERE GALT
                        if (hgTracks.spaceSourcePosition) {
                            // A multi-region space:  the position is a multi: one, the
                            // reader is shown the source span.  refs #37788
                            var srcPos = parsePosition(hgTracks.spaceSourcePosition);
                            if (srcPos)
                                $('#positionDisplay').text(srcPos.chrom + ":" + commify(srcPos.start) +
                                                           "-" + commify(srcPos.end));
                        }
                        initVars();
                        imageV2.afterReload();
                        // A search answered in place gets its offer to save once
                        // the new view is drawn.
                        if (myVariants.pendingSearchTerm !== null) {
                            myVariants.showSearchNote(myVariants.pendingSearchTerm);
                            myVariants.pendingSearchTerm = null;
                        }
                    }
                } else {
                    warn("ASSERT: Attempt to update track without advanced javascript features.");
                }
            }
            if (hgTracks.measureTiming) {
                imageV2.updateTiming(response);
            }
        }
        if (this.disabledEle) {
            this.disabledEle.prop('disabled', false);
        }
        if (this.loadingId) {
            hideLoadingImage(this.loadingId);
        }
        jQuery('body').css('cursor', '');
        if (valid && this.currentId) {
            var top = $(document.getElementById("tr_" + this.currentId)).position().top;
            $(window).scrollTop(top - this.currentIdYOffset);
        }
    },

    loadRemoteTracks: function ()
    {
        if (hgTracks.trackDb) {
            for (var id in hgTracks.trackDb) {
                var rec = hgTracks.trackDb[id];
                if (rec.type === "remote") {
                    if ($("#img_data_" + id).length > 0) {
                        // load the remote track renderer via jsonp
                        rec.loadingId = showLoadingImage("tr_" + id);
                        var script = document.createElement('script');
                        var pos = parsePosition(genomePos.get());
                        var name = rec.remoteTrack || id;
                        script.setAttribute('src',
                                rec.url + "?track=" + name +
                                "&jsonp=imageV2.remoteTrackCallback&position=" +
                                encodeURIComponent(pos.chrom + ":" + pos.start + "-" + pos.end) +
                                "&pix=" + $('#imgTbl').width()
                        );
                        document.getElementsByTagName('head')[0].appendChild(script);
                    }
                }
            }
        }
    },

    remoteTrackCallback: function (rec)
    // jsonp callback to load a remote track.
    {
        if (rec.error) {
            alert("retrieval from remote site failed with error: " + rec.error);
        } else {
            var remoteTrack = rec.track;
            for (var track in hgTracks.trackDb) {
                if (hgTracks.trackDb[track].remoteTrack === remoteTrack) {
                    $('#img_data_' + track).attr('style', "left:-116px; top: -23px;");
                    $('#img_data_' + track).attr('height', rec.height);
                    // XXXX use width in some way?
           //       $('#img_data_' + track).attr('width', rec.width);
                    $('#img_data_' + track).attr('width', $('#img_data_ruler').width());
                    $('#img_data_' + track).attr('src', rec.img);
          /* jshint loopfunc: true */// function inside loop works and replacement is awkward.
                    $('#td_data_' + track + ' > div').each(function(index) {
                        if (index === 1) {
                            var style = $(this).attr('style');
                            style = style.replace(/height:\s*\d+/i, "height:" + rec.height);
                            $(this).attr('style', style);
                        }
                    });
                    var style = $('#p_btn_' + track).attr('style');
                    style = style.replace(/height:\s*\d+/i, "height:" + rec.height);
                    $('#p_btn_' + track).attr('style', style);
                    if (hgTracks.trackDb[track].loadingId) {
                        hideLoadingImage(hgTracks.trackDb[track].loadingId);
                    }
                }
            }
        }
    },

    navigateButtonClick: function (ele) // called from hgTracks.c
    {   // code to update just the imgTbl in response to navigation buttons (zoom-out etc.).
        if (imageV2.inPlaceUpdate) {
            var params = ele.name + "=" + ele.value;
            $(ele).prop('disabled', 'disabled');
            // dinking navigation needs additional data
            if (ele.name === "hgt.dinkLL" || ele.name === "hgt.dinkLR") {
                params += "&dinkL=" + $("input[name='dinkL']").val();
            } else if (ele.name === "hgt.dinkRL" || ele.name === "hgt.dinkRR") {
                params += "&dinkR=" + $("input[name='dinkR']").val();
            }
            if (ele.name !== "db") {
                params += "&db=" + getDb();
            }
            imageV2.navigateInPlace(params, $(ele), false);
            return false;
        } else {
            return true;
        }
    },

    updateButtonClick: function (ele) // UNUSED?
    {   // code to update the imgTbl based on changes in the track controls.
        // This is currently experimental code and is dead in the main branch.
        if (imageV2.mapIsUpdateable) {
            var data = "";
            $("select").each(function(index, o) {
                var cmd = $(this).val();
                if (cmd === "hide") {
                    if (hgTracks.trackDb[this.name]) {
                        alert("Need to implement hide");
                    }
                } else {
                    if ( ! hgTracks.trackDb[this.name]
                    ||  cmd !== vis.enumOrder[hgTracks.trackDb[this.name].visibility]) {
                        if (data.length > 0) {
                            data = data + "&";
                        }
                        data = data + this.name + "=" + cmd;
                    }
            }
            });
            if (data.length > 0) {
                imageV2.navigateInPlace("db=" + getDb() + "&" + data, null, false);
            }
            return false;
        } else {
            return true;
        }
    },

    navigateInPlace: function (params, disabledEle, keepCurrentTrackVisible)
    {   // request an hgTracks image, using params
        // disabledEle is optional; this element will be enabled when update is complete
        // If keepCurrentTrackVisible is true, we try to maintain relative position of the item
        // under the mouse after the in-place update.
        // Tim thinks we should consider disabling all UI input while we are doing in-place update.
        // TODO: waitOnFuction?
    
        // No ajax image update if there are too many tracks!
        if (imageV2.manyTracks()) {
            imageV2.fullReload(params);
            return false;  // Shouldn't return from fullReload but I have seen it in FF
        }
    
        jQuery('body').css('cursor', 'wait');
        var currentId, currentIdYOffset;
        if (keepCurrentTrackVisible) {
            var item = rightClick.currentMapItem || imageV2.lastTrack;
            if (item) {
                var top = $(document.getElementById("tr_" + item.id)).position().top;
                if (top >= $(window).scrollTop()
                || top < $(window).scrollTop() + $(window).height()) {
                    // don't bother if the item is not currently visible.
                    currentId = item.id;
                    currentIdYOffset = top - $(window).scrollTop();
                }
            }
        }
        $.ajax({
                type: "GET",
                url: "../cgi-bin/hgTracks",
                data: cart.addUpdatesToUrl(params + 
                                      "&hgt.trackImgOnly=1&hgt.ideogramToo=1&hgsid=" + getHgsid() + "&db=" + getDb()),
                dataType: "html",
                trueSuccess: imageV2.updateImgAndMap,
                success: catchErrorOrDispatch,
                error: errorHandler,
                cmd: 'wholeImage',
                loadingId: showLoadingImage("imgTbl"),
                disabledEle: disabledEle,
                currentId: currentId,
                currentIdYOffset: currentIdYOffset,
                cache: false
            });
    },

    disguiseHighlight: function(position)
    // disguise highlight position
    {
        pos = parsePositionWithDb(position);
        // DISGUISE
        if (hgTracks.virtualSingleChrom && (pos.chrom.search("multi") === 0)) {
            var positionStr = pos.chrom+":"+pos.start+"-"+pos.end;
            var newPosition = genomePos.disguisePosition(positionStr);
            var newPos = parsePosition(newPosition);
            pos.chrom = newPos.chrom;
            pos.start = newPos.start;
            pos.end   = newPos.end;
        }
        return makeHighlightString(pos.db, pos.chrom, pos.start, pos.end, pos.color);
    },

    undisguiseHighlight: function(pos)
    // undisguise highlight pos
    {
        // UN-DISGUISE
        if (hgTracks.virtualSingleChrom && (pos.chrom.search("multi") !== 0)) {
            var position = pos.chrom+":"+pos.start+"-"+pos.end;
            var newPosition = genomePos.undisguisePosition(position);
            var newPos = parsePosition(newPosition);
            if (newPos) {
                pos.chrom = newPos.chrom;
                pos.start = newPos.start;
                pos.end   = newPos.end;
            }
        }
    },

    drawHighlights: function()
    // highlight vertical region in imgTbl based on hgTracks.highlight (#709).
    // For PDF/hgRenderTracks output, the highlights are drawn by hgTracks.c:drawHighlights()
    {
        var pos;
        var hexColor = dragSelect.hlColorDefault;
        // if possible, re-use the color that the user picked last time
        if (hgTracks.prevHlColor)
            hexColor = hgTracks.prevHlColor;
        var defHexColor = hexColor;

        $('.highlightItem').remove();
        var db = getDb();

        if (hgTracks.highlight) {
            var hlArray = hgTracks.highlight.split("|"); // support multiple highlight items
            // In a multi-region space the cart holds SOURCE coordinates and the image is
            // synthetic, so the server sends the same list mapped, entry for entry, as
            // highlightSpace.  Draw from that; every edit path below still works on
            // hgTracks.highlight, so what gets written back stays in source coordinates.
            // refs #37788
            if (hgTracks.highlightSpace)
                hlArray = hgTracks.highlightSpace.split("|");
            for (var i = 0; i < hlArray.length; i++) {
                hlString = hlArray[i];
                pos = parsePositionWithDb(hlString);
                // UN-DISGUISE
                imageV2.undisguiseHighlight(pos);

                if (pos && pos.db===db && pos.chrom === hgTracks.chromName
                &&  (pos.start-1) <= hgTracks.imgBoxPortalEnd && pos.end >= hgTracks.imgBoxPortalStart) {
                    pos.start--;  // make start 0-based to match hgTracks.winStart
                    var portalWidthBases = hgTracks.imgBoxPortalEnd - hgTracks.imgBoxPortalStart;
                    var portal = $('#imgTbl td.tdData')[0];
                    var leftPixels = $(portal).offset().left + imageV2.LEFTADD;
                    var pixelsPerBase = ($(portal).width() - 2) / portalWidthBases;
                    var clippedStartBases = Math.max(pos.start, hgTracks.imgBoxPortalStart);
                    var clippedEndBases = Math.min(pos.end, hgTracks.imgBoxPortalEnd);
                    var widthPixels = (clippedEndBases - clippedStartBases) * pixelsPerBase;
                    if (hgTracks.revCmplDisp)
                        leftPixels += (hgTracks.imgBoxPortalEnd - clippedEndBases) * pixelsPerBase - 1;
                    else
                        leftPixels += (clippedStartBases - hgTracks.imgBoxPortalStart) * pixelsPerBase;
                    // Impossible to get perfect... Okay to overrun by a pixel on each side
                    leftPixels  = Math.floor(leftPixels);
                    widthPixels = Math.ceil(widthPixels);
                    if (widthPixels < 2) {
                        widthPixels = 3;
                        leftPixels -= 1;
                    }
    
                    var area = jQuery("<div id='highlightItem' class='highlightItem'></div>");
                    if (pos.color)
                        hexColor = pos.color;
                    else
                        hexColor = defHexColor;

                    $(area).css({ backgroundColor: hexColor,
                                left: leftPixels + 'px', top: $('#imgTbl').offset().top + 1 + 'px',
                                width: widthPixels + 'px',
                                height: $('#imgTbl').css('height') });
                    $(area).data({leftPixels: leftPixels, widthPixels: widthPixels});// needed by dragScroll
    
                    // Larry originally appended to imgTbl, but discovered that doesn't work on IE 8 and 9.
                    $('body').append($(area)); 
                    // z-index is done in css class, so highlight is beneath transparent data images.
                    // NOTE: ideally highlight would be below transparent blue-lines, but THAT is a  
                    // background-image so z-index can't get below it!  PS/PDF looks better for blue-lines!
                }
            }
        }
    },

    backSupport: (window.History.enabled !== undefined), // support of our back button via: 
    history: null,                                     //  jquery.history.js and HTML5 history API
    
    setupHistory: function ()
    {   // Support for back-button using jquery.history.js.
        // Sets up the history and initializes a state.
    
        // Since ajax updates leave the browser cached pages different from the server state, 
        // simple back-button fails.  Using a 'dirty flag' we had forced an update from server,
        // whenever the back button was hit, meaning there was no going back from server-state!
        // NOW using the history API, the back-button triggers a 'statechange' event which can 
        // contain data.  We save the position in the data and ajax update the image when the
        // back-button is pressed.  This works great for going back through ajax-updated position
        // changes, but is a bit messier when going back past a full-page retrieved state (as
        // described below).
    
        // NOTE: many things besides position could be ajax updated (e.g. track visibility). We are
        // using the back-button to keep track of position only.  Since the image should be updated
        // every-time the back button is pressed, all track settings should persist (not go back).
        // What will occasionally fail is vis box state and group expansion state. This is because
        // the back-button goes to a browser cached page and then the image alone is updated.
    
        imageV2.history = window.History;
        
        // The 'statechange' function triggerd by the back-button.
        // Whenever the position changes, then use ajax-update to refetch the position
        imageV2.history.Adapter._bind(window, 'statechange',function(){
            var prevDbPos = imageV2.history.getState().data.lastDbPos;
            var prevPos = imageV2.history.getState().data.position;
            var curDbPos = hgTracks.lastDbPos;
            if (prevDbPos && prevDbPos !== curDbPos) {
                // NOTE: this function is NOT called when backing past a full retrieval boundary
                genomePos.set(decodeURIComponent(prevPos));
                imageV2.navigateInPlace("db=" + getDb() + "&" + prevDbPos, null, false);
            }
        });
        
        // With history support it is best that most position changes will ajax-update the image
        // This ensures that the 'go' and 'refresh' button will do so unless the chrom changes.
        $("#goButton,input[value='refresh']").on("click", function () {
            var newPos = genomePos.get().replace(/,/g,'');
            if (newPos.length > 2000) {
               alert("Sorry, you cannot paste identifiers or sequences with more than 2000 characters into this box.");
               $('input[name="hgt.positionInput"]').val("");
               return false;
            }

            // The term this search offers to save as an annotation: what the
            // autocomplete picked, else what was typed. Refresh is not a search.
            var mvSearchTerm = null;
            if (this.id === "goButton")
                mvSearchTerm = myVariants.pickedSearchTerm || genomePos.get().trim();
            // A plain position is a place to go, not something to save.
            if (mvSearchTerm && myVariants.isOnlyCoordinates(mvSearchTerm))
                mvSearchTerm = null;
            if (mvSearchTerm)
                myVariants.noteTypedSearch(mvSearchTerm);
            myVariants.pickedSearchTerm = null;
            myVariants.pendingSearchTerm = null;
            // A new search takes down the last one's offer, so it cannot be
            // clicked while the new view is still loading.
            if (this.id === "goButton")
                myVariants.showSearchNote("");
            // With many tracks an in-place update becomes a page reload, which
            // reads the term from here instead.
            var mvTermParam = mvSearchTerm ? "&myVarSearchTerm=" + encodeURIComponent(mvSearchTerm) : "";

            var newDbPos = hgTracks.lastDbPos;
            if ( ! imageV2.manyTracks() ) {
                var newChrom = newPos.split(':')[0];
                var oldChrom  = genomePos.getOriginalPos().split(':')[0];
                if (newChrom === oldChrom) {
                    imageV2.markAsDirtyPage();
                    myVariants.pendingSearchTerm = mvSearchTerm;
                    imageV2.navigateInPlace("db=" + getDb() + "&position=" + encodeURIComponent(newPos) + mvTermParam, null, false);
                    window.scrollTo(0,0);
                    return false;
                }
            }

            // If not just image update AND there are vis updates waiting...
            if (cart.updatesWaiting()) {
                var url = "../cgi-bin/hgTracks?position=" + newPos + "&" + cart.varsToUrlData({ 'db': getDb(), 'hgsid': getHgsid() });
                if (mvSearchTerm)
                    url += "&myVarSearchTerm=" + encodeURIComponent(mvSearchTerm);
                window.location.assign(url);
                return false;
            }

            // redirect to hgBlat if the input looks like a DNA sequence
            // minimum length=19 so we do not accidentally redirect to hgBlat for a gene identifier 
            // like ATG5
            var dnaRe = new RegExp("^(>[^\n\r ]+[\n\r ]+)?(\\s*[actgnACTGN \n\r]{19,}\\s*)$");
            if (dnaRe.test(newPos)) {
                var blatUrl = "hgBlat?type=BLAT%27s+guess&userSeq="+newPos;
                window.location.href = blatUrl;
                return false;
            }

            // helper functions for checking whether a plain chrom name was searched for
            term = genomePos.get().replace(/[\u200b-\u200d\u2060\uFEFF]/g,''); // remove 0-width chars
            term = encodeURIComponent(term.replace(/^[\s]*/,'').replace(/[\s]*$/,''));
            function onSuccess(jqXHR, textStatus) {
                if (jqXHR.chromName !== null) {
                    imageV2.markAsDirtyPage();
                    myVariants.pendingSearchTerm = mvSearchTerm;
                    imageV2.navigateInPlace("db=" + getDb() + "&position=" + encodeURIComponent(newPos) + mvTermParam, null, false);
                    window.scrollTo(0,0);
                } else  {
                    window.location.assign("../cgi-bin/hgSearch?search=" + term  + "&hgsid="+ getHgsid());
                }
            }
            function onFail(jqXHR, textStatus) {
                window.location.assign("../cgi-bin/hgSearch?search=" + term  + "&hgsid="+ getHgsid());
            }

            // redirect to search disambiguation page if it looks like we didn't enter a regular position:
            // "BRCA1 exon 5" or "BRCA1:e.5+2" — resolve via hgApi and navigate in place
            var exonMatch = newPos.match(geneExonExp) || newPos.match(geneExonCoordExp);
            if (exonMatch) {
                var symbol, num, offset = 0;
                var m = newPos.match(geneExonExp);
                if (m) {
                    symbol = m[1]; num = parseInt(m[2], 10);
                } else {
                    m = newPos.match(geneExonCoordExp);
                    symbol = m[1]; num = parseInt(m[2], 10);
                    if (m[3]) offset = parseInt(m[3], 10);
                }
                $.ajax({
                    type: "GET",
                    url: "../cgi-bin/hgApi",
                    data: cart.varsToUrlData({ 'hgsid': getHgsid(), 'db': getDb(),
                          'cmd': 'geneExonToPos', 'symbol': symbol, 'num': num, 'offset': offset }),
                    trueSuccess: rightClick.handleZoomCodon,
                    success: catchErrorOrDispatch,
                    error: function() { window.location.assign("../cgi-bin/hgSearch?search=" + term + "&hgsid=" + getHgsid()); },
                    cache: false
                });
                return false;
            }

            var canonMatch = newPos.match(canonicalRangeExp);
            var gbrowserMatch = newPos.match(gbrowserRangeExp);
            var lengthMatch = newPos.match(lengthRangeExp);
            var bedMatch = newPos.match(bedRangeExp);
            var sqlMatch = newPos.match(sqlRangeExp);
            var singleMatch = newPos.match(singleBaseExp);
            var gnomadRangeMatch = newPos.match(gnomadRangeExp);
            var gnomadVarMatch = newPos.match(gnomadVarExp);
            var positionMatch = canonMatch || gbrowserMatch || lengthMatch || bedMatch || sqlMatch || singleMatch || gnomadRangeMatch || gnomadVarMatch;
            if (positionMatch === null) {
                // user may have entered a full chromosome name, check for that asynchronosly:
                $.ajax({
                    type: "GET",
                    url: "../cgi-bin/hgSearch",
                    data: cart.varsToUrlData({ 'cjCmd': '{"getChromName": {"db": "' + getDb() + '", "searchTerm": "' + term + '"}}' }),
                    dataType: "json",
                    trueSuccess: onSuccess,
                    success: onSuccess,
                    error: onFail,
                    cache: true
                });
                return false;
            } else {
                // about to do a form submit with a regular position range, save this to the recents stack
                // strip any html content first
                newPos = newPos.replace(/<[^>]*>/g, '');
                addRecentSearch(getDb(), newPos, {id: newPos, value: newPos, label: newPos});
            }
            // The form submit loads the page, which offers to save the term.
            if (mvSearchTerm && this.form) {
                let termInput = this.form.querySelector("input[name='myVarSearchTerm']");
                if (!termInput) {
                    termInput = document.createElement("input");
                    termInput.type = "hidden";
                    termInput.name = "myVarSearchTerm";
                    this.form.appendChild(termInput);
                }
                termInput.value = mvSearchTerm;
            }

            return true;
        });
        // Have vis box changes update cart through ajax.  This helps keep page/cart in sync.
        vis.initForAjax();

        // We reach here from these possible paths:
        // A) Forward: Full page retrieval: hgTracks is first navigated to (or chrom change)
        // B) Back-button past a full retrieval (B in: ->A,->b,->c(full page),->d,<-c,<-B(again))
        //    B1) Dirty page: at least one non-position change (e.g. 1 track vis changed in b)
        //    B2) Clean page: only position changes from A->b->| 
        var curPos = encodeURIComponent(genomePos.get().replace(/,/g,''));
        var curDbPos = hgTracks.lastDbPos;
        var cachedPos = imageV2.history.getState().data.position;
        var cachedDbPos = imageV2.history.getState().data.lastDbPos;
        // A) Forward: Full page retrieval: hgTracks is first navigated to (or chrom change)
        if (!cachedDbPos) { // Not a back-button operation
            // set the current position into history outright (will replace). No img update needed
            // try/catch: see comment on the other setInHistory call site.
            try {
                imageV2.setInHistory(true);
            } catch (e) {
                console.warn("setInHistory failed, continuing:", e);
            }
        } else { // B) Back-button past a full retrieval
            genomePos.set(decodeURIComponent(cachedPos));
            // B1) Dirty page: at least one non-position change 
            if (imageV2.isDirtyPage()) {
                imageV2.markAsCleanPage();
                // Only forcing a full page refresh if chrom changes
                var cachedChrom = decodeURIComponent(cachedPos).split(':')[0];
                var curChrom    = decodeURIComponent(   curPos).split(':')[0];
                if (cachedChrom === curChrom) {
                    imageV2.navigateInPlace("db="+getDb()+"&"+cachedDbPos, null, false);
                } else {
                    imageV2.fullReload();
                }
            } else {
                // B2) Clean page: only position changes from a->b 
                if (cachedDbPos !== curDbPos) {
                    imageV2.navigateInPlace("db="+getDb()+"&"+cachedDbPos, null, false);
                }
            }
            // Special because FF is leaving vis drop-downs disabled
            vis.restoreFromBackButton();
        }
    },
    
    setInHistory: function (fullPageLoad)
    {   // Keep a position history and allow the back-button to work (sort of)
        // replaceState on initial page load, pushState on each advance
        // When call triggered by back button, the lastPos===newPos, so no action.
        var lastDbPos = imageV2.history.getState().data.lastDbPos;
        var newPos  = encodeURIComponent(genomePos.get().replace(/,/g,''));  // no commas
        var newDbPos  = hgTracks.lastDbPos;
        
        // A full page load could be triggered by back-button, but then there will be a lastPos
        // if this is the case then don't set the position in history again!
        if (fullPageLoad && lastDbPos)
            return;

        if (!lastDbPos || lastDbPos !== newDbPos) {
            // Swap the position into the title
            var title = $('TITLE')[0].text;
            var ttlWords = title.split(' ');
            if (ttlWords.length >= 2) {
                for (var i=1; i < ttlWords.length; i++) {
                    if (ttlWords[i].indexOf(':') >= 0) {
                        ttlWords[i] = genomePos.get();
                    }
                }
                title = ttlWords.join(' ');
            } else
                title = genomePos.get();

            var sid = getHgsid();
            if (fullPageLoad) { 
                // Should only be on initial set-up: first navigation to page
                imageV2.history.replaceState({lastDbPos: newDbPos, position: newPos, hgsid: + sid },title,
                                 "hgTracks?db="+getDb()+"&"+newDbPos+"&hgsid="+sid);
            } else {  
                // Should be when advancing (not-back-button)
                imageV2.history.pushState({lastDbPos: newDbPos, position: newPos, hgsid: + sid },title,
                                 "hgTracks?db="+getDb()+"&"+newDbPos+"&hgsid="+sid);
            }
        }
    }
};

  ///////////////////////////////////////
 //// mouseOver data display 2020-10 ///
///////////////////////////////////////
var mouseOver = {

    items: {},  // items[trackName][] - data for each item in this track
    visible: false,     // keeping track of popUp window visibility
    tracks: {}, // tracks[trackName] - number of data items for this track
    trackType: {},	// key is track name, value is track type from hgTracks
    mouseOverFunction: {}, // key is track name, value mouseOverFunction string
    // key is multiWig container name, value its JSON record.  No prototype, so
    // a track named like an Object method ("constructor") is not found here.
    multiWig: Object.create(null),
    multiWigWidths: Object.create(null), // key is container name, value popup width
    jsonUrl: {},       // list of json files from hidden DIV elements
    maximumWidth: {},   // maximumWidth[trackName] - largest string to display
    popUpDelay: 200,   // 0.2 second delay before popUp appears
    popUpTimer: null,// handle from setTimeout to use in clearTimout(popUpTimer)
    delayDone: true,   // mouse has not left element, still receiving move evts
    delayInProgress: false,        // true while waiting for delay timer
    mostRecentMouseEvt: null,   // to use when mouse delay is finished
    browserTextSize: 12,        // default if not found otherwise
    measureTextBox: null,
    noDataString: "no&nbsp;data",	// message for no data at this position
    noDataSize: 0,	// will be set to size of text 'no data'
    noAverageString: "&nbsp;zoom&nbsp;in&nbsp;to&nbsp;see&nbsp;values&nbsp;",	// "noAverage" function
    noAverageRow: "zoom&nbsp;in&nbsp;to&nbsp;see&nbsp;values",	// the same in a multiWig row

    // items{} - key name is track name, value is an array of data items
    //           where the format of each item can be different for different
    //           data tracks.  For example, the wiggle track is an array of:
    //                   objects: {x1, x2, v, c}
    //           where [x1..x2) is the array index where the value 'v'
    //           is found, and 'c' is the data value count in this value
    //           i.e. when c > 1 the value is a 'mean' of 'c' data values
    // visible - keep track of window visible or not, value: true|false
    //           shouldn't need to do this here, the window knows if it
    //           is visible or not, just ask it for status
    // tracks{}  - tracks that were set up initially, key is track name
    //             value is the number of items (for debugging)
    // maximumWidth{} - key is track name, value is length of longest
    //                  number string as measured when rendered

    // given hgt_....png file name, change to hgt_....json file name
    jsonFileName: function(imgDataId)
    {
      var jsonFile=imgDataId.src.replace(".png", ".json");
      return jsonFile;
    },

    // called from: updateImgForId when it has updated a track in place
    // need to refresh the event handlers and json data
    updateMouseOver: function (trackName, newJson)
    {
      if (! newJson ) { return; }
      // this newJson object appears to be a single trackDb, not
      //  an array of them
      var trackDb = null;
      // so, if the type attribute exists, then it is the trackDb
      if (newJson.type) {
         trackDb = newJson;
      } else {	// otherwise, search through the array
        for ( var id in newJson.trackDb ) {
           if (id === trackName) {
              trackDb = newJson.trackDb[id];
              break;
           }
        }
      }
      var trackType = null;
      var hasChildren = null;
      if (trackDb) {
	trackType = trackDb.type;
	hasChildren = trackDb.hasChildren;
      } else if (hgTracks.trackDb && hgTracks.trackDb[trackName]) {
	trackType = hgTracks.trackDb[trackName].type;
	hasChildren = hgTracks.trackDb[trackName].hasChildren;
      } else if (mouseOver.trackType[trackName]) {
	trackType = mouseOver.trackType[trackName];
      }
      var imgData = "img_data_" + trackName;
      var imgDataId  = document.getElementById(imgData);
      if (hasChildren) {
        // a multiWig container, whatever its type (an hgCollection one is
        // mathWig): its JSON carries a record for the container only when
        // hgTracks wants the popup, and receiveData() then adds the
        // listeners.  With multiWigMouseOver off there is no container
        // record, and the fetch only loads subtrack data nobody uses.
        if (imgDataId) {
          var mwUrl = mouseOver.jsonFileName(imgDataId);
          // fetchJsonData() skips a URL it already fetched, so keep the
          // record we have in that case
          if (! mouseOver.jsonUrl[mwUrl]) {
            delete mouseOver.multiWig[trackName];
            delete mouseOver.multiWigWidths[trackName];
            mouseOver.fetchJsonData(mwUrl);
          }
        }
        return;
      }
      var validType = false;
      if (trackType) {
	if (trackType.indexOf("wig") === 0) { validType = true; }
	if (trackType.indexOf("bigWig") === 0) { validType = true; }
	if (trackType.indexOf("wigMaf") === 0) { validType = false; }
      }
      if (! validType ) { return; }
      var tdData = "td_data_" + trackName;
      var tdDataId  = document.getElementById(tdData);
      if (imgDataId && tdDataId) {
	var url = mouseOver.jsonFileName(imgDataId);
        $( tdDataId ).on("mousemove", mouseOver.mouseMoveDelay);
        $( tdDataId ).on("mouseout", mouseOver.popUpDisappear);
        mouseOver.fetchJsonData(url);  // may be a refresh, don't know
      }
    },

    // given an X coordinate: x, find the index idx
    // in the rects[idx] array where rects[idx].x1 <= x < rects[idx].x2
    // returning -1 when not found
    // The rects come from wigTrack.c in increasing x1 order and do not
    //   overlap, so a binary search finds the one item, in either
    //   display direction.
    // Note, different track types could have different intersection
    //       procedures.  For example, the HiC track will need to intersect
    //       the mouse position within the diamond/square defined by the
    //       items in the display.
    findRange: function (x, rects)
    {
      var lo = 0;
      var hi = rects.length - 1;
      while (lo <= hi) {
         var mid = (lo + hi) >> 1;
         if (x < rects[mid].x1) {
            hi = mid - 1;
         } else if (x >= rects[mid].x2) {
            lo = mid + 1;
         } else {
            return mid;
         }
      }
      return -1;
    },

    popUpDisappear: function () {
      if (mouseOver.visible) {        // should *NOT* have to keep track !*!
        mouseOver.visible = false;
        $('#mouseOverText').css('display','none');
        $('#mouseOverVerticalLine').css('display','none');
      }
      if (mouseOver.popUpTimer) {
         clearTimeout(mouseOver.popUpTimer);
         mouseOver.popUpTimer = null;
      }
      mouseOver.delayDone = true;
      mouseOver.delayInProgress = false;
    },

    popUpVisible: function () {
      if (! mouseOver.visible) {        // should *NOT* have to keep track !*!
        mouseOver.visible = true;
        $('#mouseOverText').css('display','block');
        $('#mouseOverVerticalLine').css('display','block');
      }
    },

    // the value at graphOffset for one subtrack of a multiWig, as HTML
    // without the padding the single-track popup puts around it
    subtrackValue: function (subName, graphOffset)
    {
      if (mouseOver.mouseOverFunction[subName] === "noAverage") {
         return mouseOver.noAverageRow;	// the row label already has the padding
      }
      var items = mouseOver.items[subName];
      if (items) {
         var idx = mouseOver.findRange(graphOffset, items);
         if (idx > -1) { return items[idx].v; }
      }
      return mouseOver.noDataString;
    },

    // HTML for the popup over a multiWig container.  With no overlay the
    // subtracks are drawn in rows, so show the row under the cursor; in the
    // overlay modes show every subtrack.  Returns null when the cursor is
    // not over a row.
    multiWigValue: function (trackName, graphOffset, clientY)
    {
      var mw = mouseOver.multiWig[trackName];
      var subs = mw.s;
      if (mw.m === "none") {
         var img = document.getElementById("img_data_" + trackName);
         if (!img || !img.parentNode) { return null; }
         var yRel = clientY - Math.floor(img.parentNode.getBoundingClientRect().top);
         subs = mw.s.filter(function (sub) {
            return yRel >= sub.y && yRel < sub.y + sub.h;
         });
         if (subs.length === 0) { return null; }
      }
      var rows = [];
      for (var i = 0; i < subs.length; i++) {
         var sub = subs[i];
         rows.push(mouseOver.multiWigRowLabel(mw, sub) +
                   mouseOver.subtrackValue(sub.n, graphOffset) + "&nbsp;");
      }
      return rows.join("<br>");
    },

    // HTML for the start of one multiWig popup row: color swatch and label
    multiWigRowLabel: function (mw, sub)
    {
      var label = sub.l;
      // add and subtract draw one merged graph under the first subtrack's name
      if (mw.m === "add") { label = "sum"; }
      if (mw.m === "subtract") { label = "difference"; }
      var swatch = "";
      if (/^#[0-9a-fA-F]{6}$/.test(sub.c)) {
         swatch = "<span style='color:" + sub.c + "'>&#9632;</span>&nbsp;";
      }
      return "&nbsp;" + swatch + htmlEncode(label) + ":&nbsp;";
    },

    // width of the multiWig popup, the widest row label plus the widest
    // value of that subtrack.  Measured once per JSON record, so the popup
    // does not change width as the values change.
    multiWigWidth: function (trackName)
    {
      if (mouseOver.multiWigWidths[trackName] === undefined) {
         var mw = mouseOver.multiWig[trackName];
         if (0 === mouseOver.noDataSize) {  // no wig record has set it yet
           mouseOver.noDataSize = mouseOver.getWidthOfText(mouseOver.noDataString);
         }
         var widest = 0;
         for (var i = 0; i < mw.s.length; i++) {
            var sub = mw.s[i];
            // receiveData() measured each subtrack's widest value, or the
            // noAverage message for a noAverage subtrack
            var valueWidth = mouseOver.maximumWidth[sub.n] || mouseOver.noDataSize;
            var rowWidth = mouseOver.getWidthOfText(mouseOver.multiWigRowLabel(mw, sub)) +
                           valueWidth;
            if (rowWidth > widest) { widest = rowWidth; }
         }
         // + 2 for rounding in the separate measurements
         mouseOver.multiWigWidths[trackName] = widest + 2;
      }
      return mouseOver.multiWigWidths[trackName];
    },

    //  the evt.currentTarget.id is the td_data_<trackName> element of
    //     the track graphic.  There doesn't seem to be a evt.target.id ?
    mouseInTrackImage: function (evt)
    {
    // the center label also events here, can't use that
    //  plus there is a one pixel line under the center label that has no
    //   id name at all, so verify we are getting the event from the correct
    //   element.
    if (! evt.currentTarget.id.includes("td_data_")) { return; }
    var trackName = evt.currentTarget.id.replace("td_data_", "");
    if (trackName.length < 1) { return; }	// verify valid trackName

    // location of mouse relative to the whole page
    //     even when the top of page has scolled off
    var evtX = Math.floor(evt.pageX);
//  var evtY = Math.floor(evt.pageY);
//  var offX = Math.floor(evt.offsetX);       // no need for evtY or offX

    // find location of this <td> slice in the image, this is the track
    //   image in the graphic, including left margin and center label
    //   This location follows the window scrolling, could go negative
    var tdId  = document.getElementById(evt.currentTarget.id);
    var tdRect = tdId.getBoundingClientRect();
    var tdLeft = Math.floor(tdRect.left);
    var tdTop = Math.floor(tdRect.top);
//    if (tdTop < 0) { return; }  // track is scrolled off top of screen
    var tdWidth = Math.floor(tdRect.width);
    var tdHeight = Math.floor(tdRect.height);
    var tdRight = tdLeft + tdWidth;
    // clientX is the X coordinate of the mouse hot spot
    var clientX = Math.floor(evt.clientX);
    var clientY = Math.floor(evt.clientY);
    // the graphOffset is the index (x coordinate) into the 'items' definitions
    //  of the data value boxes for the graph.  The magic number three
    //   is used elsewhere in this code, note the comment on the constant
    //   LEFTADD.
    var graphOffset = Math.max(0, clientX - tdLeft - 3);
    if (hgTracks.revCmplDisp) {
       graphOffset = Math.max(0, tdRight - clientX);
    }

    var windowUp = false;     // see if window is supposed to become visible
    var mouseOverValue;
    var msgWidth;
    if (!mouseOver.multiWig[trackName] && !mouseOver.items[trackName] &&
        hgTracks.trackDb && hgTracks.trackDb[trackName] &&
        hgTracks.trackDb[trackName].hasChildren) {
        // a container whose record has not arrived, or was not written
        // because nothing in it was drawn: nothing to show
        mouseOver.popUpDisappear();
        return;
    }
    if (mouseOver.multiWig[trackName]) {
        mouseOverValue = mouseOver.multiWigValue(trackName, graphOffset, clientY);
        if (mouseOverValue === null) {	// between rows, or over the center label
            mouseOver.popUpDisappear();
            return;
        }
        msgWidth = mouseOver.multiWigWidth(trackName);
    } else {
        var foundIdx = -1;
        if (mouseOver.items[trackName]) {
           foundIdx = mouseOver.findRange(graphOffset, mouseOver.items[trackName]);
        }
        // can show 'no data' when not found
        mouseOverValue = mouseOver.noDataString;
        if (mouseOver.mouseOverFunction[trackName] === "noAverage") {
           mouseOverValue = mouseOver.noAverageString;
        }
        if (foundIdx > -1) { // value to display
            mouseOverValue = "&nbsp;" + mouseOver.items[trackName][foundIdx].v + "&nbsp;";
        }
        msgWidth = mouseOver.maximumWidth[trackName];
    }
    $('#mouseOverText').html(mouseOverValue);
    // mouseOver.css right-aligns a single value; a multiWig's rows of label and
    // value read better left-aligned, so the color swatches line up
    $('#mouseOverText').css('text-align', mouseOver.multiWig[trackName] ? 'left' : '');
    $('#mouseOverText').width(msgWidth);
    var msgHeight = Math.ceil($('#mouseOverText').height());
    var lineHeight = Math.max(0, tdHeight - msgHeight);
    if (tdTop < 0) {
       lineHeight = Math.max(0, tdHeight + tdTop - msgHeight);
    }
    var msgLeft = Math.max(tdLeft, clientX - (msgWidth/2) - 3); // with magic 3
    var msgTop = Math.max(0, tdTop);
    var lineTop = Math.max(0, msgTop + msgHeight);
    var lineLeft = Math.max(0, clientX - 1);  // magic 3 +  2 for width of indicator box
    if (clientY < msgTop + msgHeight) {	// cursor overlaps with the msg box
      msgLeft = clientX - msgWidth - 6;     // to the left of the cursor
      if (msgLeft < tdLeft || msgLeft < 0) {   // hits left edge, switch
        msgLeft = clientX;         // to right of cursor
      }
    } else {	// apply limits to left and right edges, window or image
      msgLeft = Math.min(msgLeft, tdRight - msgWidth);  // image right limit
      msgLeft = Math.min(msgLeft, $(window).width() - msgWidth); // window right
      msgLeft = Math.max(0, msgLeft);  // left window edge limit
    }
    $('#mouseOverText').css('top',msgTop + "px");
    $('#mouseOverText').css('left',msgLeft + "px");
    $('#mouseOverVerticalLine').css('left',lineLeft + "px");
    $('#mouseOverVerticalLine').css('top',lineTop + "px");
    $('#mouseOverVerticalLine').css('height',lineHeight + "px");
    windowUp = true;      // yes, window is to become visible

    if (windowUp) {     // the window should become visible
      mouseOver.popUpVisible();
    } else {    // the window should disappear
      mouseOver.popUpDisappear();
    } //      window visible/not visible
    },  //      mouseInTrackImage function (evt)

    // timeout calls here upon completion
    delayCompleted: function()
    {
       mouseOver.delayDone = true;
       // mouse could just be sitting there with no events, if there
       // have been events during the timer, the evt has been recorded
       // so the popUp appears where the mouse is while it moved during the
       // time delay since mostRecentMouseEvt is up to date to now
       // If mouse has moved out of element during timeout, the
       // delayInProgress will be false and nothing happens.
       if (mouseOver.delayInProgress) {
          mouseOver.mouseInTrackImage(mouseOver.mostRecentMouseEvt);
       }
    },

    // all mouse move events come here even during timeout
    mouseMoveDelay: function (evt)
    {
      mouseOver.mostRecentMouseEvt = evt;   // record evt for delayCompleted

      if (mouseOver.delayInProgress) {
        if (mouseOver.delayDone) {
          mouseOver.mouseInTrackImage(evt);	// OK to trigger event now
          return;
        } else {
          return; // wait for delay to be done
        }
      }
      mouseOver.delayDone = false;
      mouseOver.delayInProgress = true;
      if (mouseOver.popUpTimer) {
         clearTimeout(mouseOver.popUpTimer);
         mouseOver.popUpTimer = null;
      }
      mouseOver.popUpTimer = setTimeout(mouseOver.delayCompleted, mouseOver.popUpDelay);
    },

    // given a string of text, return width of rendered text size
    // using an off-screen span element that is created here first time through
    getWidthOfText: function (measureThis)
    {
    if(mouseOver.measureTextBox === null){  // set up first time only
        mouseOver.measureTextBox = document.createElement('span');
        var cssText = "position: fixed; width: auto; display: block; text-align: right; left:-999px; top:-999px; font-style:normal; font-size:" + mouseOver.browserTextSize + "px; font-family:" + jQuery('body').css('font-family');
        mouseOver.measureTextBox.style.cssText = cssText;
        document.body.appendChild(mouseOver.measureTextBox);
    }
    mouseOver.measureTextBox.innerHTML = measureThis;
    return Math.ceil(mouseOver.measureTextBox.clientWidth);
    },

    // =======================================================================
    // receiveData() callback for successful JSON request, receives incoming
    //             JSON data and gets it into global variables for use here.
    //  The incoming 'arr' is a a set of objects where the object key name is
    //      the track name, used here as an array reference: arr[trackName]
    //        (currently only one object per json file, one file for each track,
    //           this may change to have multiple tracks in one json file.)
    //  The value associated with each track name
    //  is an array of span definitions, where each element in the array is a
    //     mapBox definition object:
    //        {x1:n, x2:n, value:s}
    //        where n is an integer in the range: 0..width,
    //        and s is the value string to display
    //     wigTrack.c writes them sorted on x1 and not overlapping, which
    //     findRange() relies on for its binary search.
    //  2020-11-24 more generalized incoming data structure, don't care
    //             what the structure is for each item, this will vary
    //             depending upon the type of track.  trackType now remembered
    //             in mouseOver.trackType[trackName]
    // =======================================================================
    receiveData: function (arr)
    {
      mouseOver.popUpDisappear();
      for (var trackName in arr) {
      if (arr[trackName].t === "multiWig") {   // container record, no data
         mouseOver.multiWig[trackName] = arr[trackName];
         delete mouseOver.multiWigWidths[trackName];
         var mwTd = document.getElementById("td_data_" + trackName);
         $( mwTd ).off("mousemove", mouseOver.mouseMoveDelay);
         $( mwTd ).off("mouseout", mouseOver.popUpDisappear);
         $( mwTd ).on("mousemove", mouseOver.mouseMoveDelay);
         $( mwTd ).on("mouseout", mouseOver.popUpDisappear);
         continue;
      }
	// clear these variables if they existed before
      if (mouseOver.trackType[trackName]) {mouseOver.trackType[trackName] = undefined;}
      if (mouseOver.items[trackName]) {mouseOver.items[trackName] = undefined;}
      if (mouseOver.tracks[trackName]) {mouseOver.tracks[trackName] = 0;}
      mouseOver.items[trackName] = [];      // start array
      mouseOver.trackType[trackName] = arr[trackName].t;
      if (arr[trackName].hasOwnProperty('mo')) {
         mouseOver.mouseOverFunction[trackName] = arr[trackName].mo;
      } else {
         delete mouseOver.mouseOverFunction[trackName];
      }
      // add a 'mousemove' and 'mouseout' event listener to each track
      //     display object
      var tdData = "td_data_" + trackName;
      var tdDataId  = document.getElementById(tdData);
// from jQuery doc:
//  As the .mousemove() method is just a shorthand
//    for .on( "mousemove", handler ), detaching is possible
//      using .off( "mousemove" ).
      $( tdDataId ).on("mousemove", mouseOver.mouseMoveDelay);
      $( tdDataId ).on("mouseout", mouseOver.popUpDisappear);
      var itemCount = 0;	// just for monitoring purposes
      // save incoming x1,x2,v data into the mouseOver.items[trackName][] array
      var lengthLongestNumberString = 0;
      var longestNumber = 0;
      var hasMean = false;
      for (var datum in arr[trackName].d) {      // .d is the data array
         if (arr[trackName].d[datum].c > 1) { hasMean = true; }
         var lenV = arr[trackName].d[datum].v.toString().length;
         if (lenV > lengthLongestNumberString) {
	   lengthLongestNumberString = lenV;
	   longestNumber = arr[trackName].d[datum].v;
         }
        mouseOver.items[trackName].push(arr[trackName].d[datum]);
       ++itemCount;
      }
      mouseOver.tracks[trackName] = itemCount;	// != 0 -> indicates valid track
      var mouseOverValue = "";
      if (hasMean) {
         mouseOverValue = "&nbsp;~&nbsp;" + longestNumber + "&nbsp;";
      } else {
         mouseOverValue = "&nbsp;" + longestNumber + "&nbsp;";
      }
      if (mouseOver.mouseOverFunction[trackName] === "noAverage") {
         mouseOverValue = mouseOver.noAverageString;
      }
      $('#mouseOverText').css('fontSize',mouseOver.browserTextSize + "px");
      var maximumWidth = mouseOver.getWidthOfText(mouseOverValue);
      if ( 0 === mouseOver.noDataSize) {  // only need to do this once
        mouseOver.noDataSize = mouseOver.getWidthOfText(mouseOver.noDataString);
      }
      if (mouseOver.noDataSize > maximumWidth) {
          maximumWidth = mouseOver.noDataSize;
      }
      mouseOver.maximumWidth[trackName] = maximumWidth;
      }
    },  //      receiveData: function (arr)

    failedRequest: function(url)
    {   // failed request to get json data, remove it from the URL list
      if (mouseOver.jsonUrl[url]) {
        delete mouseOver.jsonUrl[url];
      }
    },

    // =========================================================================
    // fetchJsonData() sends JSON request, callback to receiveData() upon return
    // =========================================================================
    fetchJsonData: function (url)
    {
       // avoid fetching the same URL multiple times.  Multiple track data
       // can be in a single json file
       if (mouseOver.jsonUrl[url]) {
          mouseOver.jsonUrl[url] += 1;
          return;
       }
       mouseOver.jsonUrl[url] = 1;     // remember already done this one
       var xmlhttp = new XMLHttpRequest();
       xmlhttp.onreadystatechange = function() {
         if (4 === this.readyState && 200 === this.status) {
            var mapData = JSON.parse(this.responseText);
            mouseOver.receiveData(mapData);
         } else {
            if (4 === this.readyState && 404 === this.status) {
               mouseOver.failedRequest(url);
            }
         }
       };
    xmlhttp.open("GET", url, true);
    xmlhttp.send();  // sends request and exits this function
                     // the onreadystatechange callback above will trigger
                     // when the data has safely arrived
    },

    getData: function ()
    {
      // check for the hidden div elements for mouseOverData
      // single file version can find many trackNames, but will all
      // be the same URL
      var trackList = document.getElementsByClassName("mouseOverData");
      for (var i = 0; i < trackList.length; i++) {
        var trackName = trackList[i].getAttribute('name');
        var jsonFileUrl = trackList[i].getAttribute('jsonUrl');
        if (jsonFileUrl) { mouseOver.fetchJsonData(jsonFileUrl); }
      }
    },

    // any scrolling turns the popUp message off
    scroll: function()
    {
    if (mouseOver.visible) { mouseOver.popUpDisappear(); }
    },

    addListener: function () {
        mouseOver.visible = false;
        if (window.browserTextSize) {
           mouseOver.browserTextSize = window.browserTextSize;
        }
        window.addEventListener('scroll', mouseOver.scroll, false);
        // Call getData directly since the DOM is already parsed by the time
        // $(document).ready() calls addListener.
        mouseOver.getData();
    }
};	//	var mouseOver

  //////////////////////
 //// track search ////
//////////////////////
var trackSearch = {

    searchKeydown: function (event)
    {
        if (event.which === 13) {
            // Required to fix problem on IE and Safari where value of hgt_tSearch is "-"
            //    (i.e. not "Search").
            // NOTE: must match TRACK_SEARCH_PAGER in hg/inc/searchTracks.h
            $("input[name=hgt_tsPage]").val(0);  
            $('#trackSearch').submit();
            // This doesn't work with IE or Safari.
            // $('#searchSubmit').trigger("click");
        }
    },

    init: function ()
    {
        // Track search uses tabs
        if ($("#tabs").length > 0) {
            // Search page specific code

            var val = $('#currentTab').val();
            $("#tabs").tabs({
                                show: function(event, ui) {
                                    $('#currentTab').val(ui.newPanel[0].id);
                                },
                                activate: function(event, ui) { findTracks.switchTabs(ui); }
                            });
            $('#tabs').show();
            if (val === 'simpleTab' && $('div#found').length < 1) {
                $('input#simpleSearch').trigger("focus");
            }
            $("#tabs").css('font-family', jQuery('body').css('font-family'));
            $("#tabs").css('font-size', jQuery('body').css('font-size'));
            $('.submitOnEnter').on("keydown", trackSearch.searchKeydown);
            findTracks.normalize();
            findTracks.updateMdbHelp(0);
        }
    }
};

////////
// Download Current Tracks in window Dialog
////////
var downloadCurrentTrackData = {
    downloadData: {}, // container for holding data while it comes in from the api
    sequenceData: null, // the region's DNA, only fetched for the GenBank output
    trackInfo: {}, // trackDb of the requested tracks, keyed by the name sent to the api
    currentRequests: {}, // pending requests
    intervalId: null, // the id of the timer that waits on the api
    // format, headers option and file name, read when Download is clicked and not when the
    // data arrives, so that changing the dialog during the wait does not change the file
    outOptions: null,

    // the keys of an api getData/track reply that are not tracks
    nonTrackKeys: new Set(["chrom", "dataTime", "dataTimeStamp", "downloadTime", "downloadTimeStamp",
        "start", "end", "track", "trackType", "genome", "itemsReturned", "columnTypes",
        "bigDataUrl", "chromSize", "hubUrl"]),

    failedTrackDataRequest: function(status, msg) {
        // the api answers an error with json, but a proxy or apache error page does not,
        // and a dropped connection has no answer at all
        let error = null;
        try {
            error = JSON.parse(msg).error;
        } catch (e) {
            error = null;
        }
        if (!error) {
            error = (status === 0) ? "no answer from the server" :
                "the server answered with status " + status;
        }
        alert("Download failed. Error message: '" + error + "'");
    },

    requestFinished: function(xhr, key, useReply) {
        // Every way a request can end has to remove its key: makeDownloadFile waits for
        // currentRequests to be empty, and startDownload allows only one download at a
        // time, so a key that stays behind blocks the dialog until the page is reloaded.
        delete downloadCurrentTrackData.currentRequests[key];
        if (xhr.status === 200) {
            let reply = null;
            try {
                reply = JSON.parse(xhr.responseText);
            } catch (e) {
                reply = null;
            }
            if (reply !== null) {
                useReply(reply);
                return;
            }
        }
        // GenBank sends two requests, report only the first of them that fails
        if (downloadCurrentTrackData.intervalId !== null) {
            downloadCurrentTrackData.stopWaiting();
            downloadCurrentTrackData.failedTrackDataRequest(xhr.status, xhr.responseText);
        }
    },

    receiveTrackData: function(track, data) {
        downloadCurrentTrackData.downloadData[track] = data;
    },

    setBusy: function(busy) {
        // the dialog gives no other sign that anything is happening between the click and
        // the browser's own download, which is seconds once a few tracks are selected
        $("#downloadTracksStatus").toggle(busy);
        $("#downloadTracksGo").prop("disabled", busy);
    },

    stopWaiting: function() {
        // clear the timer that waits on the api and forget its id, so that the next
        // download can start.  The id has to be forgotten and not just cleared: it is
        // the one place that records whether a download is still running
        clearInterval(downloadCurrentTrackData.intervalId);
        downloadCurrentTrackData.intervalId = null;
        downloadCurrentTrackData.setBusy(false);
    },

    convertJson: function(data, outType, withHeaders) {
        if (outType !== "tsv" && outType !== "csv") {
            alert("ERROR: incorrect output format option");
            return null;
        }
        let outSep = outType === "tsv" ? '\t' : ',';
        // TODO: someday we will probably want to include some of these fields
        // for each track downloaded, perhaps as an option
        let ignoredKeys = downloadCurrentTrackData.nonTrackKeys;
        let columnTypes;
        let cleanData = {};
        // first get rid of top level non track object keys.  A track's value is always
        // the array of its rows, so anything else is one of the api's own fields: that
        // test, rather than the list of names, is what keeps a field the api adds later
        // from being written out as if it were a track.  maxItemsLimit and
        // dataDownloadUrl, which only show up when a reply was truncated, used to end up
        // here, and the string one was then iterated one character per row
        _.each(data, function(val, key) {
            if (ignoredKeys.has(key) || !Array.isArray(val)) {
                // squirrel away the columnTypes if requested
                if (key === "columnTypes") {
                    columnTypes = data[key];
                }
            } else {
                cleanData[key] = data[key];
            }
        });
        // now go through each track and format it correctly
        let str = "";
        _.each(cleanData, function(val, track) {
            str += "track name=\"" + track + "\"\n";
            if (withHeaders) {
                let headers = [];
                if (columnTypes && columnTypes[track]) {
                    for (let i of columnTypes[track]) {
                        headers.push(i.name);
                    }
                    if (headers.length) {
                        str += headers.join(outSep) + "\n";
                    }
                }
            }
            for (let row of val) {
                for (let i = 0; i < row.length; i++) {
                    str += JSON.stringify(row[i]);
                    if (i+1 < row.length) { str += outSep; }
                }
                str += "\n";
            }
            str += "\n"; // extra new line after each track oh well
        });
        return new Blob([str], {type: "text/plain"});
    },

    // The GenBank flat file writer below turns the region's DNA plus the track
    // items into a feature table. The format is fixed column: feature keys start
    // at column 6, locations and qualifiers at column 22, lines wrap at 80.

    gbIndent: "                     ", // 21 spaces, the qualifier indent

    gbWrap: function(firstPrefix, contPrefix, text, breakChars) {
        // wrap text to 79 columns, breaking after one of breakChars, and put
        // contPrefix in front of every line but the first
        let out = "";
        let line = firstPrefix + text;
        while (line.length > 79) {
            let breakPos = -1;
            for (let c of breakChars) {
                breakPos = Math.max(breakPos, line.lastIndexOf(c, 78));
            }
            if (breakPos <= contPrefix.length) {
                breakPos = 78;  // nothing to break on, cut it
            }
            out += line.slice(0, breakPos + 1).replace(/\s+$/, "") + "\n";
            line = contPrefix + line.slice(breakPos + 1).replace(/^\s+/, "");
        }
        return out + line + "\n";
    },

    gbQualifier: function(name, value) {
        // a /name="value" qualifier. Inner quotes are doubled, as the format wants,
        // and very long values are cut, they are usually not what people are after
        let str = String(value).replace(/\s+/g, " ");
        if (str.length > 300) {
            str = str.slice(0, 300) + "...";
        }
        // the doubling has to come after the cut: cutting a doubled pair in half would
        // leave a lone quote, and the value would end there as far as a parser is concerned
        str = str.replace(/"/g, '""');
        return downloadCurrentTrackData.gbWrap(downloadCurrentTrackData.gbIndent,
            downloadCurrentTrackData.gbIndent, "/" + name + "=\"" + str + "\"", " ");
    },

    gbLocation: function(blocks, strand, partialLeft, partialRight) {
        // blocks are [start, end] pairs, 1-based, inclusive, in ascending order.
        // "<" and ">" mark a feature that runs off the edge of the downloaded region
        let parts = [];
        for (let i = 0; i < blocks.length; i++) {
            let s = String(blocks[i][0]);
            let e = String(blocks[i][1]);
            if (i === 0 && partialLeft) { s = "<" + s; }
            if (i === blocks.length - 1 && partialRight) { e = ">" + e; }
            parts.push(s === e ? s : s + ".." + e);
        }
        let loc = parts.length > 1 ? "join(" + parts.join(",") + ")" : parts[0];
        if (strand === "-") {
            loc = "complement(" + loc + ")";
        }
        return loc;
    },

    gbFeature: function(key, blocks, strand, partialLeft, partialRight, quals) {
        let loc = downloadCurrentTrackData.gbLocation(blocks, strand, partialLeft, partialRight);
        let str = downloadCurrentTrackData.gbWrap("     " + key.padEnd(16),
            downloadCurrentTrackData.gbIndent, loc, ",");
        for (let q of quals) {
            str += downloadCurrentTrackData.gbQualifier(q[0], q[1]);
        }
        return str;
    },

    // columns that become the feature location or a dedicated qualifier, so they
    // are not repeated as /note
    gbCoordColumns: new Set(["chrom", "chromStart", "chromEnd", "txStart", "txEnd",
        "tStart", "tEnd", "tName", "tSize", "start", "end", "strand", "blockCount",
        "blockSizes", "chromStarts", "blockStarts", "tStarts", "qStarts", "exonCount",
        "exonStarts", "exonEnds", "thickStart", "thickEnd", "cdsStart", "cdsEnd",
        "reserved", "itemRgb", "bin"]),

    gbTrackFeatures: function(trackName, label, type, rows, colTypes, winStart, winEnd) {
        // turn the api rows of one track into GenBank feature table entries,
        // returns a list of {start:, text:} so that all tracks can be sorted together
        let idx = {};
        if (colTypes) {
            colTypes.forEach(function(col, i) { idx[col.name] = i; });
        } else {
            // no column info from the api, assume the usual bed order
            ["chrom", "chromStart", "chromEnd", "name", "score", "strand"].forEach(
                function(n, i) { idx[n] = i; });
        }
        let pick = function(names) {
            for (let n of names) {
                if (n in idx) { return n; }
            }
            return null;
        };
        let startCol = pick(["chromStart", "txStart", "tStart", "start"]);
        let endCol = pick(["chromEnd", "txEnd", "tEnd", "end"]);
        if (startCol === null || endCol === null) {
            return [];  // no coordinates, nothing we can place on the sequence
        }
        let nameCol = pick(["name", "qName", "geneName", "id"]);
        let geneCol = pick(["geneName", "name2", "geneSymbol", "gene"]);
        let strandCol = pick(["strand"]);
        let cdsStartCol = pick(["thickStart", "cdsStart"]);
        let cdsEndCol = pick(["thickEnd", "cdsEnd"]);
        let sizesCol = pick(["blockSizes"]);
        let relStartsCol = pick(["chromStarts", "blockStarts"]);
        let absStartsCol = pick(["tStarts"]);
        let exonStartsCol = pick(["exonStarts"]);
        let exonEndsCol = pick(["exonEnds"]);
        let splitNums = function(str) {
            if (str === null || str === undefined) { return []; }
            return String(str).split(",").filter(function(s) { return s.length > 0; }).map(Number);
        };
        // cut blocks down to the region and make them 1-based and relative to it
        let clip = function(blocks) {
            let out = [];
            for (let b of blocks) {
                let s = Math.max(b[0], winStart);
                let e = Math.min(b[1], winEnd);
                if (e > s) { out.push([s - winStart + 1, e - winStart]); }
            }
            return out;
        };
        let features = [];
        for (let row of rows) {
            if (!Array.isArray(row)) { continue; }
            let start = Number(row[idx[startCol]]);
            let end = Number(row[idx[endCol]]);
            if (isNaN(start) || isNaN(end)) { continue; }
            let strand = strandCol !== null ? String(row[idx[strandCol]] || "") : "";
            // a psl strand can be two characters, the target strand is the last one
            strand = strand.length > 0 ? strand.slice(-1) : "";
            let blocks = null;
            if (sizesCol !== null && (relStartsCol !== null || absStartsCol !== null)) {
                // bed12 block starts are relative to chromStart, psl tStarts are not
                let relative = relStartsCol !== null;
                let sizes = splitNums(row[idx[sizesCol]]);
                let starts = splitNums(row[idx[relative ? relStartsCol : absStartsCol]]);
                let offset = relative ? start : 0;
                if (sizes.length > 0 && sizes.length === starts.length) {
                    blocks = [];
                    for (let i = 0; i < sizes.length; i++) {
                        blocks.push([offset + starts[i], offset + starts[i] + sizes[i]]);
                    }
                }
            } else if (exonStartsCol !== null && exonEndsCol !== null) {
                let exonStarts = splitNums(row[idx[exonStartsCol]]);
                let exonEnds = splitNums(row[idx[exonEndsCol]]);
                if (exonStarts.length > 0 && exonStarts.length === exonEnds.length) {
                    blocks = [];
                    for (let i = 0; i < exonStarts.length; i++) {
                        blocks.push([exonStarts[i], exonEnds[i]]);
                    }
                }
            }
            // a block list that does not describe the item is a sign the columns hold
            // something else, so fall back to one block covering the whole item
            if (blocks !== null) {
                let blockEnd = start;
                for (let b of blocks) {
                    if (b[0] < blockEnd || b[1] <= b[0] || b[1] > end) {
                        blocks = null;
                        break;
                    }
                    blockEnd = b[1];
                }
            }
            if (blocks === null) {
                blocks = [[start, end]];
            }
            let exons = clip(blocks);
            if (exons.length === 0) { continue; }
            let quals = [];
            let name = nameCol !== null ? String(row[idx[nameCol]]) : "";
            if (name.length > 0) {
                quals.push(["label", name]);  // what sequence viewers show on the feature
            }
            if (geneCol !== null && geneCol !== nameCol && row[idx[geneCol]]) {
                quals.push(["gene", row[idx[geneCol]]]);
            }
            // the track name is in here too, it is what leads back to the browser or the api
            quals.push(["note", "UCSC track: " +
                (label === trackName ? trackName : label + " (" + trackName + ")")]);
            for (let col in idx) {
                if (downloadCurrentTrackData.gbCoordColumns.has(col) ||
                        col === nameCol || col === geneCol) {
                    continue;
                }
                let val = row[idx[col]];
                if (val === null || val === undefined || val === "" || val === ".") {
                    continue;
                }
                quals.push(["note", col + ": " + val]);
            }
            let cdsStart = cdsStartCol !== null ? Number(row[idx[cdsStartCol]]) : 0;
            let cdsEnd = cdsEndCol !== null ? Number(row[idx[cdsEndCol]]) : 0;
            let hasCds = downloadCurrentTrackData.isGeneModelType(type) &&
                !isNaN(cdsStart) && !isNaN(cdsEnd) && cdsEnd > cdsStart;
            let key = "misc_feature";
            if (hasCds) {
                key = "mRNA";
            } else if (blocks.length > 1) {
                key = "misc_RNA";
            }
            features.push({start: exons[0][0],
                text: downloadCurrentTrackData.gbFeature(key, exons, strand,
                    start < winStart, end > winEnd, quals)});
            if (hasCds) {
                let cdsBlocks = [];
                for (let b of blocks) {
                    let s = Math.max(b[0], cdsStart);
                    let e = Math.min(b[1], cdsEnd);
                    if (e > s) { cdsBlocks.push([s, e]); }
                }
                let cdsExons = clip(cdsBlocks);
                if (cdsExons.length > 0) {
                    features.push({start: cdsExons[0][0],
                        text: downloadCurrentTrackData.gbFeature("CDS", cdsExons, strand,
                            cdsStart < winStart, cdsEnd > winEnd, quals)});
                }
            }
        }
        return features;
    },

    convertGenbank: function(data, seqData) {
        // write a GenBank flat file: the DNA of the region plus the track items
        // as features. Coordinates are 1-based and relative to the region.
        if (!seqData || !seqData.dna) {
            alert("Download failed: could not get the sequence for this region.");
            return null;
        }
        let seq = seqData.dna.toLowerCase();
        // the sequence reply is what the coordinates are relative to, so it sets the
        // region.  It is also the only one of the two that names the sequence on a hub
        // assembly, and it names it the way the assembly does, e.g. CP139523.1 rather
        // than the chr1 alias the browser displays
        let chrom = seqData.chrom !== undefined ? seqData.chrom : data.chrom;
        let winStart = seqData.start !== undefined ? seqData.start : data.start;
        let winEnd = winStart + seq.length;
        // a hub assembly arrives as hub_<id>_<accession>, and the hub id is local to this
        // browser session, so it has no business in a file someone keeps or passes on
        let db = undecoratedTrack(data.genome);
        let columnTypes = data.columnTypes;
        let features = [];
        let skipped = [];
        _.each(data, function(val, track) {
            if (downloadCurrentTrackData.nonTrackKeys.has(track) || !Array.isArray(val)) {
                return;
            }
            let tdb = downloadCurrentTrackData.trackInfo[track] || {};
            let label = tdb.shortLabel || track;
            if (downloadCurrentTrackData.isWiggleType(tdb.type)) {
                // the dialog greys these out, this is for a track that got here anyway:
                // one feature per wiggle value would be millions of lines and would
                // mean nothing to a sequence viewer
                skipped.push(label);
                return;
            }
            features = features.concat(downloadCurrentTrackData.gbTrackFeatures(track, label,
                tdb.type, val, columnTypes ? columnTypes[track] : null, winStart, winEnd));
        });
        features.sort(function(a, b) { return a.start - b.start; });

        let posStr = chrom + ":" + (winStart + 1) + "-" + winEnd;
        let months = ["JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                      "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"];
        let now = new Date();
        let date = String(now.getDate()).padStart(2, "0") + "-" + months[now.getMonth()] +
            "-" + now.getFullYear();
        let organism = hgTracks.organism || db;
        let sciName = hgTracks.scientificName || organism;
        let str = "LOCUS       " + (db + "_" + chrom + "_" + (winStart + 1) + "_" + winEnd).padEnd(16) +
            " " + String(seq.length).padStart(11) + " bp    DNA     linear   UNK " + date + "\n";
        str += downloadCurrentTrackData.gbWrap("DEFINITION  ", "            ",
            sciName + " " + posStr + " (" + db + "), from the UCSC Genome Browser.", " ");
        str += "ACCESSION   " + chrom + "\n";
        str += "VERSION     " + chrom + "\n";
        str += "KEYWORDS    .\n";
        str += "SOURCE      " + organism + "\n";
        str += "  ORGANISM  " + sciName + "\n";
        str += downloadCurrentTrackData.gbWrap("COMMENT     ", "            ",
            "Sequence and annotations downloaded from the UCSC Genome Browser, " +
            "https://genome.ucsc.edu. Assembly " + db + ", region " + posStr +
            ". Positions in this file are relative to the start of the region.", " ");
        if (data.maxItemsLimit) {
            str += downloadCurrentTrackData.gbWrap("            ", "            ",
                "INCOMPLETE: the data API stopped at the limit it puts on one request, so " +
                "some annotations in this region are missing from this file.", " ");
        }
        if (skipped.length > 0) {
            str += downloadCurrentTrackData.gbWrap("            ", "            ",
                "Not included, these tracks hold numeric data rather than features: " +
                skipped.join(", ") + ".", " ");
        }
        str += "FEATURES             Location/Qualifiers\n";
        str += downloadCurrentTrackData.gbFeature("source", [[1, seq.length]], "", false, false,
            [["organism", sciName], ["mol_type", "genomic DNA"],
             ["note", "UCSC Genome Browser assembly " + db + ", " + posStr]]);
        for (let feature of features) {
            str += feature.text;
        }
        str += "ORIGIN      \n";
        for (let i = 0; i < seq.length; i += 60) {
            let line = String(i + 1).padStart(9);
            for (let j = 0; j < 60; j += 10) {
                line += " " + seq.slice(i + j, i + j + 10);
            }
            str += line.replace(/\s+$/, "") + "\n";
        }
        str += "//\n";
        return new Blob([str], {type: "text/plain"});
    },

    makeDownloadFile: function(key) {
        if (_.keys(downloadCurrentTrackData.currentRequests).length === 0) {
            // first stop the timer so we don't execute again
            downloadCurrentTrackData.stopWaiting();
            let outType = downloadCurrentTrackData.outOptions.outType;
            let withHeaders = downloadCurrentTrackData.outOptions.withHeaders;
            let data = downloadCurrentTrackData.downloadData[key];
            var blob = null;
            if (outType === 'json') {
                blob = new Blob([JSON.stringify(data)], {type: "text/plain"});
            } else if (outType === 'gb') {
                blob = downloadCurrentTrackData.convertGenbank(data,
                    downloadCurrentTrackData.sequenceData);
            } else {
                blob = downloadCurrentTrackData.convertJson(data, outType, withHeaders);
            }
            if (blob) {
                anchor = document.createElement("a");
                anchor.href = URL.createObjectURL(blob);
                fname = downloadCurrentTrackData.outOptions.fileName;
                if (fname.length === 0) {
                    fname = "trackDownload.txt";
                }
                switch (outType) {
                    case "tsv":
                        if (!fname.endsWith(".tsv")) {fname += ".tsv";}
                        break;
                    case "csv":
                        if (!fname.endsWith(".csv")) {fname += ".csv";}
                        break;
                    case "gb":
                        if (!fname.endsWith(".gb")) {fname += ".gb";}
                        break;
                    default:
                        if (!fname.endsWith(".txt")) {fname += ".txt";}
                        break;
                }
                anchor.download = fname;
                anchor.click();
                window.URL.revokeObjectURL(anchor.href);
                downloadCurrentTrackData.downloadData = {};
                downloadCurrentTrackData.sequenceData = null;
            }
            // the api stops at a limit on the number of items it will return and says so
            // in the reply. Say it out loud: the file looks complete otherwise, and a
            // truncated set of annotations is worse than none if nobody notices
            if (data && data.maxItemsLimit) {
                alert("Your file is incomplete. The data API returned " +
                    (data.itemsReturned ? data.itemsReturned.toLocaleString() + " items and " : "") +
                    "stopped at the limit it puts on one request. Zoom in, or select fewer " +
                    "tracks, to get everything in this region. The Table Browser and our " +
                    "download server have no such limit.");
            }
        }
    },

    startDownload: function() {
        // A second click while the first download is still running used to start a second
        // timer and overwrite the id of the first, leaving a timer nothing could stop:  it
        // went on firing every 200ms after the data had been handed over and cleared, with
        // nothing left to build a file from.  One download at a time, and the click that
        // comes too early is simply ignored, the one already running will finish.
        if (downloadCurrentTrackData.intervalId !== null) {
            return;
        }
        trackList = [];
        downloadCurrentTrackData.trackInfo = {};
        $(".downloadTrackName:checked").each(function(i, elem) {
            trackName = elem.id;
            if (getDb().startsWith("hub_")) {
                // when we are working with assembly hubs, we undecorate the name
                trackName = undecoratedTrack(elem.id);
            }
            // the api replies with the undecorated name, keep the trackDb under it
            downloadCurrentTrackData.trackInfo[trackName] = hgTracks.trackDb[elem.id];
            trackList.push(trackName);
        });
        if (trackList.length == 0) {
            alert("At least one track must be selected");
            return;
        } else if (trackList.length > 100) {
            alert("Too many tracks requested. Please limit requests to 100 tracks or less");
            return;
        } else if (trackList.join(',').length > 7000) {
            // tracks with too long of names and we hit the max URI length allowed
            // by Apache, I doubt this could happen without requesting more than the
            // 100 tracks allowed above, but just in case:
            alert("Too many tracks requested");
            return;
        }
        chrom = hgTracks.chromName;
        start = hgTracks.winStart;
        end = hgTracks.winEnd;
        db = getDb();
        let outType = $("#outputFormat")[0].selectedOptions[0].value;
        if (outType === "gb") {
            // GenBank output carries the DNA of the region as well, so it can get big.
            // The api itself would serve most of a chromosome, but the sequence arrives as
            // one json string and is then copied into the file, so the web browser needs
            // several times the region in memory and a big region can kill the tab.
            let regionLimit = downloadCurrentTrackData.genbankRegionLimit();
            if (end - start > regionLimit) {
                alert("This region is " + (end - start).toLocaleString() + " bp, more than the " +
                    regionLimit.toLocaleString() + " bp limit for " +
                    "GenBank output: the file holds the sequence of the whole region and your " +
                    "web browser may not have the memory to build it. Zoom in, or use the Table " +
                    "Browser or our download server for a whole chromosome.");
                return;
            }
            if (end - start > 5000000 &&
                    !confirm("This region is " + (end - start).toLocaleString() + " bp. " +
                        "The GenBank file contains the sequence of the whole region and " +
                        "may take a while to build. Continue?")) {
                return;
            }
            downloadCurrentTrackData.sequenceData = null;
            let seqUrl = "../cgi-bin/hubApi/getData/sequence?";
            seqUrl += "chrom=" + chrom;
            seqUrl += ";start=" + start;
            seqUrl += ";end=" + end;
            seqUrl += ";genome=" + db;
            var seqRequest = new XMLHttpRequest();
            downloadCurrentTrackData.currentRequests[seqUrl] = true;
            seqRequest.onreadystatechange = function() {
                if (4 === this.readyState) {
                    downloadCurrentTrackData.requestFinished(this, seqUrl, function(reply) {
                        downloadCurrentTrackData.sequenceData = reply;
                    });
                }
            };
            seqRequest.open("GET", seqUrl, true);
            seqRequest.send();
        }
        apiUrl = "../cgi-bin/hubApi/getData/track?";
        apiUrl += "chrom=" + chrom;
        apiUrl += ";start=" + start;
        apiUrl += ";end=" + end;
        apiUrl += ";genome=" + db;
        apiUrl += ";jsonOutputArrays=1";
        apiUrl += ";track=" + trackList.join(',');
        var xmlhttp = new XMLHttpRequest();
        downloadCurrentTrackData.currentRequests[apiUrl] = true;
        xmlhttp.onreadystatechange = function() {
            if (4 === this.readyState) {
                downloadCurrentTrackData.requestFinished(this, apiUrl, function(reply) {
                    downloadCurrentTrackData.receiveTrackData(apiUrl, reply);
                });
            }
        };
        xmlhttp.open("GET", apiUrl, true);
        xmlhttp.send();  // sends request and exits this function
        // the onreadystatechange callback above will trigger
        // when the data has safely arrived
        // wait for the request to complete before making the download file
        downloadCurrentTrackData.outOptions = {
            outType: outType,
            withHeaders: document.getElementById("downloadTrackHeaders").checked,
            fileName: $("#downloadFileName")[0].value
        };
        downloadCurrentTrackData.setBusy(true);
        downloadCurrentTrackData.intervalId = setInterval(downloadCurrentTrackData.makeDownloadFile, 200, apiUrl);
    },


    // file name suffix per output format, the same ones makeDownloadFile appends
    fileExtensions: {json: ".txt", csv: ".csv", tsv: ".tsv", gb: ".gb"},

    // Bases. Only the fallback: hgTracks.c writes the hg.conf setting of the same name
    // into the page, and that is what normally decides. Kept here so the check still has
    // a sane number if the page was served without it, e.g. from a cached javascript
    // file older than the setting.
    maxGenbankRegionDefault: 25000000,

    genbankRegionLimit: function() {
        return (typeof maxGenbankRegion !== 'undefined' && maxGenbankRegion > 0) ?
            maxGenbankRegion : downloadCurrentTrackData.maxGenbankRegionDefault;
    },

    isGeneModelType: function(type) {
        // only these carry a transcript model, where the thick part really is the CDS.
        // bigRmsk, for one, keeps the aligned parts of a repeat in the same columns, and
        // calling that a coding sequence would put an invented protein in the file
        let words = (type || "").split(" ");
        if (words[0] === "genePred" || words[0] === "bigGenePred") {
            return true;
        }
        if (words[0] === "bed" || words[0] === "bigBed") {
            return parseInt(words[1], 10) >= 12;
        }
        return false;
    },

    isWiggleType: function(type) {
        // numeric data, which has no GenBank feature equivalent.  Only the first word
        // of the type, so that wigMaf, which does have features, is not caught
        let first = (type || "").split(" ")[0];
        return first === "wig" || first === "bigWig" || first === "mathWig" ||
            first === "bedGraph";
    },

    outputFormatChanged: function(outType) {
        // keep the rest of the dialog in step with the format that is now selected
        let isGenbank = outType === "gb";
        $("#downloadHeaderOpt").toggle(!isGenbank);
        $("#downloadGenbankNote").toggle(isGenbank);
        // show the suffix the file will really get
        let nameInput = document.getElementById("downloadFileName");
        if (nameInput) {
            let ext = downloadCurrentTrackData.fileExtensions[outType] || ".txt";
            nameInput.value = nameInput.value.replace(/\.(txt|csv|tsv|gb|json)$/i, "") + ext;
        }
        // GenBank has nothing to write for a wiggle, so grey those tracks out
        $(".downloadTrackName").each(function(i, elem) {
            if (elem.dataset.alwaysDisabled === "1" ||
                    !downloadCurrentTrackData.isWiggleType(elem.dataset.trackType)) {
                return;
            }
            if (isGenbank) {
                // remember the tick so that leaving GenBank again puts it back
                if (!elem.disabled) {
                    elem.dataset.checkedBeforeGb = elem.checked ? "1" : "0";
                }
                elem.checked = false;
            } else if (elem.dataset.checkedBeforeGb !== undefined) {
                elem.checked = elem.dataset.checkedBeforeGb === "1";
                delete elem.dataset.checkedBeforeGb;
            }
            elem.disabled = isGenbank;
            let label = elem.nextElementSibling;
            if (label && label.tagName === "LABEL") {
                label.style.color = isGenbank ? "#888" : "";
            }
        });
    },

    showDownloadUi: function() {
        // Populate the dialog with the current list of tracks
        // and allow the user to select which ones to download
        // Grey out tracks that are currently unsupported by the api
        // or are protected data
        var downloadDialog = $("#downloadDialog")[0];
        if (!downloadDialog) {
            downloadDialog = document.createElement("div");
            downloadDialog.id = "downloadDialog";
            downloadDialog.style = "display: none";
            document.body.append(downloadDialog);
            var popMaxHeight = ($(window).height() - 40);
            var popMaxWidth  = ($(window).width() - 40);
            var popWidth     = 700;
            if (popWidth > popMaxWidth)
                popWidth = popMaxWidth;
            downloadTrackDataButtons = {};
            downloadTrackDataButtons.Download = downloadCurrentTrackData.startDownload;
            downloadTrackDataButtons.Cancel = function(){
                $(this).dialog("close");
            };
            $(downloadDialog).dialog({
                title: "Download track data in view",
                resizable: false,
                height: 'auto',
                width: popWidth,
                minHeight: 200,
                minWidth: 400,
                maxHeight: popMaxHeight,
                maxWidth: popMaxWidth,
                modal: true,
                closeOnEscape: true,
                autoOpen: false,
                buttons: downloadTrackDataButtons
            });
            // jquery-ui draws its dialogs in a smaller font than the page and squashes
            // the two buttons it adds itself, so put both back to what the rest of the
            // page uses.  This has to happen before the first open, because the dialog
            // measures and centers itself on the size its contents have at that moment.
            let dialogFont = {"font-family": $("body").css("font-family"),
                              "font-size": $("body").css("font-size")};
            let dialogWrap = $(downloadDialog).closest(".ui-dialog");
            dialogWrap.css(dialogFont);
            dialogWrap.find(".ui-dialog-content").css(dialogFont);
            // jquery-ui pins the button pane to "height: 1em", so a button of normal
            // height hangs out of the bottom of the dialog.  Let the pane size itself,
            // its clearfix then takes care of the floated button set inside it
            dialogWrap.find(".ui-dialog-buttonpane").css(dialogFont).css("height", "auto");
            dialogWrap.find(".ui-dialog-buttonpane button").css(dialogFont)
                .css("padding", "3px 10px");
            // Somewhere to say that a download is being prepared. It goes in the button
            // pane rather than in the dialog body, because the body scrolls once the
            // track list is long and a message the user has to scroll to find is no
            // better than no message. The Download button gets an id so that it can be
            // disabled while the file is being built.
            dialogWrap.find(".ui-dialog-buttonpane button").first().attr("id", "downloadTracksGo");
            dialogWrap.find(".ui-dialog-buttonset").after(
                "<span id='downloadTracksStatus' style='display: none; padding-left: 10px'>" +
                "Preparing the file, this can take a while for a large region...</span>");
        }
        // the strand the browser is showing, which the Reverse button flips
        let strandStr = hgTracks.revCmplDisp ? "(- strand)" : "(+ strand)";
        htmlStr = "<p>Use this selection window to download track data for the current region:" +
            // the position is data, not prose, so it gets the monospace treatment and a
            // line of its own
            "<br><span style=\"font-family: 'Roboto Mono', 'Courier New', monospace; " +
            "font-weight: bold\">" + htmlEncode(genomePos.get()) + "&nbsp;&nbsp;" + strandStr +
            "</span><br>" +
            "Large regions may be slow to download.</p>";
        // the output format comes first: it decides which tracks can be downloaded at all
        htmlStr += "<div>";
        htmlStr += "<label style='padding-right: 10px' for='outputFormat'>Choose an output format</label>";
        htmlStr += "<select name='outputFormat' id='outputFormat'>";
        htmlStr += "<option selected value='json'>JSON</option>";
        htmlStr += "<option value='csv'>CSV</option>";
        htmlStr += "<option value='tsv'>TSV</option>";
        // the GenBank output is under hg.conf control for now
        let withGenbank = typeof showGenbankDownload !== 'undefined' && showGenbankDownload;
        if (withGenbank) {
            htmlStr += "<option value='gb'>GenBank</option>";
        }
        htmlStr += "</select>";
        // an option of the format, so it sits with it and disappears with it
        htmlStr += "<div id='downloadHeaderOpt'>";
        htmlStr += "<label style='padding-right: 10px' for='downloadTrackHeaders'>Include track column headers</label>";
        htmlStr += "<input type='checkbox' checked id='downloadTrackHeaders'></input>";
        htmlStr += "</div>";
        // its own block, so that it does not move up next to the format select when the
        // column header option above it is hidden
        htmlStr += "<div>";
        htmlStr += "<label style='padding-right: 10px' for='downloadFileName'>Enter an output file name</label>";
        // undecoratedTrack strips the hub_<id>_ that a hub assembly's name carries, the
        // hub id is this browser's cart detail and means nothing in a file name
        htmlStr += "<input type=text size=30 class='downloadFileName' id='downloadFileName'" +
            " value='" + htmlEncode(undecoratedTrack(getDb())) + ".tracks'></input>";
        htmlStr += "</div>";
        htmlStr += "</div>";
        htmlStr += "<div style='margin-top: 12px'>";
        _.each(hgTracks.trackDb, function(track, trackName) {
            showDisabledMsg = false;
            if (!trackName.includes("Squish") && trackName !== "ruler" && track.visibility > 0) {
                htmlStr += "<input type=checkbox class='downloadTrackName' id='" +
                    htmlEncode(trackName) + "'";
                // the first word of the type is all the output formats need. A hub writes
                // its own type strings and this one goes into an html attribute, so keep
                // it to the characters a type name can legitimately have
                htmlStr += " data-track-type='" +
                    (track.type || "").split(" ")[0].replace(/[^A-Za-z0-9]/g, "") + "'";
                if (trackName.startsWith("ct_") || trackName === "hgPcrResult" ||
                        trackName.startsWith("myVariants") || track.type === "mathWig" ||
                        !tdbIsLeaf(track)) {
                    showDisabledMsg = true;
                    // disabled whatever the output format is, so the format must not undo it
                    htmlStr += " data-always-disabled='1' disabled ";
                } else {
                    htmlStr += " checked ";
                }
                htmlStr +=  ">";
                htmlStr += "<label>" + htmlEncode(track.shortLabel) + "</label>";
                htmlStr += "</input>";
                if (showDisabledMsg) {
                    htmlStr += "&nbsp;<span id='" + htmlEncode(trackName) +
                        "Tooltip'><a href='#'>(?)</a></span>";
                }
                htmlStr += "<br>";
            }
        });
        htmlStr += "</div>";
        htmlStr  += "<div><button id='checkAllDownloadTracks'>Check All</button>" +
            "&nbsp;" +
            "<button id='uncheckAllDownloadTracks'>Clear All</button>" +
            "</div>";
        if (withGenbank) {
            htmlStr += "<div id='downloadGenbankNote' " +
                "style='display: none; margin-top: 12px; font-size: 90%'>The GenBank file also " +
                "contains the DNA sequence of the region, always on the forward strand, even " +
                "when the browser is showing the reverse complement. Tracks with numerical " +
                "data, e.g. bigWigs, have no GenBank equivalent and are greyed out." +
                "<br>" +
                "GenBank files can be read by all sequence editors, e.g. SnapGene, Benchling, " +
                "Geneious Prime, ApE, Vector NTI, CLC, Lasergene, MacVector, UGENE, Serial Cloner, " +
                "Clone Manager, BioEdit, Artemis and DNA Strider. You can " +
                "<a href='mailto:genome@soe.ucsc.edu'>contact us</a> if the file does not look " +
                "the way you expect in your software.</div>";
        }
        downloadDialog.innerHTML = htmlStr;
        if (withGenbank) {
            $("#outputFormat").on("change", function() {
                downloadCurrentTrackData.outputFormatChanged(this.value);
            });
            // start out consistent with the format the select opens on
            downloadCurrentTrackData.outputFormatChanged($("#outputFormat")[0].value);
        }
        $("#checkAllDownloadTracks").on("click", function() {
            $(".downloadTrackName").each(function(i, elem) {
                // a disabled box can still be checked from script, and :checked finds it
                // again when the download starts, so leave the greyed out tracks alone
                if (!elem.disabled) {
                    elem.checked = true;
                }
            });
        });
        $("#uncheckAllDownloadTracks").on("click", function() {
            $(".downloadTrackName").each(function(i, elem) {
                elem.checked = false;
            });
        });
        $(downloadDialog).dialog('open');
        $("[id$='Tooltip'").each(function(i, elem) {
            if (elem.id.startsWith("myVariants"))
                addMouseover(elem, "This track must be downloaded with the Table Browser, " +
                             "or from the download link in My Data > Manage My Annotations");
            else
                addMouseover(elem, "This track must be downloaded with the Table Browser");
        });
    }
};

  ///////////////
 //// READY ////
///////////////
$(document).ready(function()
{
    imageV2.moveTiming();

    // hg.conf will turn this on 2020-10 - Hiram
    if (window.mouseOverEnabled) { mouseOver.addListener(); }

    // custom tracks get little trash icons
    $("div.trackDeleteIcon").on("click", onTrackDelIconClick );

    // quickLift tracks get a little 'x' icon
    $("div.quickLiftDelIcon").on("click", onQuickLiftDelIconClick );

    // on Safari the back button doesn't call the ready function.  Reload the page if
    // the back button was pressed.
    $(window).on("pageshow", function(event) {
        if (event.originalEvent.persisted) {
                window.location.reload() ;
        }
    });

    // The page may be reached via browser history (back button)
    // If so, then this code should detect if the image has been changed via js/ajax
    // and will reload the image if necessary.
    // NOTE: this is needed for IE but other browsers can detect the dirty page much earlier
    if (!imageV2.backSupport) {
        if (imageV2.isDirtyPage()) {
            // mark as non dirty to avoid infinite loop in chrome.
            imageV2.markAsCleanPage();
            jQuery('body').css('cursor', 'wait');
            window.location = "../cgi-bin/hgTracks?hgsid=" + getHgsid();
            return false;
        }
    }

    initVars();
    imageV2.loadSuggestBox();
    if ($('#pdfLink').length === 1) {
        $('#pdfLink').on("click", function(i) {
            var thisForm = normed($('#TrackForm'));
            if (thisForm) {
                //alert("posting form:"+$(thisForm).attr('name'));
                updateOrMakeNamedVariable($(thisForm),'hgt.psOutput','on');
                return postTheForm($(thisForm).attr('name'),this.href);
            }
            return true;
        });
    }
    if ($('#dnaLink').length === 1) {
        // In a space the menu link names the synthetic sequence and no strand.  Point it at
        // the source position and the strand the image is drawn in, just before it can be
        // followed, so a middle-click or "open in new tab" gets the same page.  refs #37788
        $('#dnaLink').on("mouseenter focus mousedown", function() {
            if (hgTracks.inMultiRegionSpace) {
                var url = getDnaPageUrl();
                if (url)
                    $(this).attr('href', url);
            }
        });
    }

    if (imageV2.enabled) {

        // Make imgTbl allow drag reorder of imgTrack rows
        dragReorder.init();
        var imgTable = $(".tableWithDragAndDrop");
        if ($(imgTable).length > 0) {
            $(imgTable).tableDnD({
                onDragClass: "trDrag",
                dragHandle: "dragHandle",
                scrollAmount: 40,
                onDragStart: function(ev, table, row) {
                    mouse.saveOffset(ev);
                    $(document).on('mousemove',posting.blockTheMapOnMouseMove);

                    // Can drag a contiguous set of rows if dragging blue button
                    table.tableDnDConfig.dragObjects = [ row ]; // defaults to just the one
                    var btn = $( row ).find('p.btnBlue');  // btnBlue means cursor over left button
                    if (btn.length === 1) {
                        table.tableDnDConfig.dragObjects = dragReorder.getContiguousRowSet(row);
                        var compositeSet = dragReorder.getCompositeSet(row);
                        if (compositeSet && compositeSet.length > 0)
                            $( compositeSet ).find('p.btn').addClass('blueButtons');// blue persists
                    }
                },
                onDrop: function(table, row, dragStartIndex) {
                    var compositeSet = dragReorder.getCompositeSet(row);
                    if (compositeSet && compositeSet.length > 0)
                        $( compositeSet ).find('p.btn').removeClass('blueButtons');// blue persists
                     // NOTE: As of jquery 1.6, attr() can no longer be used to get/set values
                     // that are not explicitly attributes, instead prop() should be used instead.
                     // However this can cause problems in our legacy code because prop() returns
                     // undefined if the property was not set! rowIndex is a property set by
                     // tableDnd so we must use prop() to check for it's value, not attr()
                    let rowIndex = $(row).prop('rowIndex');
                    if (typeof rowIndex !== "undefined" && rowIndex !== dragStartIndex) {
                        // NOTE Even if dragging a contiguous set of rows,
                        // still only need to check the one under the cursor.
                        if (dragReorder.setOrder) {
                            dragReorder.setOrder(table);
                        }
                        dragReorder.zipButtons( table );
                    }
                    $(document).off('mousemove',posting.blockTheMapOnMouseMove);
                    // Timeout necessary incase the onDrop over map item. onDrop takes precedence.
                    setTimeout(posting.allowMapClicks,100);
                }
            });
        }

        // Drag scroll init
        if (hgTracks.imgBoxPortal) {
            // Turn on drag scrolling.
            $("div.scroller").panImages();
        }

        // Retrieve tracks via AJAX that may take too long to draw initialliy (i.e. a remote bigWig)
        var retrievables = $('#imgTbl').find("tr.mustRetrieve");
        if ($(retrievables).length > 0) {
            $(retrievables).each( function (i) {
                var trackName = $(this).attr('id').substring(3);
                imageV2.requestImgUpdate(trackName,"","");
            });
        }
        imageV2.loadRemoteTracks();

        if (typeof clinicalTour !== 'undefined') {
            if (typeof startClinicalOnLoad !== 'undefined' && startClinicalOnLoad){
                clinicalTour.start();
            }
        }
        // show a tutorial page if this is a new user
        if (typeof basicTour !== 'undefined') {
            if (typeof startTutorialOnLoad !== 'undefined' && startTutorialOnLoad) {
                basicTour.start();
            }
            let lsKey = "hgTracks_hideTutorial";
            let isUserLoggedIn = (typeof userLoggedIn !== 'undefined' && userLoggedIn === true);
            let tutMsgKey = "hgTracks_tutMsgCount";
            let hideTutorial = null, tmp = null, tutMsgCount = 0;
            // A browser that blocks site storage throws here. The message could
            // then not be counted or turned off, so it is not shown.
            try {
                hideTutorial = localStorage.getItem(lsKey);
                tmp = localStorage.getItem(tutMsgKey);
            } catch (e) {
                hideTutorial = "1";
            }
            if (tmp !== null) {tutMsgCount = parseInt(tmp);}
            // if the user is not logged in and they have not already gone through the
            // tutorial
            if (!isUserLoggedIn && !hideTutorial && tutMsgCount < 5) {
                let msg = "New to the Genome Browser? See our short (2-3 minute) guided tutorial. " +
                    "All tutorials can be found in the top blue bar menu under <b>Help</b> > <b>Interactive Tutorial</b>.<br>" +
                    "<button id='showTutorialLink' href=\"#showTutorial\">Start tutorial</button>";
                notifBoxSetup("hgTracks", "hideTutorial", msg, true);
                notifBoxShow("hgTracks", "hideTutorial");
                localStorage.setItem("hgTracks_tutMsgCount", ++tutMsgCount);
                $("#showTutorialLink").on("click", function() {
                    $("#hgTracks_hideTutorialnotifyHideForever").trigger("click");
                    basicTour.start();
                });
            }
        }
        // allow the user to bring the tutorials popup via a new help menu button
        let tutorialLinks = document.createElement("li");
        tutorialLinks.id = "hgTracksHelpTutorialLinks";
        tutorialLinks.innerHTML = "<a id='hgTracksHelpTutorialLinks' href='#showTutorialPopup'>" +
            "Interactive Tutorials</a>";
        $("#help > ul")[0].appendChild(tutorialLinks);
        $("#hgTracksHelpTutorialLinks").on("click", function () {
            // Check to see if the tutorial popup has been generated already
            let tutorialPopupExists = document.getElementById ("tutorialContainer");
            if (!tutorialPopupExists) {
                // Create the tutorial popup if it doesn't exist
                createTutorialPopup();
            } else {
                //otherwise use jquery-ui to open the popup
                $("#tutorialContainer").dialog("open");
            }
        });
        
        // Any highlighted region must be shown and warnBox must play nice with it.
        imageV2.drawHighlights();
        // When warnBox is dismissed, any image highlight needs to be redrawn.
        $('#warnOK').on("click", function (e) { imageV2.drawHighlights();});
        // Also extend the function that shows the warn box so that it too redraws the highlight.
        showWarnBox = (function (oldShowWarnBox) {
            function newShowWarnBox() {
                oldShowWarnBox.apply();
                imageV2.drawHighlights();
            }
            return newShowWarnBox;
        })(showWarnBox);
        // redraw highlights if the notification box is closed
        $("[id$=notifyHide],[id$=notifyHideForever]").on("click", function(e) {
            imageV2.drawHighlights();
        });
        notifBoxShow = (function(oldNotifBoxShow) {
            function newNotifBoxShow() {
                oldNotifBoxShow.apply(null, arguments);
                imageV2.drawHighlights();
            }
            return newNotifBoxShow;
        })(notifBoxShow);
    }

    // Drag select in chromIdeogram
    if ($('img#chrom').length === 1) {
        if ($('area.cytoBand').length >= 1) {
            $('img#chrom').chromDrag();
        }
    }

    // Track search uses tabs
    trackSearch.init();

    // Drag select initialize
    if (imageV2.enabled) {   // moved from window.load().
        dragSelect.load(true);

        if ($('#hgTrackUiDialog'))
            $('#hgTrackUiDialog').hide();

        // Don't load contextMenu if jquery.contextmenu.js hasn't been loaded
        if (jQuery.fn.contextMenu) {
            rightClick.load(imageV2.imgTbl);
        }
        rightClick.initPinnedTrack();
    }

    // jquery.history.js Back-button support
    if (imageV2.enabled && imageV2.backSupport) {
        imageV2.setupHistory();
    }

    // ensure clicks into hgTrackUi save the cart state
    $("td a").each( function (tda) {
        if (this.href && this.href.indexOf("hgTrackUi") !== -1) {
            this.onclick = posting.saveSettings;
        }
    });


    // add a 'link' to download the current track data
    newListEl = document.createElement("li");
    newLink = document.createElement("a");
    newLink.setAttribute("id", "hgTracksDownload");
    newLink.setAttribute("name", "downloadTracks");
    newLink.textContent = "Download Current Track Data";
    newLink.href = "#";
    newListEl.appendChild(newLink);
    let opt = document.querySelector("#downloads > ul");
    if (opt) {
        opt.appendChild(newListEl);
        $("#hgTracksDownload").on("click", downloadCurrentTrackData.showDownloadUi);
    }

    if (typeof doMyVariants !== 'undefined' && doMyVariants) {
        myVariants.init();
        document.getElementById("myVariantsButton").addEventListener("click", (e) => {
            e.preventDefault();
            e.stopPropagation();
            myVariants.showDialog();
        });
        // Add a "My Annotations" item to the My Data menu. It opens a second
        // menu with two choices: add a new annotation, or manage the existing
        // annotation tracks. A visitor who is not logged in gets the create
        // dialog, which asks them to log in.
        let myDataList = document.querySelector("#myData > ul");
        if (myDataList) {
            newListEl = document.createElement("li");
            newListEl.setAttribute("id", "myAnnotationsMenuItem");
            // nice_menu.css draws the triangle and places the submenu.
            newListEl.className = "submenuParent";
            newLink = document.createElement("a");
            newLink.setAttribute("id", "myAnnotationsMenuLink");
            newLink.setAttribute("title", "Add or manage your My Annotations tracks");
            newLink.setAttribute("aria-expanded", "false");
            newLink.textContent = "My Annotations";
            newLink.href = "#";
            newListEl.appendChild(newLink);

            let subList = document.createElement("ul");
            subList.style.display = "none";
            subList.style.visibility = "hidden";
            newListEl.appendChild(subList);

            let addItem = document.createElement("li");
            let addLink = document.createElement("a");
            addLink.setAttribute("id", "myAnnotationsAddLink");
            addLink.setAttribute("title", "Add a new annotation");
            addLink.textContent = "Add New Annotation";
            addLink.href = "#";
            addLink.addEventListener("click", (e) => {
                e.preventDefault();
                e.stopPropagation();
                myVariants.showDialog();
            });
            addItem.appendChild(addLink);
            subList.appendChild(addItem);

            let manageItem = document.createElement("li");
            manageItem.className = "last";
            let manageLink = document.createElement("a");
            manageLink.setAttribute("id", "myAnnotationsManageLink");
            manageLink.setAttribute("title", "Manage your My Annotations tracks");
            manageLink.textContent = "Manage My Annotations";
            manageLink.href = "#";
            manageLink.addEventListener("click", (e) => {
                e.preventDefault();
                e.stopPropagation();
                if (userIsLoggedIn)
                    myVariants.showManager();
                else
                    myVariants.showDialog();
            });
            manageItem.appendChild(manageLink);
            subList.appendChild(manageItem);

            // The nav bar's superfish setup has already run, and its keyboard
            // layer only wires li.menuparent > button, so this item drives its
            // own submenu. Hover or focus opens it, a click toggles it, and
            // Escape closes it, which is how the rest of the bar behaves.
            let subTimer = null;
            // Set while focus is being moved by this code, so the focus handler
            // does not reopen what Escape or a click just closed.
            let suppressSubFocus = false;
            let showSubList = function(show) {
                clearTimeout(subTimer);
                newListEl.classList.toggle("over", show);
                newLink.setAttribute("aria-expanded", show ? "true" : "false");
                subList.style.display = show ? "block" : "none";
                subList.style.visibility = show ? "visible" : "hidden";
            };
            // The same wait superfish gives its own items, so a diagonal trip
            // from the item down into the submenu does not lose it, and a Tab
            // into the submenu's own links lands before it closes.
            let hideSubListSoon = function() {
                clearTimeout(subTimer);
                let sfOptions = $.fn.superfish.op;
                let delay = (sfOptions && sfOptions.delay) ? sfOptions.delay : 800;
                subTimer = setTimeout(function() {
                    if (!newListEl.contains(document.activeElement))
                        showSubList(false);
                }, delay);
            };
            newListEl.addEventListener("mouseenter", function() { showSubList(true); });
            newListEl.addEventListener("mouseleave", hideSubListSoon);
            newListEl.addEventListener("focusout", hideSubListSoon);
            newLink.addEventListener("focus", function() {
                if (suppressSubFocus) {
                    suppressSubFocus = false;
                    return;
                }
                showSubList(true);
            });
            // A click follows its own focus, so tell the handler above to sit
            // this one out and let the toggle decide.
            newLink.addEventListener("mousedown", function() {
                suppressSubFocus = true;
            });
            newLink.addEventListener("click", (e) => {
                e.preventDefault();
                e.stopPropagation();
                showSubList(!newListEl.classList.contains("over"));
            });
            newListEl.addEventListener("keydown", (e) => {
                if (e.key === "Escape") {
                    e.stopPropagation();
                    suppressSubFocus = true;
                    showSubList(false);
                    newLink.focus();
                }
            });

            // Place it right after Custom Tracks; fall back to the top of the menu.
            let customTracksItem = document.getElementById("customTracksMenuLink");
            if (customTracksItem && customTracksItem.parentNode.parentNode === myDataList)
                myDataList.insertBefore(newListEl, customTracksItem.parentNode.nextSibling);
            else
                myDataList.insertBefore(newListEl, myDataList.firstElementChild);
        }
        // Arriving from the hgTrackUi page of a user with no annotations yet.
        if (typeof myVariantsOpenDialog !== 'undefined' && myVariantsOpenDialog) {
            myVariants.showDialog();
        }
        // A search that loaded this page.
        let searchNote = document.getElementById("myVarSearchNote");
        if (searchNote && searchNote.dataset.term) {
            myVariants.showSearchNote(searchNote.dataset.term);
        }
        // Arriving from the hgTrackUi page of a track with nothing on this assembly.
        if (typeof myVariantsOpenManager !== 'undefined' && myVariantsOpenManager &&
                userIsLoggedIn) {
            myVariants.showManager();
        }
    }

    convertTitleTagsToMouseovers();

    // Heatmap tracks with heatmap.mouseOver: the cell mouseovers are drawn from numbers by
    // hgc.heatmapTable.js, loaded on the first hover over such a cell (its link has hmRow).
    // A capture listener, so it also sees the areas of tracks redrawn by ajax.
    document.addEventListener("mouseenter", function(ev) {
        let area = ev.target;
        if (!area || area.tagName !== "AREA" || !hgTracks.heatmapMouseOver)
            return;
        let href = area.getAttribute("href");
        if (!href || href.indexOf("hmRow=") < 0)
            return;
        if (typeof window.heatmapCellMouseOver === "function") {
            window.heatmapCellMouseOver(area);
            return;
        }
        // the module sets window.heatmapCellMouseOver when it has loaded; the cell hovered
        // while it loads gets its mouseover then, the next cells call it directly
        if (document.getElementById("heatmapTableModule"))
            return;
        let script = document.createElement("script");
        script.id = "heatmapTableModule";
        script.type = "module";
        script.src = hgTracks.heatmapMouseOverModule || "../js/hgc.heatmapTable.js";
        script.addEventListener("load", function() {
            if (typeof window.heatmapCellMouseOver === "function")
                window.heatmapCellMouseOver(area);
        });
        document.head.appendChild(script);
    }, true);

    if (typeof pngTimingSampleRate !== 'undefined' && pngTimingSampleRate > 0) {
        reportPngTiming(pngTimingSampleRate);
    }

});

// hold the beacon image in a variable that outlives reportPngTiming.  An
// Image with no reference to it can be collected before the request goes out.
var pngTimingBeacon;

function reportPngTiming(sampleRate) {
    /* Report how long the track image took to reach this reader, on one page
     * load in sampleRate.  The browser keeps a timing record for every image it
     * loads, holding the bytes it took off the wire and the time it waited.  We
     * cannot get that from our own logs: apache stops timing once the kernel has
     * the bytes.  Bytes divided by time gives the reader's throughput, which is
     * what decides whether a lower png compression level helps them or hurts
     * them.  The two numbers ride on the query string of a 43 byte image, so the
     * apache log line is the whole record and no process has to start. */
    if (Math.random() * sampleRate >= 1)
        return;
    if (!window.performance || !window.performance.getEntriesByType)
        return;

    var sendTiming = function () {
        var entries = window.performance.getEntriesByType("resource");
        for (var i = 0; i < entries.length; i++) {
            var entry = entries[i];
            // the track image is ../trash/hgt/hgt_<host>_<user>_<hex>.png.  The
            // guidelines and the side label images are named differently.
            if (entry.name.indexOf("/hgt/hgt_") < 0)
                continue;
            if (entry.name.indexOf(".png") < 0)
                continue;
            var bytes = entry.transferSize;
            var download = entry.responseEnd - entry.responseStart;
            // no bytes means the browser never took the image off the wire, or
            // it does not report the size.  Either way there is nothing to time.
            if (!bytes)
                return;
            // a download of zero is a real delivery that finished inside one
            // clock tick, not a missing measurement.  Firefox rounds resource
            // timing to a millisecond, so a small image on a fast link lands
            // there.  Report it and let the reader of the log fall back to d.
            // Dropping it would leave only the slow connections in the sample.
            // duration covers the whole fetch, download only the bytes arriving
            pngTimingBeacon = new Image();
            pngTimingBeacon.src = "../images/DOT.gif?hgtPng=1" +
                "&ts=" + Math.round(bytes) +
                "&d=" + Math.round(entry.duration) +
                "&x=" + Math.round(download);
            return;
        }
    };

    // the timing record only exists once the image has finished loading
    if (document.readyState === "complete")
        sendTiming();
    else
        window.addEventListener("load", sendTiming);
}

function hgtWarnTiming(maxSeconds) {
    /* show a dialog box if the page load time was slower than x seconds. Has buttons to hide or never show this again. */
    var loadTime = window.performance.timing.domContentLoadedEventStart-window.performance.timing.navigationStart; /// in msecs
    var loadSeconds = loadTime/1000;
    if (loadSeconds < maxSeconds)
        return;

    var skipNotification = null;
    try { skipNotification = localStorage.getItem("hgTracks.hideSpeedNotification"); }
    catch (e) { skipNotification = "1"; }  // storage blocked: the note could not be turned off
    dumpCart(loadSeconds, skipNotification);
        
    if (skipNotification)
        return;

    msg = "This page took "+loadSeconds+" seconds to load, more than "+maxSeconds+" seconds. We strive to keep "+
        "the UCSC Genome Browser quick and responsive. See our "+
        "<b><a href='../FAQ/FAQtracks.html#speed' target='_blank'>display speed FAQ</a></b> for "+
        "common causes and solutions to slow performance. If this problem continues, you can create a  "+
        "session link via <b>My Data</b> &gt; <b>My Sessions</b> and send the link to <b>genome-www@soe.ucsc.edu</b>.";
    notifBoxSetup("hgTracks", "hideSpeedNotification", msg);
    notifBoxShow("hgTracks", "hideSpeedNotification");
}

//////////////////////////
// Attempt to support panning by dragging IGV track.  The dragging works, but its not clear to do on drag end.

document.addEventListener('DOMContentLoaded', function () {
    if (typeof igv !== 'undefined') {

        // TODO -- probably should use genomePos.get() and set() here, but I (JTR) don't fully understand that
        // object and calling set() seems to have side effects.  So this variable is a placeholder.

        const pos = {};

        igv.ucscTrackpan = (newPosition) => {

            const positionOffset = (newPosition - hgTracks.imgBoxPortalStart);
            const pixelOffset = Math.round(positionOffset / hgTracks.imgBoxBasesPerPixel);
            const newX = -(pixelOffset + hgTracks.imgBoxLeftLabel);
            var nowPos = newX.toString() + "px";
            $(".panImg").css({'left': nowPos});
            $('.tdData').css({'backgroundPosition': nowPos});

            pos.chrom = hgTracks.chromName;
            pos.start = Math.round(newPosition + 1);
            pos.end = pos.start + (hgTracks.winEnd - hgTracks.winStart);  // Dragging will not change the bp width

            $('#positionDisplay').text(pos.chrom + ":" + commify(pos.start) + "-" + commify(pos.end));
        };

        igv.ucscTrackpanEnd = () => {
            if (imageV2.inPlaceUpdate) {
                imageV2.navigateInPlace("db=" + getDb() + "&position=" +
                    encodeURIComponent(pos.chrom + ":" + pos.start + "-" + pos.end),
                    null, false);
            } else {
                document.TrackHeaderForm.submit();
            }
        };
    }
});

//////////////////////////
// Restore Previous Session dialog: the copies of the cart made just before a session or settings
// load replaced it, opened from the note after a load or from My Data > Restore Previous Session

var sessionLoadDialog = {

    formatTimestamp: function(timestamp) {
        // Format Unix timestamp to readable date/time
        var date = new Date(timestamp * 1000);
        var now = new Date();
        var diffMs = now - date;
        var diffDays = Math.max(0, Math.floor(diffMs / (1000 * 60 * 60 * 24)));

        if (diffDays === 0) {
            // Today - show time
            return "Today at " + date.toLocaleTimeString([], {hour: '2-digit', minute:'2-digit'});
        } else if (diffDays === 1) {
            return "Yesterday";
        } else if (diffDays < 7) {
            return diffDays + " days ago";
        } else {
            return date.toLocaleDateString();
        }
    },

    replacedBy: function(s) {
        // What replaced the copy: a session, or settings from a file or URL
        return s.prevViewOf ? 'Session <b>' + htmlEncode(s.prevViewOf) + '</b>'
                            : 'Settings from a file or URL';
    },

    openUrl: function(s) {
        // The copy opens in a new hgsid, so it stays on the list as it is
        return '../cgi-bin/hgTracks?hgS_openCopy=' + encodeURIComponent(s.hgsid);
    },

    buildSessionList: function(sessions) {
        // Build HTML for the list of saved copies, newest first.  Styles are in HGStyle.css.
        if (sessions.length === 0) {
            return '<p>There are no copies yet in this web browser. The Genome Browser keeps a ' +
                    'copy of your tracks and settings before you open a session or load settings ' +
                    'from a file or URL. If you think there should be copies here, check your ' +
                    'other web browsers or <a href="../contacts.html" target="_blank">contact ' +
                    'us</a>.</p>';
        }
        var html = '<p>When you open a saved session, all current tracks and settings are ' +
                'replaced, but the Genome Browser keeps copies that you can restore here. ' +
                'These are your most recent copies in this web browser from the last 7 days. Click Open to ' +
                'restore one in a new tab.</p>';
        var sorted = sessions.slice().sort(function(a, b) {
            return b.timestamp - a.timestamp;
        });
        html += '<table class="recentViewsTable"><thead><tr>' +
                '<th title="The session or settings file that replaced these tracks and settings">' +
                'Replaced by</th>' +
                '<th title="When the copy was made">Date</th>' +
                '<th title="Genome assembly of the copy">Assembly</th>' +
                '<th title="Gene and position shown in the copy">Position</th>' +
                '<th></th></tr></thead><tbody>';

        for (var i = 0; i < sorted.length; i++) {
            var s = sorted[i];
            html += '<tr>';
            html += '<td>' + this.replacedBy(s) + '</td>';
            html += '<td class="nowrap">' + this.formatTimestamp(s.timestamp) + '</td>';
            html += '<td>' + htmlEncode(s.db || '(unknown)') + '</td>';
            html += '<td class="nowrap">' + (s.locus ? '<b>' + htmlEncode(s.locus) + '</b> ' : '') +
                    htmlEncode(s.position || '(unknown)') + '</td>';
            html += '<td><button type="button" class="recentViewOpen" data-url="' +
                    this.openUrl(s) + '" title="Open these tracks and settings in a new tab">' +
                    'Open</button></td>';
            html += '</tr>';
        }

        html += '</tbody></table>';
        return html;
    },

    show: function() {
        if (typeof recentSessions === 'undefined' || $('#sessionLoadDialog').length) {
            return;
        }
        var $dialog = $('<div id="sessionLoadDialog"></div>');
        $dialog.html(this.buildSessionList(recentSessions));
        // not larger than the window, or it is cut off in a small window
        var dialogWidth = function() {
            return Math.min(900, $(window).width() - 20);
        };
        var dialogHeight = function() {
            // the message that there are no copies needs no room for a list
            if (recentSessions.length === 0) {
                return 'auto';
            }
            return Math.min(550, $(window).height() - 20);
        };
        var onResize = function() {
            $dialog.dialog('option', 'width', dialogWidth());
            $dialog.dialog('option', 'height', dialogHeight());
            $dialog.dialog('option', 'position', {my: 'center', at: 'center', of: window});
        };
        $(window).on('resize', onResize);
        $dialog.dialog({
            title: 'Restore Previous Session',
            width: dialogWidth(),
            height: dialogHeight(),
            modal: false,
            resizable: false,
            buttons: {
                'Close': function() {
                    $(this).dialog('close');
                }
            },
            close: function() {
                $(window).off('resize', onResize);
                $(this).dialog('destroy').remove();
            }
        });
    },

    showFromMenu: function() {
        // My Data > Restore Previous Session on this page: get the list from hgSession and open
        // the dialog, instead of reloading the whole page
        $.getJSON('../cgi-bin/hgSession', {hgS_recentViewsJson: 1, hgsid: getHgsid()},
            function(list) {
                window.recentSessions = list;
                $('#sessionLoadDialog').dialog('close');
                sessionLoadDialog.show();
            })
            .fail(function() {
                warn("The list of previous sessions could not be loaded. Please try again later.");
            });
    },

    openNewest: function() {
        // Open the copy made just before this load: the server lists the newest first
        if (typeof recentSessions === 'undefined' || recentSessions.length === 0) {
            return;
        }
        window.open(this.openUrl(recentSessions[0]), '_blank');
    }
};

// The link in the note after a session load.  The note is added after page load.
$(document).on('click', '#recentViewsLink', function(ev) {
    ev.preventDefault();
    sessionLoadDialog.show();
});

// My Data > Restore Previous Session.  On other pages it is a plain link to hgTracks.
$(document).on('click', '#recentViewsMenuLink', function(ev) {
    ev.preventDefault();
    sessionLoadDialog.showFromMenu();
});

// The Open buttons in the dialog
$(document).on('click', '#sessionLoadDialog .recentViewOpen', function(ev) {
    ev.preventDefault();
    window.open($(this).attr('data-url'), '_blank');
});

// The "Open previous session" button in the same note
$(document).on('click', '#openPrevSessionBtn', function(ev) {
    ev.preventDefault();
    sessionLoadDialog.openNewest();
});

