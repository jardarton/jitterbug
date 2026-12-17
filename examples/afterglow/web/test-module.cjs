// The page's own module under Node (the ctests afterglow_web_module and
// afterglow_web_module_4t; the flake's afterglow-web builds):
//   node test-module.cjs afterglow.js SRC_DIR expected.txt STEP START [THREADS]
// SRC_DIR is examples/afterglow.
// 1. Every module function worker.js and renderer.js call (engine._*, m._*)
//    exists, and so do the memory worker.js reads the frames from
//    (wasmMemory) and the HEAPU8 view.
// 2. Frames START, START + STEP, ... of each run of expected.txt (1x, 3x and
//    Guided), drawn through those functions with the flags the page uses,
//    hash as expected.txt says: by the module's afterglow_hash, and by
//    hash.js (the page's own FNV-1a) over the bytes in the module's memory.
// 3. worker.js itself (web/worker-sandbox.cjs) on a module of its own, from
//    cold as the page starts it: the first request is a Draw IDs frame of
//    the lens at 3x (frame 900, Enhanced, flags 87), whose ID plane grows
//    the module's memory; then frames of 1x and Guided, which hash as
//    expected.txt says, and a request the module refuses, whose error
//    carries its serial.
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

// expected.txt, every frame of every run (web/reference.cjs).
let expected;
try {
  expected = require(path.resolve(src, "web/reference.cjs")).load(expectedPath).runs;
} catch (e) {
  console.log("FAIL " + e.message);
  process.exit(1);
}
// The runs as the page draws them: render(frame, flags, scale), and the
// scale of the frame it returns.
const runs = [["1x", 3, 1, 1], ["3x", 23, 3, 3], ["Guided", 131, 1, 3]];

const options = threads ? { jbPoolSize: 3 * (threads - 1) } : {};
const factory = require(path.resolve(modulePath));

// 3. worker.js from cold, first, on its own instance.
async function coldWorker() {
  const start = require(path.resolve(src, "web/worker-sandbox.cjs"));
  const source = fs.readFileSync(path.join(src, "worker.js"), "utf8");
  const made = opts => factory({ ...opts, ...options }).then(m => {
    if (threads) m._afterglow_set_threads(threads);
    return m;
  });
  const renderer = await start(source, made, threads || undefined);
  if (renderer.ready.threads !== (threads || 1)) fail("worker.js ready with threads " + renderer.ready.threads);
  let r = await renderer.ask({ serial: 7, frame: 900, mode: 1, flags: 87 });
  if (r.error || r.serial !== 7 || r.low !== false || !r.high || r.high.size !== 3 ||
      r.high.data.length !== 960 * 720 || new Set(r.high.data).size < 100)
    fail("worker.js cold, Draw IDs at 3x, frame 900: " + (r.error || "a wrong reply"));
  else console.log("worker.js cold, Draw IDs at 3x, frame 900: " + new Set(r.high.data).size + " colours");
  // The ID picture is not the ordinary picture: the same frame without IDs
  // shares almost none of its pixels.
  const ids = r.high && r.high.data;
  r = await renderer.ask({ serial: 10, frame: 900, mode: 1, flags: 87 & ~64 });
  if (ids && !r.error && r.high) {
    const plain = new Uint32Array(r.high.data.buffer || r.high.data);
    let same = 0;
    for (let i = 0; i < ids.length; i++) if (ids[i] === plain[i]) same++;
    if (same > ids.length / 20) fail("worker.js Draw IDs at 3x, frame 900: " + same + " pixels as without IDs");
    else console.log("worker.js Draw IDs at 3x, frame 900: " + same + " pixels as without IDs");
  } else if (ids) fail("worker.js frame 900 without IDs: " + (r.error || "a wrong reply"));
  for (const [mode, flags, run, frame] of [[0, 3, "1x", 655], [3, 131, "Guided", 900], [3, 131, "Guided", 1940]]) {
    r = await renderer.ask({ serial: 8, frame, mode, flags });
    if (r.error || r.low.digest !== expected[run][frame]) fail("worker.js " + run + " frame " + frame + ": " +
      (r.error || r.low.digest + ", want " + expected[run][frame]));
    else console.log("worker.js " + run + " frame " + frame + ": matches");
  }
  r = await renderer.ask({ serial: 9, frame: 2220, mode: 0, flags: 3 });
  if (!r.error || r.serial !== 9) fail("worker.js frame 2220: no error with serial 9 " + JSON.stringify(r));
  else console.log("worker.js frame 2220: " + r.error + " (serial " + r.serial + ")");
}

coldWorker().catch(e => fail("worker.js: " + (e.stack || e))).then(() => factory(options)).then(m => {
  const called = [...new Set([...worker.matchAll(/\b(?:engine|m)\.(_\w+)/g)].map(x => x[1]))];
  if (called.length === 0) fail("worker.js calls no engine._* function");
  for (const name of called) {
    if (typeof m[name] !== "function") fail("the module has no function " + name);
    else console.log("module function " + name + ": present");
  }
  if (!(m.HEAPU8 instanceof Uint8Array)) fail("the module has no HEAPU8");
  if (!(m.wasmMemory instanceof WebAssembly.Memory)) fail("the module has no wasmMemory");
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
      const want = expected[name][frame];
      if (own === want && js === want) ok++;
      else fail(name + " frame " + frame + ": afterglow_hash " + own + ", hash.js " + js + ", want " + want);
    }
    console.log(name + ": " + ok + " of " + n + " frames match (from " + start + ", every " + step +
      (threads ? ", " + threads + " threads a context" : "") + ")");
  }
  m._afterglow_shutdown();
  process.exit(failures ? 1 : 0);
}, e => { console.log("FAIL the module did not load: " + e); process.exit(1); });
