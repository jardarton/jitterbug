// The served page and the single file in headless Chromium: the flake's
// checks.browser-afterglow (nix build -L .#checks.x86_64-linux.browser-afterglow).
// By hand, from the repository:
//
//   nix build .#afterglow-web
//   nix shell nixpkgs#chromium nixpkgs#nodejs -c \
//     node examples/afterglow/web/check-browser.cjs result examples/afterglow
//
//   node check-browser.cjs WEB_DIR SRC_DIR [CHROMIUM] [--measure]
//
// WEB_DIR is the package (index.html, renderer.js, both modules, the
// service worker, afterglow-offline.html); SRC_DIR is examples/afterglow,
// for check-player.cjs and expected.txt. It serves WEB_DIR on 127.0.0.1
// with and without the headers of cross-origin isolation, each on a port
// of its own, and checks, over the DevTools protocol, which module the
// renderer worker takes (renderer.js: self.afterglowThreads):
//   1. served isolated (COOP and COEP), ?threads=4: the threaded module on
//      four threads, the worker isolated, the first frame's hash the
//      native one;
//   2. served without the headers on 127.0.0.1 (a secure context), ?threads=2:
//      one load single-threaded, one reload under coi-serviceworker.js,
//      then threaded, and no more reloads;
//   3. the same as fallback.test (mapped to 127.0.0.1, not a secure
//      context: no service worker): single-threaded, one load;
//   4. isolated, but the threaded module cannot start: without its .wasm,
//      without afterglow-threads.js itself (importScripts throws in
//      renderer.js, as on a page built by CMake alone), or without the
//      script of the pthreads' Workers (renderer.js asked for by the
//      renderer worker itself: the factory then never settles, and
//      renderer.js's 15 s deadline takes over): single-threaded, frames
//      still matching.
// Each time the page's footer says which it took (#backend: "threads: N"
// or "single-threaded").
// Then check-player.cjs, the player's own test (every switch, mode,
// chapter, hint, the audio and the phone layout, 60 canvas readbacks
// against expected.txt), on the page served isolated (threaded), on the
// page as fallback.test (single-threaded) and on afterglow-offline.html
// from file://.
// With --measure (not in the flake check), the threaded renderer's frame
// times in the worker, every 10th frame of the 1x, Guided and Enhanced 3x
// runs, at the threads the page takes by default and single-threaded.
// The exit status is 1 on any failure; every step has a deadline.
"use strict";
const fs = require("fs");
const os = require("os");
const path = require("path");
const http = require("http");
const { spawn } = require("child_process");

const args = process.argv.slice(2).filter(a => a !== "--measure");
const measure = process.argv.includes("--measure");
const [dir, src, chromium = "chromium"] = args;
if (!src) {
  console.error("usage: node check-browser.cjs WEB_DIR SRC_DIR [CHROMIUM] [--measure]");
  process.exit(2);
}
const sleep = ms => new Promise(r => setTimeout(r, ms));
let failures = 0;
const report = (ok, msg) => { console.log((ok ? "ok   " : "FAIL ") + msg); if (!ok) failures++; };
// Every frame of the 1x run, then 3x, then Guided (web/reference.cjs).
const expected = require(path.resolve(src, "web/reference.cjs")).load(path.join(src, "expected.txt")).table;

const work = fs.mkdtempSync(path.join(os.tmpdir(), "afterglow-check-"));
// Chromium as the checks run it: no sandbox of its own (the build's
// sandbox has no user namespaces), no GPU, fallback.test on loopback.
const wrapper = path.join(work, "chromium");
fs.writeFileSync(wrapper, `#!/bin/sh\nexec ${JSON.stringify(chromium)} --no-sandbox --disable-gpu --log-level=3 ` +
  `--host-resolver-rules="MAP fallback.test 127.0.0.1" "$@"\n`, { mode: 0o755 });
