// hgc.heatmapTable.js - ES6 module that draws heatmap tables from numbers, for bigBed
// `style heatmap` tracks with the trackDb setting heatmap.mouseOver.  No HTML is stored in
// the bigBed: the item holds numbers, trackDb holds what is the same for every item, and
// this module builds the tables.  It is used in two places:
//
//   hgTracks: the mouseover of a heatmap cell, a small table of the sub rows (e.g. tissues)
//     of the hovered row.  heatmap.c puts the item fields named in exportFields into
//     hgTracks.heatmapMouseOver[track].items["name:start"] and adds hmRow/hmCol to the hgc
//     link of each cell; hgTracks.js calls heatmapCellMouseOver(area) on mouseenter.
//   hgc: the details page, the full table of all rows and their sub rows, via
//     detailsScript.heatmapTable.<subValues field> {"exportFields":[...], "title":...};
//     hgc adds the heatmap.mouseOver setting to bedDetails.
//
// heatmap.mouseOver is JSON:
//   exportFields   item fields the mouseover needs (the ones below)
//   subValues      field with the sub row values: row-major sub row x column, empty = n/a
//   colNames       field with the column names (comma-separated), else "column N"
//   subLabels      label of each sub row
//   subRow         index of the heatmap row each sub row belongs to
//   subN           optional, number of samples of each sub row, printed as "(n)"
//   rowNote        optional, one text per heatmap row added to its summary (e.g. "3 studies")
//   subName        optional, what a sub row is, singular and plural (default ["sub row","sub rows"])
//   scoreTransform "log2p1": _scoreArray holds log2(v+1), values are shown as v
//   unit, rowHeader, note: text for the tables
// The colors come from the item's _colorBounds and _colorValues, as in the track image.
//
// Tables are built as DOM nodes with textContent, so no value from the data is parsed as
// HTML.  hgc puts the table inside table.bedExtraTbl, whose descendant rules (HGStyle.css)
// also hit our cells, so every cell sets its own style.

const CELL_BASE = "border:none;font-weight:normal;vertical-align:middle;padding:0 6px;width:auto";
const HEAD = "background-color:transparent;color:inherit;" +
             "border-top:1px solid #000;border-bottom:1px solid #000;white-space:nowrap";
const ROW_TOP = "border-top:1px solid #999";

///////////////////////////////////////////////////////////////////////////////
// data model

function splitList(str) {
    // comma-separated names; a trailing comma does not add a name
    if (str === undefined || str === null)
        return [];
    let list = String(str).split(",");
    if (list.length > 0 && list[list.length - 1] === "")
        list.pop();
    return list;
}

function numberList(str, expected) {
    // comma-separated numbers, empty = null (n/a).  An empty last value is a missing value,
    // not a trailing comma, unless the list then has one value more than expected.
    if (str === undefined || str === null || str === "")
        return [];
    let list = String(str).split(",").map((x) => (x.trim() === "" || isNaN(Number(x)) ? null : Number(x)));
    if (expected !== undefined && list.length === expected + 1 && list[list.length - 1] === null)
        list.pop();
    return list;
}

