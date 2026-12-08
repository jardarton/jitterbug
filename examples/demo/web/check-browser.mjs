// The real page in a real browser, in headless Chromium: the flake's
// checks.browser-demo (nix build -L .#checks.x86_64-linux.browser-demo).
// By hand, from the repository:
//
//   nix build .#demo-web
//   nix shell nixpkgs#chromium nixpkgs#nodejs -c \
//     node examples/demo/web/check-browser.mjs result examples/demo/expected.txt
//
// It serves the directory twice on 127.0.0.1, once with the headers that
// make a page cross-origin isolated (COOP and COEP) and once without,
// starts headless Chromium, and over the DevTools protocol, in each of two
// modes:
//   threaded      served isolated: the page takes the threaded module
//                 (demo-threads.js) and says "threads: N", N > 1;
//   single-threaded  served without the headers from an origin that is
//                 not a secure context (fallback.test, mapped to
//                 127.0.0.1), where there are no service workers, so
//                 coi-serviceworker.js cannot isolate it: the page takes
//                 demo.js, says "single-threaded" and never reloads;
//   1. loads index.html in check mode (?frames=N&step=...&script=...) for
//      every run of expected.txt and compares the hash the page puts in its
//      title;
//   2. loads it normally and checks that frames advance (and, with
//      JB_CHECK_FPS=1 in the environment, at about 60 a second: not in the
//      flake check, where a busy machine may be slower); that keys 3, V
//      and T switch scale, precise vertices and perspective (the canvas
//      becomes 960 x 720, their buttons pressed);
//      that W makes it 16:9 (1281 x 720) and back; that S turns
//      subdivision on (its button pressed) and off; that in a 390 x 844
//      window (a phone) the 3x frame is shown at its 1x width or less and
//      the page does not scroll sideways; that tapping the Fog button turns
//      fog off (its button no longer pressed); that Space on the focused
//      Fog button presses it (fog on again) and does not pause; that Space
//      elsewhere pauses and Right then steps one frame; threaded, that the
//      Threads button changes the count and frames still advance.
// Threaded, check mode asks for 4 threads and the interactive page for 2,
// so that they are threaded on a machine of one core too.
// Then, served without the headers on 127.0.0.1 (a secure context), that
// the service worker isolates the page: it loads once single-threaded,
// reloads once under the worker and then runs threaded, on as many threads
// as the page takes by default, and reloads no more; on localhost, where
// the worker's script comes as text/plain so that it will not register,
// that the page stays single-threaded, its frames advance and it does not
// reload. And that the page falls back to one thread, its frames
// advancing, where the threaded module cannot start though the page is
// isolated: its .wasm missing, or its Workers' script missing (the
// factory then never settles, and the page's deadline takes over); and
// that a service worker that registers but adds no headers (its script
// new at every fetch, so that every update check finds a new one) gets
// one reload and no more, the page single-threaded.
// Each page is loaded through navigate(), which waits for the new
// document (Page.navigate answers before it commits).
// The exit status is 1 on any failure, Chromium or its DevTools connection
// going away included; every step has a deadline, and so has the whole run
// (15 minutes), so that it fails rather than hangs.
import { spawn } from "node:child_process";
import { readFileSync, mkdtempSync, rmSync } from "node:fs";
import { createServer } from "node:http";
import { tmpdir } from "node:os";
import { join, extname } from "node:path";

const [dir, expectedPath, chromium = "chromium"] = process.argv.slice(2);
if (!expectedPath) {
  console.error("usage: node check-browser.mjs WEB_DIR expected.txt [chromium]");
  process.exit(2);
}
const sleep = ms => new Promise(r => setTimeout(r, ms));
let failures = 0;
const report = (ok, msg) => { console.log((ok ? "ok   " : "FAIL ") + msg); if (!ok) failures++; };

