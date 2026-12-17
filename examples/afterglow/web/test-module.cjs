// The page's own module under Node (the ctests afterglow_web_module and
// afterglow_web_module_4t; the flake's afterglow-web builds):
//   node test-module.cjs afterglow.js SRC_DIR expected.txt STEP START [THREADS]
// SRC_DIR is examples/afterglow.
// 1. Every module function worker.js and renderer.js call (engine._*, m._*)
//    exists, and so does the HEAPU8 view worker.js reads the frames through.
// 2. Frames START, START + STEP, ... of each run of expected.txt (1x, 3x and
//    Guided), drawn through those functions with the flags the page uses,
//    hash as expected.txt says: by the module's afterglow_hash, and by
//    hash.js (the page's own FNV-1a) over the bytes in the module's memory.
// With THREADS (the threaded module, afterglow-threads.js) the module is
// made with the Workers for each of the player's three contexts to draw on
// that many threads (jbPoolSize, afterglow_set_threads), as renderer.js
// makes it.
"use strict";
const fs = require("fs");
const path = require("path");

const [modulePath, src, expectedPath, stepArg, startArg, threadsArg] = process.argv.slice(2);
const step = Number(stepArg), start = Number(startArg);
const threads = threadsArg === undefined ? 0 : Number(threadsArg);
if (!Number.isInteger(step) || step < 1 || !Number.isInteger(start) || start < 0 || start >= 2220 ||
    !(threadsArg === undefined || Number.isInteger(threads) && threads >= 1)) {
  console.error("usage: node test-module.cjs afterglow.js SRC_DIR expected.txt STEP START [THREADS]");
  process.exit(2);
}
const hash = require(path.resolve(src, "hash.js"));
// The renderer worker's code: worker.js, and renderer.js, which sets the threads.
const worker = ["worker.js", "web/renderer.js"].map(f => fs.readFileSync(path.join(src, f), "utf8")).join("\n");
let failures = 0;
const fail = msg => { console.log("FAIL " + msg); failures++; };

// expected.txt: runs under "# NAME ..." headers, "FRAME HASH" lines.
const expected = {};
let run = null;
for (const line of fs.readFileSync(expectedPath, "utf8").split("\n")) {
  const head = /^# (\S+) /.exec(line);
  if (head) expected[run = head[1]] = new Map();
  else if (/^[0-9]+ [0-9a-f]{16}$/.test(line)) expected[run].set(Number(line.split(" ")[0]), line.split(" ")[1]);
}
// The runs as the page draws them: render(frame, flags, scale), and the
// scale of the frame it returns.
const runs = [["1x", 3, 1, 1], ["3x", 23, 3, 3], ["Guided", 131, 1, 3]];
for (const [name] of runs)
  if (!expected[name] || expected[name].size !== 2220) {
    console.log("FAIL " + expectedPath + ": no run " + name + " of 2220 frames");
    process.exit(1);
  }

const options = threads ? { jbPoolSize: 3 * (threads - 1) } : {};
require(path.resolve(modulePath))(options).then(m => {
  const called = [...new Set([...worker.matchAll(/\b(?:engine|m)\.(_\w+)/g)].map(x => x[1]))];
  if (called.length === 0) fail("worker.js calls no engine._* function");
  for (const name of called) {
    if (typeof m[name] !== "function") fail("the module has no function " + name);
    else console.log("module function " + name + ": present");
  }
  if (!(m.HEAPU8 instanceof Uint8Array)) fail("the module has no HEAPU8");
  if (failures) process.exit(1);
  if (threads) m._afterglow_set_threads(threads);
  m._afterglow_prepare();
  for (const [name, flags, scale, output] of runs) {
    let ok = 0, n = 0;
    for (let frame = start; frame < 2220; frame += step, n++) {
      const ptr = m._render(frame, flags, scale);
      if (!ptr) { fail(name + " frame " + frame + ": not drawn"); continue; }
      const own = BigInt.asUintN(64, m._afterglow_hash(ptr, output)).toString(16).padStart(16, "0");
      const js = hash(m.HEAPU8.subarray(ptr, ptr + 320 * 240 * 4 * output * output));
      const want = expected[name].get(frame);
      if (own === want && js === want) ok++;
      else fail(name + " frame " + frame + ": afterglow_hash " + own + ", hash.js " + js + ", want " + want);
    }
    console.log(name + ": " + ok + " of " + n + " frames match (from " + start + ", every " + step +
      (threads ? ", " + threads + " threads a context" : "") + ")");
  }
  m._afterglow_shutdown();
  process.exit(failures ? 1 : 0);
}, e => { console.log("FAIL the module did not load: " + e); process.exit(1); });