export function heatmapModel(config, fields) {
    // Combine the trackDb config and the item fields into
    // {cols, rows:[{label, value[], note, subs:[{label, n, values[]}]}], scale, toScore, unit}
    // Returns null when the data do not fit together.
    let colNames = splitList(fields[config.colNames]);
    let rowLabels = splitList(fields._labels);
    let nRows = rowLabels.length;
    let nCols = splitList(fields[config.colNames]).length;
    let scores = numberList(fields._scoreArray, nRows * nCols);
    if (nCols === 0 && nRows > 0)   // no column names: take the count from the scores
        nCols = Math.round(scores.length / nRows);
    if (nRows === 0 || nCols === 0 || nRows * nCols !== scores.length)
        return null;
    let cols = [];
    for (let c = 0; c < nCols; c++)
        cols.push(colNames[c] || ("column " + (c + 1)));

    let log2p1 = config.scoreTransform === "log2p1";
    let fromScore = log2p1 ? (s) => Math.pow(2, s) - 1 : (s) => s;
    let toScore = log2p1 ? (v) => Math.log2(v + 1) : (v) => v;
    let rowNote = Array.isArray(config.rowNote) ? config.rowNote : [];
    let rows = rowLabels.map((label, r) => ({
        label: label,
        values: scores.slice(r * nCols, (r + 1) * nCols).map((s) => (s === null ? null : fromScore(s))),
        note: rowNote[r] || "",
        subs: [],
    }));

    let subLabels = Array.isArray(config.subLabels) ? config.subLabels : [];
    let subRow = Array.isArray(config.subRow) ? config.subRow : [];
    let subN = Array.isArray(config.subN) ? config.subN : [];
    let subValues = numberList(fields[config.subValues], subLabels.length * nCols);
    if (subValues.length === subLabels.length * nCols) {
        subLabels.forEach((label, i) => {
            let row = rows[subRow[i]];
            if (row)
                row.subs.push({label: label, n: subN[i],
                               values: subValues.slice(i * nCols, (i + 1) * nCols)});
        });
    }
    return {cols: cols, rows: rows, toScore: toScore,
            scale: parseScale(fields._colorBounds, fields._colorValues),
            unit: config.unit || "", rowHeader: config.rowHeader || "", note: config.note || "",
            subName: (Array.isArray(config.subName) && config.subName.length === 2) ?
                     config.subName : ["sub row", "sub rows"]};
}

function rowSampleCount(row) {
    // sum of the sub row sample counts, or null if any is missing
    let n = 0;
    for (let sub of row.subs) {
        if (typeof sub.n !== "number")
            return null;
        n += sub.n;
    }
    return row.subs.length > 0 ? n : null;
}

function rowSummary(model, row) {
    // "28 tissues; 1160 samples; 12 studies" (no sub row count for a single sub row)
    let parts = [];
    if (row.subs.length > 1)
        parts.push(row.subs.length + " " + model.subName[1]);
    let n = rowSampleCount(row);
    if (n !== null)
        parts.push(n + (n === 1 ? " sample" : " samples"));
    if (row.note)
        parts.push(row.note);
    return parts.join("; ");
}

///////////////////////////////////////////////////////////////////////////////
// colors and formatting

function parseScale(boundsStr, colorsStr) {
    let bounds = splitList(boundsStr).map(Number);
    let rgb = splitList(colorsStr).map(hexToRgb);
    if (bounds.length < 2 || bounds.length !== rgb.length ||
        bounds.some(isNaN) || rgb.some((c) => c === null))
        return null;
    return {bounds: bounds, rgb: rgb};
}

function hexToRgb(hex) {
    let m = /^#?([0-9a-f]{2})([0-9a-f]{2})([0-9a-f]{2})$/i.exec(hex.trim());
    return m ? [parseInt(m[1], 16), parseInt(m[2], 16), parseInt(m[3], 16)] : null;
}

function colorOf(score, scale) {
    // linear interpolation between the two neighbouring bounds, clamped at both ends,
    // as heatmap.c does for the track image
    let b = scale.bounds, c = scale.rgb;
    if (score <= b[0])
        return rgbString(c[0]);
    for (let i = 1; i < b.length; i++) {
        if (score <= b[i]) {
            let f = (score - b[i - 1]) / (b[i] - b[i - 1]);
            return rgbString(c[i - 1].map((x, k) => Math.round(x + f * (c[i][k] - x))));
        }
    }
    return rgbString(c[c.length - 1]);
}

function rgbString(c) {
    return "rgb(" + c.join(",") + ")";
}

function formatValue(v) {
    // 3 significant digits (the precision of the data; row values come back from log2
    // scores), but at least one decimal below 10 so low values do not all print as 0
    return v >= 10 ? String(Number(v.toPrecision(3))) : v.toFixed(1);
}

