// One fold for every "type a few letters, find it" text surface in QML, so
// the quick switcher and Settings search agree with the C++ textfold used by
// the room list and the switcher model: NFD, drop the combining marks (not
// only the Latin range, which misses Arabic harakat and Indic vowel signs),
// case-fold, and collapse punctuation to spaces for token matching. Applied
// to the query AND the candidate. Matching only; never rewrite display text.
.pragma library

function foldForSearch(text) {
    var t = String(text || "").toLowerCase()
    if (typeof t.normalize === "function")
        t = t.normalize("NFD").replace(
            /[\u0300-\u036f\u0591-\u05bd\u05bf\u05c1-\u05c2\u05c4-\u05c5\u05c7\u0610-\u061a\u064b-\u065f\u0670\u06d6-\u06dc\u06df-\u06e4\u06e7-\u06e8\u06ea-\u06ed\u0900-\u0903\u093a-\u093c\u093e-\u094d\u0951-\u0957\u0962-\u0963\u0981-\u0983\u09bc\u09be-\u09c4\u09c7-\u09c8\u09cb-\u09cc\u09cd\u09d7]/g,
            "")
    return t.replace(
        /[\s.,:;!?&|\/\\()\[\]{}<>"'`´“”„‟‘’‚‹›«»…·•\-–—_+=*#@~^%$]+/g,
        " ").trim()
}