// check-player.cjs reads the cues the page embeds from its output directory.
const page = fs.readFileSync(path.join(dir, "index.html"), "utf8");
const cues = /<script id="cues" type="application\/json">\n([^]*?)<\/script>/.exec(page);
if (!cues) throw new Error("index.html has no cues");
fs.writeFileSync(path.join(work, "cues.json"), cues[1]);

// The servers: isolated, plain, and isolated without part of the threaded module.
const types = { ".html": "text/html", ".js": "text/javascript", ".wasm": "application/wasm" };
const servers = [];
const serve = async kind => {
  const isolate = kind !== "plain";
  const server = http.createServer((req, res) => {
    const name = new URL(req.url, "http://x").pathname.slice(1) || "index.html";
    const dest = req.headers["sec-fetch-dest"];
    try {
      if (name.includes("..") || kind === "no-wasm" && name === "afterglow-threads.wasm" ||
          kind === "no-js" && name === "afterglow-threads.js" ||
          kind === "no-worker" && name === "renderer.js" && dest === "worker" &&
          /renderer\.js/.test(req.headers.referer || ""))
        throw new Error("left out");
      const body = fs.readFileSync(path.join(dir, name));
      const headers = { "content-type": types[path.extname(name)] || "application/octet-stream" };
      if (isolate) {
        headers["cross-origin-opener-policy"] = "same-origin";
        headers["cross-origin-embedder-policy"] = "require-corp";
      }
      res.writeHead(200, headers);
      res.end(body);
    } catch {
      res.writeHead(404).end();
    }
  });
  servers.push(server);
  await new Promise(r => server.listen(0, "127.0.0.1", r));
  return `http://127.0.0.1:${server.address().port}/`;
};

// DevTools over a pipe, as check-player.cjs; one page, and its workers
// attached as they start (the renderer's session is the newest one whose
// script is renderer.js).
let browser, buffer = "", serial = 0, pageSession, rendererSession;
const pending = new Map();
function send(method, params = {}, sessionId = pageSession) {
  return new Promise((resolve, reject) => {
    const id = ++serial;
    const timer = setTimeout(() => { pending.delete(id); reject(Error("timeout at " + method)); }, 60000);
    pending.set(id, { resolve, reject, timer });
    browser.stdio[3].write(JSON.stringify({ id, sessionId, method, params }) + "\0");
  });
}
async function js(expression, sessionId = pageSession) {
  const r = await send("Runtime.evaluate", { expression, returnByValue: true, awaitPromise: true }, sessionId);
  if (r.exceptionDetails) throw Error(r.exceptionDetails.exception?.description || expression);
  return r.result.value;
}
const soon = async (expression, sessionId) => { try { return await js(expression, sessionId); } catch { return undefined; } };
async function until(what, test, ms = 30000) {
  for (const end = Date.now() + ms; Date.now() < end; await sleep(100)) {
    const v = await test();
    if (v) return v;
  }
  report(false, what + ": not in " + ms / 1000 + " s");
  return undefined;
}

// Which module the renderer runs, once its first frame shows.
async function state() {
  const shown = await until("the first frame", () => soon("el('digest').textContent.length === 16"), 60000);
  const renderer = await until("the renderer worker", async () => rendererSession &&
    await soon("typeof engine === 'object' && engine !== undefined", rendererSession), 30000);
  if (!shown || !renderer) return {};
  const page = JSON.parse(await js(`JSON.stringify({isolated: self.crossOriginIsolated,
    loads: Number(sessionStorage.getItem("check-loads")), frame, mode,
    digest: el('digest').textContent, backend: el('backend').textContent})`));
  const worker = JSON.parse(await js(`JSON.stringify({threads: self.afterglowThreads,
    isolated: self.crossOriginIsolated})`, rendererSession));
  page.matches = page.digest === expected[(page.mode === 3 ? 2 : page.mode === 1 ? 1 : 0) * 2220 + page.frame] &&
    page.backend === (worker.threads > 1 ? "threads: " + worker.threads : "single-threaded");
  return { page, worker };
}
async function load(url) {
  rendererSession = undefined;
  await soon(`sessionStorage.clear()`);
  await send("Page.navigate", { url });
  await sleep(500);
}