// Deadlines, so that the check fails rather than hangs: the whole run,
// Chromium's start and its DevTools connection, and each DevTools request.
const TOTAL_MS = 15 * 60 * 1000, START_MS = 60 * 1000, REQUEST_MS = 60 * 1000;
const withDeadline = (promise, ms, what) => {
  let timer;
  return Promise.race([promise, new Promise((_, reject) => {
    timer = setTimeout(() => reject(new Error(`${what}: nothing in ${ms / 1000} s`)), ms);
  })]).finally(() => clearTimeout(timer));
};

const servers = [];
let browser, ws, profile;
let browserExit = null; // how Chromium stopped, once it has
const pending = new Map();
const failPending = why => {
  for (const { reject } of pending.values()) reject(new Error(why));
  pending.clear();
};
let cleaned = false;
const cleanup = async () => {
  if (cleaned) return;
  cleaned = true;
  failPending("the check is stopping");
  ws?.close();
  browser?.kill("SIGKILL");
  for (const server of servers) {
    server.close();
    server.closeAllConnections();
  }
  await sleep(200);
  if (profile) rmSync(profile, { recursive: true, force: true });
};
const overall = setTimeout(async () => {
  report(false, `the check did not finish in ${TOTAL_MS / 60000} minutes`);
  await cleanup();
  process.exit(1);
}, TOTAL_MS);

// DevTools requests over the page's WebSocket; each settles, with its
// answer, at its deadline, or when Chromium or the connection goes.
let id = 0;
const send = (method, params = {}) => {
  if (browserExit) return Promise.reject(new Error(browserExit));
  const n = ++id;
  return withDeadline(new Promise((resolve, reject) => {
    pending.set(n, { resolve, reject });
    ws.send(JSON.stringify({ id: n, method, params }));
  }), REQUEST_MS, method).finally(() => pending.delete(n));
};
const evaluate = async expr =>
  (await send("Runtime.evaluate", { expression: expr, returnByValue: true })).result.result.value;
// The same while the page may be loading again: undefined until it can
// answer.
const evaluateSoon = async expr => {
  try {
    const r = await send("Runtime.evaluate", { expression: expr, returnByValue: true });
    return r.result?.result?.value;
  } catch (e) {
    if (browserExit) throw e;
    return undefined;
  }
};
// Which module the page runs: isolated or not, its mode line, and how many
// times a document has loaded in this tab from this origin (counted by a
// script DevTools runs first in every document; each mode below has an
// origin of its own).
const mode = async () => JSON.parse(await evaluateSoon(`JSON.stringify({
  isolated: self.crossOriginIsolated, mode: document.getElementById("mode")?.textContent,
  loads: Number(sessionStorage.getItem("check-loads"))})`) || "{}");
const threadsOf = m => Number((/^threads: (\d+)$/.exec(m.mode || "") || [])[1]);
// Two frame numbers, "A then B": did B come 10 or more after A?
const advanced = text => (([a, b]) => b >= a + 10)(text.split(" then ").map(Number));
const press = async (key, code) => {
  for (const type of ["keyDown", "keyUp"])
    await send("Input.dispatchKeyEvent", { type, key, code,
      text: type === "keyDown" && key.length === 1 ? key : undefined });
};
const state = async () => JSON.parse(await evaluate(`JSON.stringify({
  status: document.getElementById("status").textContent,
  w: document.getElementById("screen").width, h: document.getElementById("screen").height,
  css: document.getElementById("screen").getBoundingClientRect().width,
  scrollW: document.documentElement.scrollWidth, innerW: window.innerWidth,
  pressed: [...document.querySelectorAll("button[aria-pressed=true]")].map(b => b.dataset.key)})`));