///////////////////////////////////////////////////////////////////////////////
// DOM building

function cell(tag, text, style) {
    let el = document.createElement(tag);
    if (text !== null)
        el.textContent = text;
    el.setAttribute("style", CELL_BASE + ";" + style);
    return el;
}

function valueCells(tr, values, model, style, title) {
    // a colored cell and the number for each column
    values.forEach((v, c) => {
        if (typeof v !== "number") {
            tr.appendChild(cell("td", null, style));
            tr.appendChild(cell("td", "n/a", style));
            return;
        }
        let swatch = cell("td", null, style + ";width:3em;min-width:3em");
        if (model.scale)
            swatch.style.backgroundColor = colorOf(model.toScore(v), model.scale);
        if (title)
            swatch.title = model.cols[c] + ", " + title + ": " + v;
        tr.appendChild(swatch);
        tr.appendChild(cell("td", formatValue(v), style + ";text-align:right"));
    });
}

function headRow(model, firstHeader, underlineCol) {
    let head = document.createElement("tr");
    head.appendChild(cell("th", firstHeader, HEAD + ";text-align:left"));
    model.cols.forEach((col, c) => {
        let th = cell("th", col, HEAD + (c === underlineCol ? ";text-decoration:underline" : ""));
        th.colSpan = 2;
        head.appendChild(th);
    });
    return head;
}

function newTable(extraStyle) {
    let table = document.createElement("table");
    table.setAttribute("style", "border-collapse:collapse;border:none;width:auto;table-layout:auto" +
                       (extraStyle ? ";" + extraStyle : ""));
    return table;
}

export function buildFullTable(model) {
    // every row (bold, with its summary value) followed by its sub rows if it has more than one
    let table = newTable();
    table.appendChild(headRow(model, model.rowHeader, -1));
    for (let row of model.rows) {
        if (row.subs.length === 0)
            continue;   // e.g. no samples of this status
        let tr = document.createElement("tr");
        let labelCell = cell("td", null, ROW_TOP + ";white-space:nowrap");
        let b = document.createElement("b");
        b.textContent = row.label;
        labelCell.appendChild(b);
        let n = rowSampleCount(row);
        if (n !== null)
            labelCell.appendChild(document.createTextNode(" (" + n + ")"));
        tr.appendChild(labelCell);
        valueCells(tr, row.values, model, ROW_TOP, row.label);
        table.appendChild(tr);
        if (row.subs.length < 2)
            continue;
        for (let sub of row.subs) {
            let str = document.createElement("tr");
            let text = sub.label + (typeof sub.n === "number" ? " (" + sub.n + ")" : "");
            str.appendChild(cell("td", text, "white-space:nowrap;padding-left:1.5em"));
            valueCells(str, sub.values, model, "", sub.label);
            table.appendChild(str);
        }
    }
    return table;
}

export function buildCellTip(model, r, c) {
    // mouseover of cell (row r, column c): the value with its row summary, then the sub rows
    // of that row for all columns, the hovered column underlined
    let row = model.rows[r];
    let box = document.createElement("div");
    if (!row)
        return box;
    let col = model.cols[c] || "";
    let v = row.values[c];
    let line1 = document.createElement("div");
    line1.textContent = col;
    let line2 = document.createElement("div");
    let summary = rowSummary(model, row);
    if (row.subs.length === 0)
        line2.textContent = row.label + ": " + (row.note || "no data");
    else
        line2.textContent = row.label + ": " +
            (typeof v === "number" ? formatValue(v) + (model.unit ? " " + model.unit : "") : "n/a") +
            (summary ? " (" + summary + ")" : "");
    box.appendChild(line1);
    box.appendChild(line2);
    if (row.subs.length < 2)
        return box;   // a single sub row repeats the row (e.g. milk in the EV track)
    let table = newTable("font-size:90%;margin-top:2px");
    table.appendChild(headRow(model, model.subName[0] + (row.subs.some((s) => typeof s.n === "number") ?
                                                          " (samples)" : ""), c));
    for (let sub of row.subs) {
        let tr = document.createElement("tr");
        let text = sub.label + (typeof sub.n === "number" ? " (" + sub.n + ")" : "");
        tr.appendChild(cell("td", text, "white-space:nowrap;padding:0 4px 0 0"));
        valueCells(tr, sub.values, model, "padding:0 4px", null);
        table.appendChild(tr);
    }
    box.appendChild(table);
    return box;
}