// The renderer's frame times, in the worker, with playback paused.
async function times(label) {
  await js("play(false)");
  await sleep(300);
  const rows = JSON.parse(await js(`(() => {
    const out = [];
    for (const [name, flags, scale] of [['1x', 3, 1], ['Guided', 131, 1], ['Enhanced 3x', 23, 3]]) {
      const ms = [];
      for (let f = 0; f < 2220; f += 10) {
        const t = performance.now();
        if (!engine._render(f, flags, scale)) throw Error('not drawn ' + f);
        ms.push(performance.now() - t);
      }
      ms.sort((a, b) => a - b);
      out.push([name, ms.reduce((a, b) => a + b) / ms.length, ms[Math.floor(ms.length / 2)],
        ms[Math.floor(ms.length * .95)], ms[ms.length - 1]]);
    }
    return JSON.stringify(out);
  })()`, rendererSession));
  for (const [name, mean, median, p95, peak] of rows)
    console.log(`time ${label.padEnd(22)} ${name.padEnd(12)} mean ${mean.toFixed(1)} ms, median ` +
      `${median.toFixed(1)}, 95th ${p95.toFixed(1)}, peak ${peak.toFixed(1)} (222 frames)`);
}

// check-player.cjs as a child (asynchronously: the servers are this
// process's). It plays in real time (the next frame within a while, the
// audio within 40 ms of the picture), which a machine busy with other
// builds can miss: it may fail twice, said here, and pass the third time.
const TRIES = 3;
function playerOnce(url) {
  return new Promise(resolve => {
    const child = spawn(process.execPath, [path.join(src, "check-player.cjs")], {
      stdio: "inherit", env: { ...process.env, CHROMIUM: wrapper, AFTERGLOW_PAGE: url, AFTERGLOW_OUT: work },
    });
    const timer = setTimeout(() => child.kill("SIGKILL"), 10 * 60 * 1000);
    child.on("exit", (status, signal) => {
      clearTimeout(timer);
      resolve(status === 0 ? "" : `status ${status} ${signal || ""}`);
    });
  });
}
async function player(url, name) {
  for (let tries = 1; ; ++tries) {
    console.log(`check-player.cjs (${name}): ${url}`);
    const failed = await playerOnce(url);
    if (failed && tries < TRIES) {
      console.log(`try ${tries} of ${TRIES} failed (${failed.trim()}): again`);
      continue;
    }
    report(!failed, `check-player.cjs (${name})` + (failed ? `: ${failed}` : ""));
    return;
  }
}