const frameOf = s => Number((/frame (\d+)/.exec(s.status) || [])[1]);
// state() while the page may be loading: no frame until it can answer.
const stateSoon = () => state().catch(() => ({ status: "" }));
// Loads url and waits, up to 30 s, until the document is the new one: the
// old one is marked first, so that neither it nor the previous page with
// the same address can pass for it.
const navigate = async url => {
  await evaluateSoon(`document.documentElement.dataset.checkOld = "1"`);
  await send("Page.navigate", { url });
  for (const until = Date.now() + 30000; Date.now() < until; await sleep(50)) {
    if (await evaluateSoon(`location.href === ${JSON.stringify(url)} &&
      document.documentElement.dataset.checkOld === undefined &&
      document.readyState !== "loading"`) === true)
      return true;
  }
  report(false, `${url}: the page did not load in 30 s`);
  return false;
};
// The threads the page takes by default (index.html): one per core, up to 8.
const threadsDefault = async () =>
  evaluate("Math.max(1, Math.min(navigator.hardwareConcurrency || 1, 8))");

try {
  // Static servers for the page, its modules and the service worker, each
  // on a port (an origin) of its own:
  //   isolated   with the headers of cross-origin isolation;
  //   plain      without them; asked for as localhost, it serves the
  //              worker's script as text/plain, which a page still runs
  //              but a service worker may not be;
  //   no-wasm    isolated, without demo-threads.wasm;
  //   no-worker  isolated, without demo-threads.js for the module's
  //              Workers (Sec-Fetch-Dest: worker), so that they fail to
  //              start while the page itself loads it;
  //   noop-sw    plain, and for the service worker's own fetch
  //              (Sec-Fetch-Dest: serviceworker) a worker that installs,
  //              takes the page and adds no headers, new at every fetch.
  const types = { ".html": "text/html", ".js": "text/javascript", ".wasm": "application/wasm" };
  const threadedName = "demo-threads";
  let noopVersion = 0;
  const serve = async kind => {
    const isolate = kind === "isolated" || kind === "no-wasm" || kind === "no-worker";
    const server = createServer((req, res) => {
      const name = new URL(req.url, "http://x").pathname.slice(1) || "index.html";
      const dest = req.headers["sec-fetch-dest"];
      try {
        if (kind === "no-wasm" && name === threadedName + ".wasm" ||
            kind === "no-worker" && name === threadedName + ".js" && dest === "worker")
          throw new Error("left out");
        let body = readFileSync(join(dir, name));
        const headers = { "content-type": types[extname(name)] || "application/octet-stream" };
        if (name === "coi-serviceworker.js" && /^localhost:/.test(req.headers.host || ""))
          headers["content-type"] = "text/plain";
        if (kind === "noop-sw" && name === "coi-serviceworker.js" && dest === "serviceworker")
          body = `// a service worker that adds no headers, version ${++noopVersion}
self.addEventListener("install", () => self.skipWaiting());
self.addEventListener("activate", e => e.waitUntil(self.clients.claim()));
`;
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
    return `http://127.0.0.1:${server.address().port}/index.html`;
  };
  const isolatedBase = await serve("isolated"), shimBase = await serve("plain");
  const fallbackBase = shimBase.replace("127.0.0.1", "fallback.test");
  const refusedBase = shimBase.replace("127.0.0.1", "localhost");
  const noWasmBase = await serve("no-wasm"), noWorkerBase = await serve("no-worker");
  const noopBase = await serve("noop-sw");

  profile = mkdtempSync(join(tmpdir(), "demo-chromium-"));
  browser = spawn(chromium, ["--headless=new", "--no-sandbox", "--disable-gpu",
    `--user-data-dir=${profile}`, "--remote-debugging-port=0",
    "--host-resolver-rules=MAP fallback.test 127.0.0.1", "about:blank"],
    { stdio: ["ignore", "ignore", "pipe"] });
  let err = "";
  const wsUrl = await withDeadline(new Promise((resolve, reject) => {
    browser.stderr.on("data", d => {
      err += d;
      const m = /DevTools listening on (ws:\/\/\S+)/.exec(err);
      if (m) resolve(m[1]);
    });
    browser.on("error", e => reject(new Error(`could not start ${chromium}: ${e.message}`)));
    browser.on("exit", (code, signal) => {
      browserExit = `chromium exited early (${signal || "status " + code})`;
      failPending(browserExit);
      reject(new Error(`${browserExit}:\n${err}`));
    });
  }), START_MS, "chromium's DevTools address");

  // One page target, driven over its WebSocket.
  const http = wsUrl.replace(/^ws/, "http").replace(/\/devtools\/.*/, "");
  const target = await (await fetch(`${http}/json/new?about:blank`,
    { method: "PUT", signal: AbortSignal.timeout(START_MS) })).json();
  ws = new WebSocket(target.webSocketDebuggerUrl);
  ws.addEventListener("message", e => {
    const m = JSON.parse(e.data);
    const p = pending.get(m.id);
    if (p) { pending.delete(m.id); p.resolve(m); }
  });
  await withDeadline(new Promise((resolve, reject) => {
    ws.addEventListener("open", resolve);
    ws.addEventListener("error", () => reject(new Error("could not connect to chromium's DevTools")));
  }), START_MS, "the DevTools connection");
  ws.addEventListener("close", () => failPending(browserExit || "chromium closed the DevTools connection"));

  // Every document counts its load (mode().loads).
  await send("Page.enable");
  await send("Page.addScriptToEvaluateOnNewDocument", { source: `try {
    sessionStorage.setItem("check-loads", Number(sessionStorage.getItem("check-loads")) + 1);
  } catch {}` });

  // 1. Check mode, every run, in the mode the page is in at base.
  const runs = readFileSync(expectedPath, "utf8").split("\n")
    .filter(l => l.trim() && !l.startsWith("#")).map(l => l.trim().split(/\s+/));
  const checkRuns = async (base, threaded) => {
  for (const [name, frames, step, scale, precise, perspective, dither, wide, flt, cache, fog, script,
    hash] of runs) {
    await navigate(`${base}?${threaded ? "threads=4&" : ""}frames=${frames}&step=${step}&scale=${scale}` +
      `&precise=${precise}&perspective=${perspective}&dither=${dither}&widescreen=${wide}` +
      `&float=${flt}&clutcache=${cache}&fog=${fog}&script=${encodeURIComponent(script)}`);
    let title = "";
    for (let i = 0; i < 1200 && !/^demo ([0-9a-f]{16}|failed)$/.test(title); i++) {
      await sleep(100);
      title = await evaluate("document.title");
    }
    const m = await mode();
    const inMode = threaded ? m.isolated === true && threadsOf(m) === 4 :
      m.isolated === false && m.mode === "single-threaded";
    report(title === "demo " + hash && inMode, `${name}: the page's hash ${title.slice(5) || "(none)"}` +
      `, expected.txt ${hash}, ${m.mode}`);
  }
  };

  // 2. The interactive page.
  const interactive = async (base, threaded) => {
  await navigate(threaded ? base + "?threads=2" : base);
  // Once the page shows a frame, its frames advance (a slow or busy machine
  // gets few animation callbacks, each catching up at most four frames).
  const until = Date.now() + 20000;
  let a;
  do { await sleep(100); a = await stateSoon(); } while (Number.isNaN(frameOf(a)) && Date.now() < until);
  const loaded = (await mode()).loads;
  let b = a;
  while (!(frameOf(b) >= frameOf(a) + 10) && Date.now() < until) { await sleep(100); b = await stateSoon(); }
  report(frameOf(b) >= frameOf(a) + 10, `frames advance: ${frameOf(a)} then ${frameOf(b)}`);
  if (process.env.JB_CHECK_FPS) {
    await sleep(1000);
    const a = await state();
    await sleep(1000);
    const b = await state();
    const rate = frameOf(b) - frameOf(a);
    report(rate >= 30 && rate <= 70, `about 60 frames a second: ${frameOf(a)} then ${frameOf(b)} a second later`);
  }
  await press("3", "Digit3"); await press("v", "KeyV"); await press("t", "KeyT");
  await sleep(300);
  const c = await state();
  report(c.w === 960 && c.h === 720 && ["3", "v", "t"].every(p => c.pressed.includes(p)),
    `keys 3 V T: canvas ${c.w} x ${c.h}, pressed: ${c.pressed.join(" ")}`);
  await press("w", "KeyW");
  await sleep(300);
  const w1 = await state();
  await press("w", "KeyW");
  await sleep(300);
  const w2 = await state();
  report(w1.w === 1281 && w1.h === 720 && w2.w === 960 && w1.pressed.includes("w"),
    `key W: canvas ${w1.w} x ${w1.h}, then ${w2.w} x ${w2.h}`);
  await press("s", "KeyS");
  await sleep(300);
  const s1 = await state();
  await press("s", "KeyS");
  await sleep(300);
  const s2 = await state();
  report(s1.pressed.includes("s") && !s2.pressed.includes("s"),
    `key S: subdivision ${s1.pressed.includes("s") ? "on" : "off"}, then ` +
    `${s2.pressed.includes("s") ? "on" : "off"}`);
  // A phone: the frame fits the width, and nothing scrolls sideways.
  await send("Emulation.setDeviceMetricsOverride",
    { width: 390, height: 844, deviceScaleFactor: 3, mobile: true });
  await sleep(500);
  const p = await state();
  report(p.css <= 320 && p.css > 200 && p.scrollW <= p.innerW,
    `a 390 x 844 phone: 3x frame shown ${p.css} CSS pixels wide, page ${p.scrollW} wide in ${p.innerW}`);
  await evaluate(`document.querySelector("[data-key=f]").click()`);
  await sleep(200);
  const f = await state();
  report(!f.pressed.includes("f") && p.pressed.includes("f"), `the Fog button: fog off (pressed: ${f.pressed.join(" ")})`);
  await send("Emulation.clearDeviceMetricsOverride");
  // Space on a focused button presses the button (fog on again), and does
  // not pause.
  await evaluate(`document.querySelector("[data-key=f]").focus()`);
  await press(" ", "Space");
  await sleep(300);
  const sp = await state();
  report(sp.pressed.includes("f") && !/paused/.test(sp.status),
    `Space on the focused Fog button: pressed ${sp.pressed.join(" ")}; ${sp.status}`);
  await evaluate(`document.activeElement.blur()`);
  await press(" ", "Space");
  await sleep(300);
  const d = await state();
  await sleep(800);
  const e = await state();
  report(frameOf(d) === frameOf(e) && /paused/.test(e.status), `Space pauses: ${d.status} / ${e.status}`);
  await press("ArrowRight", "ArrowRight");
  await sleep(300);
  const g = await state();
  report(frameOf(g) === frameOf(e) + 1, `Right steps one frame: ${e.status} / ${g.status}`);
  const m = await mode();
  report((threaded ? m.isolated === true && threadsOf(m) === 2 :
    m.isolated === false && m.mode === "single-threaded") && m.loads === loaded,
    `the page ran ${m.mode}, cross-origin isolated ${m.isolated}, loaded ${m.loads - loaded + 1} ` +
    `time(s)`);
  if (threaded) {
    // The Threads button: another count, and frames go on.
    await press(" ", "Space");
    await evaluate(`document.getElementById("threads").click()`);
    await sleep(300);
    const t = await mode(), s0 = await state();
    await sleep(1000);
    const s1 = await state();
    const label = await evaluate(`document.getElementById("threads").textContent`);
    report(threadsOf(t) >= 1 && threadsOf(t) !== threadsOf(m) && frameOf(s1) >= frameOf(s0) + 10 &&
      label === "Threads: " + threadsOf(t),
      `the Threads button: ${threadsOf(m)} threads, then ${threadsOf(t)} (${label}); frames ` +
      `${frameOf(s0)} then ${frameOf(s1)}`);
  }
  };

  // Frames advance in the page now loaded, within ms (20 s; a slow or busy
  // machine gets few animation callbacks, each catching up at most four
  // frames): "A then B".
  const advancing = async (ms = 20000) => {
    const until = Date.now() + ms;
    let a;
    do { await sleep(100); a = await stateSoon(); } while (Number.isNaN(frameOf(a)) && Date.now() < until);
    let b = a;
    while (!(frameOf(b) >= frameOf(a) + 10) && Date.now() < until) { await sleep(100); b = await stateSoon(); }
    return `${frameOf(a)} then ${frameOf(b)}`;
  };

  // Threaded, served isolated; single-threaded where nothing can isolate it.
  console.log("threaded (served cross-origin isolated):");
  await checkRuns(isolatedBase, true);
  await interactive(isolatedBase, true);
  console.log("single-threaded (no isolation, no service workers):");
  await checkRuns(fallbackBase, false);
  await interactive(fallbackBase, false);

  // Isolated by the service worker: one load single-threaded, one reload
  // under the worker, threaded from then on, and no more reloads.
  console.log("isolated by coi-serviceworker.js:");
  await navigate(shimBase);
  let sh = {};
  for (const until = Date.now() + 30000; !(sh.isolated && threadsOf(sh) >= 1) && Date.now() < until;) {
    await sleep(200);
    sh = await mode();
  }
  const shimFrames = await advancing();
  await sleep(2000);
  const sh2 = await mode(), want = await threadsDefault();
  report(sh.isolated === true && threadsOf(sh) === want && sh.loads === 2 && sh2.loads === 2,
    `the page ran ${sh.mode} (its default ${want}), cross-origin isolated ${sh.isolated}, loaded ` +
    `${sh.loads} time(s), ${sh2.loads} two seconds later`);
  report(advanced(shimFrames), `frames advance under the service worker: ${shimFrames}`);

  // The worker will not register: single-threaded, frames advance, and the
  // page does not reload.
  console.log("the service worker refused:");
  await navigate(refusedBase);
  const refusedFrames = await advancing();
  await sleep(2000);
  const rf = await mode();
  report(rf.isolated === false && rf.mode === "single-threaded" && rf.loads === 1 &&
    advanced(refusedFrames), `the page ran ${rf.mode}, cross-origin isolated ${rf.isolated}, ` +
    `loaded ${rf.loads} time(s); frames ${refusedFrames}`);

  // Isolated, but the threaded module cannot start: without its .wasm (the
  // factory fails), or without its Workers' script (the factory never
  // settles, and after the page's 15 s deadline it takes one thread).
  for (const [what, base, ms] of [["no demo-threads.wasm", noWasmBase, 20000],
    ["demo-threads.js missing for its Workers", noWorkerBase, 40000]]) {
    console.log(`isolated, ${what}:`);
    await navigate(base);
    const frames = await advancing(ms);
    const fm = await mode();
    report(fm.isolated === true && fm.mode === "single-threaded" && fm.loads === 1 && advanced(frames),
      `the page ran ${fm.mode}, cross-origin isolated ${fm.isolated}, loaded ${fm.loads} time(s); ` +
      `frames ${frames}`);
  }

  // A service worker that registers and takes the page but adds no
  // headers: one reload to try it, then no more (the page's guard), and
  // the page single-threaded.
  console.log("a service worker that adds no headers:");
  await navigate(noopBase);
  let np = {};
  for (const until = Date.now() + 20000; !(np.loads >= 2) && Date.now() < until;) {
    await sleep(200);
    np = await mode();
  }
  const noopFrames = await advancing();
  await sleep(3000);
  const np2 = await mode();
  report(np2.isolated === false && np2.mode === "single-threaded" && np.loads === 2 &&
    np2.loads === 2 && advanced(noopFrames), `the page ran ${np2.mode}, cross-origin isolated ` +
    `${np2.isolated}, loaded ${np.loads} time(s), ${np2.loads} three seconds later; frames ${noopFrames}`);
} catch (e) {
  report(false, e.message);
} finally {
  await cleanup();
  clearTimeout(overall);
}
process.exit(failures ? 1 : 0);