function parseConfig(str) {
    if (!str)
        return null;
    try {
        let cfg = JSON.parse(str);
        return (cfg && typeof cfg === "object") ? cfg : null;
    } catch (e) {
        return null;
    }
}

///////////////////////////////////////////////////////////////////////////////
// hgc: details page

export function heatmapTable(bedDetails) {
    if (!bedDetails || !bedDetails.scripts || !bedDetails.scripts.heatmapTable)
        return;
    let config = parseConfig(bedDetails.heatmapMouseOver);
    for (let entry of bedDetails.scripts.heatmapTable) {
        let fieldRow = document.getElementById("bfld_" + entry.field);
        if (!fieldRow || !fieldRow.cells[1])
            continue;
        if (fieldRow.cells[0])
            fieldRow.cells[0].textContent = entry.title || "Heatmap";
        let valCell = fieldRow.cells[1];
        valCell.textContent = "";
        if (!config)
            continue;
        let fields = Object.assign({}, entry.fieldValues || {});
        fields[entry.field] = entry.value;
        if (!config.subValues)
            config.subValues = entry.field;
        let model = heatmapModel(config, fields);
        if (!model) {
            valCell.textContent = "Cannot read heatmap data";
            continue;
        }
        valCell.appendChild(buildFullTable(model));
        if (model.note) {
            let note = document.createElement("div");
            note.textContent = model.note;
            valCell.appendChild(note);
        }
    }
}

///////////////////////////////////////////////////////////////////////////////
// hgTracks: cell mouseovers

let modelCache = {};   // "track|item" -> model, cleared when hgTracks is replaced

function cellFromArea(area) {
    // track, item key, row and column from the hgc link of a heatmap cell
    let href = area.getAttribute("href");
    if (!href || href.indexOf("hmRow=") < 0)
        return null;
    let params = new URLSearchParams(href.substring(href.indexOf("?") + 1));
    let row = parseInt(params.get("hmRow")), col = parseInt(params.get("hmCol"));
    if (isNaN(row) || isNaN(col))
        return null;
    return {track: params.get("g"), key: params.get("i") + ":" + params.get("o"), row: row, col: col};
}

function modelFor(hm, track, key) {
    // hm is hgTracks.heatmapMouseOver; a new hgTracks object (ajax redraw) means new data
    if (modelCache._hm !== hm)
        modelCache = {_hm: hm};
    let cacheKey = track + "|" + key;
    if (!(cacheKey in modelCache)) {
        let t = hm[track];
        let config = t ? parseConfig(t.config) : null;
        let fields = (t && t.items) ? t.items[key] : null;
        modelCache[cacheKey] = (config && fields) ? heatmapModel(config, fields) : null;
    }
    return modelCache[cacheKey];
}

export function heatmapCellMouseOver(area) {
    // Called by hgTracks.js when the mouse enters a heatmap cell (an area whose hgc link has
    // hmRow), within the delay before the tooltip code of utils.js reads mouseoverText.
    let hm = (typeof hgTracks !== "undefined") ? hgTracks.heatmapMouseOver : null;
    if (!hm)
        return;
    let c = cellFromArea(area);
    if (!c)
        return;
    let model = modelFor(hm, c.track, c.key);
    if (!model)
        return;   // keep the plain title
    area.setAttribute("mouseoverText", buildCellTip(model, c.row, c.col).outerHTML);
}

// hgTracks.js loads this file as a module script on the first hover over a heatmap cell and
// calls it from there
window.heatmapCellMouseOver = heatmapCellMouseOver;
