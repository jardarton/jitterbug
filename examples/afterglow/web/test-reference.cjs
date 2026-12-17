// web/reference.cjs against expected.txt and broken copies of it (the
// ctest afterglow_reference):
//   node test-reference.cjs expected.txt
// expected.txt itself, with CRLF line ends, and with its rows shuffled
// within each run read the same, in canonical order; a run's header
// renamed, a frame repeated, one left out, one past the reel's end, a
// hash that is not 16 lowercase hex digits, a row before any header and
// a run repeated are each refused.
"use strict";
const fs = require("fs");
const path = require("path");
const reference = require(path.join(__dirname, "reference.cjs"));

const file = process.argv[2];
if (!file) {
  console.error("usage: node test-reference.cjs expected.txt");
  process.exit(2);
}
let failures = 0;
const report = (ok, msg) => { console.log((ok ? "ok   " : "FAIL ") + msg); if (!ok) failures++; };

// Normalised to LF, so that the copies made below are what they say on a
// checkout with CRLF line ends too.
const text = fs.readFileSync(file, "utf8").replace(/\r\n/g, "\n");
const ref = reference.load(file);
report(ref.table.length === 3 * reference.FRAMES && ref.table.every(h => /^[0-9a-f]{16}$/.test(h)),
  "expected.txt: " + ref.table.length + " hashes");
// The canonical table is the file's own rows in order (expected.txt is
// written in that order).
const rows = text.split("\n").filter(l => /^[0-9]/.test(l)).map(l => l.split(" ")[1]);
report(JSON.stringify(rows) === JSON.stringify(ref.table), "the table is expected.txt's rows in order");

const same = (name, copy) => {
  let got;
  try { got = reference.parse(copy, name).table; } catch (e) { return report(false, name + ": " + e.message); }
  report(JSON.stringify(got) === JSON.stringify(ref.table), name + ": reads the same");
};
same("CRLF", text.replace(/\n/g, "\r\n"));
// Each run's rows reversed: the frames by number, not by line.
const lines = text.split("\n");
const shuffled = [];
let block = [];
for (const line of lines) {
  if (/^[0-9]/.test(line)) block.push(line);
  else { shuffled.push(...block.reverse(), line); block = []; }
}
shuffled.push(...block.reverse());
same("rows reversed within each run", shuffled.join("\n"));

const refused = (name, copy) => {
  try {
    reference.parse(copy, name);
    report(false, name + ": accepted");
  } catch (e) {
    report(true, name + ": refused (" + e.message + ")");
  }
};
const firstRow = lines.findIndex(l => /^[0-9]/.test(l));
const edit = (i, f) => lines.map((l, j) => (j === i ? f(l) : l)).join("\n");
refused("a run renamed", text.replace("# 3x ", "# 4x "));
refused("a frame repeated", edit(firstRow + 1, l => "000" + l.slice(3)));
refused("a frame left out", lines.filter((_, j) => j !== firstRow + 5).join("\n"));
refused("a frame past the end", edit(firstRow, l => "2220" + l.slice(3)));
refused("a hash in capitals", edit(firstRow, l => l.toUpperCase()));
refused("a short hash", edit(firstRow, l => l.slice(0, -1)));
refused("a row before any header", lines.slice(1).join("\n"));
refused("a run twice", text + lines.slice(0, firstRow + reference.FRAMES).join("\n"));

console.log(failures ? failures + " failures" : "afterglow_reference: all passed");
process.exit(failures ? 1 : 0);
