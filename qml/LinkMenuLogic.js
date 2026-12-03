.pragma library

// What a link copies: the target. Empty for entries that are not links.
function target(link) {
    if (!link || link === "spoiler:toggle" || link.indexOf("copycode:") === 0)
        return ""
    if (link.indexOf("mention:") === 0)
        return link.substring(8)
    return link
}

function isEmail(link) {
    return /^mailto:/i.test(link)
}

// The address of a mailto: link, without its query (?subject=...).
function emailAddress(link) {
    return link.replace(/^mailto:/i, "").split("?")[0]
}

function isMatrixToWeb(link) {
    return link.indexOf("matrix.to/#/") !== -1 && /^https?:/i.test(link)
}

// The visible text of the link at (x, y) in `edit`, found by walking outwards
// while the character under each position still belongs to the same link.
function textAt(edit, x, y) {
    var link = edit.linkAt(x, y)
    if (!link)
        return ""
    function inLink(pos) {
        var r = edit.positionToRectangle(pos)
        return edit.linkAt(r.x + 1, r.y + r.height / 2) === link
    }
    var pos = edit.positionAt(x, y)
    var len = edit.length
    var start = pos
    while (start > 0 && inLink(start - 1))
        --start
    var end = pos
    while (end < len && inLink(end))
        ++end
    return edit.getText(start, end).trim()
}
