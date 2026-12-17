// expected.txt read strictly, for every JavaScript that needs the reference
// (web/assemble.cjs, web/test-module.cjs, web/check-browser.cjs,
// check-player.cjs): runs under "# NAME ..." headers (1x, 3x and Guided,
// each once), "FRAME HASH" lines under them (FRAME 0 to 2219, each once a
// run, HASH 16 lowercase hex digits), blank lines ignored, CRLF or LF.
// Anything else, and any run or frame missing, throws an Error naming the
// file and line. (main_headless.c's load_reference is more lenient: it
// checks only the frames it renders.)
//
//   const reference = require("./web/reference.cjs");
//   const ref = reference.load("expected.txt");
//   ref.runs.Guided[655]   // the Guided run's hash of frame 655
//   ref.table              // all 6660 hashes in canonical order: 1x frames
//                          // 0 to 2219, then 3x, then Guided (the order
//                          // the page's table and the checks index)
"use strict";
const fs = require("fs");

const RUNS = ["1x", "3x", "Guided"];
const FRAMES = 2220;

function parse(text, name = "expected.txt") {
  const runs = {};
  let run = null;
  const lines = text.replace(/\r\n/g, "\n").split("\n");
  if (lines[lines.length - 1] === "") lines.pop();
  lines.forEach((line, i) => {
    const where = name + ":" + (i + 1) + ": ";
    if (line === "") return;
    if (line[0] === "#") {
      const head = /^# (\S+) /.exec(line);
      if (!head || !RUNS.includes(head[1])) throw new Error(where + "not a run's header: " + line);
      if (runs[head[1]]) throw new Error(where + "the run " + head[1] + " again");
      run = head[1];
      runs[run] = new Array(FRAMES).fill(null);
      return;
    }
    const row = /^([0-9]+) ([0-9a-f]{16})$/.exec(line);
    if (!row || run === null) throw new Error(where + "not FRAME HASH under a run's header: " + line);
    const frame = Number(row[1]);
    if (frame >= FRAMES) throw new Error(where + "frame " + frame + ": the reel ends at " + (FRAMES - 1));
    if (runs[run][frame] !== null) throw new Error(where + run + " frame " + frame + " again");
    runs[run][frame] = row[2];
  });
  for (const r of RUNS) {
    if (!runs[r]) throw new Error(name + ": no run " + r);
    const missing = runs[r].indexOf(null);
    if (missing >= 0) throw new Error(name + ": no " + r + " frame " + missing);
  }
  return { runs, table: RUNS.flatMap(r => runs[r]) };
}

const load = file => parse(fs.readFileSync(file, "utf8"), file);

module.exports = { RUNS, FRAMES, parse, load };
