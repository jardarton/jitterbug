// The served page as the build leaves it (the ctest afterglow_page, on
// CMake's afterglow-page output; the flake's afterglow-web package is that
// directory and the threaded module):
//   node test-page.cjs WEB_DIR SRC_DIR
// 1. Every file the page loads is in WEB_DIR beside index.html: the
//    scripts index.html names, its renderer worker (renderer.js), what
//    renderer.js imports (worker.js and afterglow.js; afterglow-threads.js
//    is optional, as renderer.js takes one thread without it) and the
//    .wasm each module loads.
// 2. WEB_DIR's own worker.js and afterglow.js, under Node as the renderer
//    worker runs them (web/worker-sandbox.cjs), draw frames of each run
//    that hash as expected.txt says.
"use strict";
const fs = require("fs");
const path = require("path");

const [web, src] = process.argv.slice(2);
if (!src) {
  console.error("usage: node test-page.cjs WEB_DIR SRC_DIR");
  process.exit(2);
}
let failures = 0;
const report = (ok, msg) => { console.log((ok ? "ok   " : "FAIL ") + msg); if (!ok) failures++; };
const read = name => fs.readFileSync(path.join(web, name), "utf8");
const has = name => fs.existsSync(path.join(web, name));

const page = read("index.html");
const scripts = [...page.matchAll(/<script[^>]*\bsrc="([^"]+)"/g)].map(m => m[1]);
const workers = [...page.matchAll(/'([\w-]+\.js)\?'/g)].map(m => m[1]);
report(workers.includes("renderer.js"), "index.html starts renderer.js");
for (const name of [...scripts, ...workers]) report(has(name), "index.html's " + name + " is beside it");
const imports = [...new Set([...read("renderer.js").matchAll(/importScripts\('([^']+)'\)/g)].map(m => m[1]))];
for (const name of ["worker.js", "afterglow.js", "afterglow-threads.js"])
  report(imports.includes(name), "renderer.js imports " + name);
for (const name of imports) {
  if (name === "afterglow-threads.js" && !has(name)) {
    console.log("     " + name + " is not here: renderer.js takes one thread");
    continue;
  }
  report(has(name), "renderer.js's " + name + " is beside it");
  if (!has(name)) continue;
  const wasm = /["']([\w-]+\.wasm)["']/.exec(read(name));
  if (wasm) report(has(wasm[1]), name + "'s " + wasm[1] + " is beside it");
}
report(has("afterglow-offline.html"), "afterglow-offline.html is here");

const expected = require(path.resolve(src, "web/reference.cjs")).load(path.join(src, "expected.txt")).runs;
const start = require(path.resolve(src, "web/worker-sandbox.cjs"));
(async () => {
  if (!has("afterglow.js")) return;
  const renderer = await start(read("worker.js"), require(path.resolve(web, "afterglow.js")));
  for (const [mode, flags, run, frame] of [[0, 3, "1x", 97], [1, 23, "3x", 876], [3, 131, "Guided", 1940]]) {
    const r = await renderer.ask({ serial: 1, frame, mode, flags });
    const digest = r.error || (mode === 1 ? r.high : r.low).digest;
    report(digest === expected[run][frame], "WEB_DIR's worker.js and afterglow.js: " + run + " frame " + frame +
      " " + digest);
  }
})().catch(e => report(false, String(e.stack || e))).finally(() => {
  console.log(failures ? failures + " failures" : "afterglow_page: all passed");
  process.exit(failures ? 1 : 0);
});