async function main() {
  const isolated = await serve("isolated"), plain = await serve("plain");
  const noWasm = await serve("no-wasm"), noJs = await serve("no-js"), noWorker = await serve("no-worker");
  const fallback = plain.replace("127.0.0.1", "fallback.test");

  browser = spawn(wrapper, ["--headless", "--remote-debugging-pipe", "--no-first-run",
    "--no-default-browser-check", "--disable-background-networking",
    "--user-data-dir=" + path.join(work, "profile"), "about:blank"],
    { stdio: ["ignore", "ignore", "inherit", "pipe", "pipe"] });
  browser.stdio[4].setEncoding("utf8");
  browser.stdio[4].on("data", chunk => {
    const packets = (buffer + chunk).split("\0");
    buffer = packets.pop();
    for (const packet of packets) {
      const { id, result, error, method, params, sessionId } = JSON.parse(packet);
      if (method === "Target.attachedToTarget" && params.targetInfo.type === "worker" &&
          /renderer\.js/.test(params.targetInfo.url))
        rendererSession = params.sessionId;
      if (method === "Target.attachedToTarget" && params.targetInfo.type === "worker")
        send("Runtime.enable", {}, params.sessionId).catch(() => {});
      // The workers' warnings and errors (renderer.js says why it took one thread).
      if (method === "Runtime.consoleAPICalled" && sessionId !== pageSession &&
          (params.type === "warning" || params.type === "error"))
        console.log("worker " + params.type + ": " + params.args.map(a => a.description || a.value).join(" "));
      if (method === "Runtime.exceptionThrown" && sessionId === pageSession)
        report(false, "page exception: " + params.exceptionDetails.text);
      if (!pending.has(id)) continue;
      const { resolve, reject, timer } = pending.get(id);
      clearTimeout(timer);
      pending.delete(id);
      if (error) reject(Error(error.message));
      else resolve(result);
    }
  });
  const { targetId } = await send("Target.createTarget", { url: "about:blank" }, undefined);
  ({ sessionId: pageSession } = await send("Target.attachToTarget", { targetId, flatten: true }, undefined));
  await send("Page.enable");
  await send("Runtime.enable");
  await send("Target.setAutoAttach", { autoAttach: true, waitForDebuggerOnStart: false, flatten: true });
  await send("Page.addScriptToEvaluateOnNewDocument", { source: `try {
    sessionStorage.setItem("check-loads", Number(sessionStorage.getItem("check-loads")) + 1);
  } catch {}` });

  // 1. Isolated by the server.
  await load(isolated + "?threads=4");
  let s = await state();
  report(s.page?.isolated === true && s.worker?.isolated === true && s.worker?.threads === 4 && s.page?.matches,
    "served isolated, ?threads=4: threaded on 4, first frame matches native " + JSON.stringify(s));
  if (measure) {
    await load(isolated);
    s = await state();
    await times(`threaded (${s.worker?.threads} threads)`);
  }

  // 2. Isolated by the service worker: one reload, then threaded.
  await load(plain + "?threads=2");
  await until("the service worker's reload", () => soon(`self.crossOriginIsolated &&
    Number(sessionStorage.getItem("check-loads")) === 2`), 30000);
  s = await state();
  await sleep(2000);
  const loads = await soon(`Number(sessionStorage.getItem("check-loads"))`);
  report(s.page?.isolated === true && s.worker?.threads === 2 && s.page?.loads === 2 && loads === 2 && s.page?.matches,
    "isolated by coi-serviceworker.js: one reload, then threaded on 2 " + JSON.stringify(s));

  // 3. Not a secure context: no service worker, one thread.
  await load(fallback);
  s = await state();
  await sleep(2000);
  report(s.page?.isolated === false && s.worker?.threads === 1 && s.page?.loads === 1 && s.page?.matches &&
    await soon(`Number(sessionStorage.getItem("check-loads"))`) === 1,
    "fallback.test (not a secure context): single-threaded, no reload " + JSON.stringify(s));
  if (measure)
    await times("single-threaded");

  // 4. The threaded module cannot start.
  for (const [base, why] of [[noWasm, "without afterglow-threads.wasm"],
                             [noJs, "without afterglow-threads.js"],
                             [noWorker, "without its pthreads' script"]]) {
    await load(base + "?threads=2");
    s = await state();
    report(s.page?.isolated === true && s.worker?.threads === 1 && s.page?.matches,
      `isolated ${why}: falls back to one thread ` + JSON.stringify(s));
  }

  browser.kill();
  // check-player.cjs on the page served isolated, as fallback.test, and the single file.
  await player(isolated, "threaded, served isolated");
  await player(fallback, "single-threaded, fallback.test");
  await player("file://" + path.resolve(dir, "afterglow-offline.html"), "single file, file://");
}

const overall = setTimeout(() => { report(false, "the check did not finish in 30 minutes"); process.exit(1); },
  30 * 60 * 1000);
main().catch(e => report(false, String(e.stack || e))).finally(() => {
  clearTimeout(overall);
  browser?.kill();
  for (const server of servers) { server.close(); server.closeAllConnections(); }
  fs.rmSync(work, { recursive: true, force: true });
  console.log(failures ? `${failures} failures` : "browser-afterglow: all passed");
  process.exit(failures ? 1 : 0);
});
