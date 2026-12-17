// The Afterglow pages, made from player.html as wasm.sh makes the art
// build's one (each "<!-- part -->" line replaced by the part, any other
// "<!-- ... -->" line dropped):
//
//   node assemble.cjs SRC_DIR afterglow-tool.js afterglow-single.js OUT_DIR
//
// SRC_DIR is examples/afterglow; afterglow-tool.js is afterglow.c's own
// command line built for Node (its `cues` are the controls the sound
// follows); afterglow-single.js is the module with its .wasm inside.
// It writes to OUT_DIR:
//   index.html             the served page: its renderer worker is
//                          renderer.js beside it (the "renderer" part left
//                          empty, which player.html takes for that), and
//                          coi.html's lines in its head make it
//                          cross-origin isolated on a host that cannot send
//                          the headers (GitHub Pages) through
//                          coi-serviceworker.js
//   renderer.js, worker.js the renderer worker: web/renderer.js, which picks
//                          the module, then loads worker.js
//   afterglow-offline.html everything in one file, the module and worker.js
//                          in the "renderer" part, as wasm.sh makes it: it
//                          plays from file:// too, on one thread
//   cues.json              the cues, as the art build writes them
"use strict";
const fs = require("fs");
const path = require("path");
const { execFileSync } = require("child_process");

const [src, tool, single, out] = process.argv.slice(2);
if (!out) {
  console.error("usage: node assemble.cjs SRC_DIR afterglow-tool.js afterglow-single.js OUT_DIR");
  process.exit(2);
}
const read = name => fs.readFileSync(path.join(src, name), "utf8");

const cues = execFileSync(process.execPath, [tool, "cues"], { encoding: "utf8", maxBuffer: 1 << 26 });
JSON.parse(cues); // whole
// The reference, one hash a line in expected.txt's order (wasm.sh's table).
const table = read("expected.txt").split("\n").filter(l => /^[0-9]/.test(l))
  .map(l => l.split(/\s+/)[1]).join("\n") + "\n";
if (table.split("\n").length - 1 !== 3 * 2220)
  throw new Error("expected.txt: want 6660 frames, 2220 a run");

// The page's parts: name -> text. A part's line is replaced by the text,
// which ends with a newline as a file read by sed's r does.
const nl = s => (s === "" || s.endsWith("\n") ? s : s + "\n");
function page(parts) {
  const lines = read("player.html").split("\n");
  if (lines[lines.length - 1] === "") lines.pop();
  const seen = new Set();
  let html = "";
  for (const line of lines) {
    const m = /<!-- (.*?) -->/.exec(line);
    if (!m) {
      html += line + "\n";
      continue;
    }
    if (Object.hasOwn(parts, m[1])) {
      html += nl(parts[m[1]]);
      seen.add(m[1]);
    }
  }
  for (const name of Object.keys(parts))
    if (!seen.has(name)) throw new Error("player.html has no <!-- " + name + " --> line");
  return html;
}
const common = {
  sound: read("sound.js"), transport: read("transport.js"), cues, hash: read("hash.js"), expected: table,
};

fs.mkdirSync(out, { recursive: true });
// Served: the renderer beside the page, and the service worker's lines at
// the end of the head (before the first <style>, after the title).
let served = page({ ...common, module: "", worker: "" });
const at = served.indexOf("<style>");
if (at < 0) throw new Error("player.html has no <style>");
served = served.slice(0, at) + read("web/coi.html") + served.slice(at);
fs.writeFileSync(path.join(out, "index.html"), served);
fs.writeFileSync(path.join(out, "renderer.js"), read("web/renderer.js"));
fs.writeFileSync(path.join(out, "worker.js"), read("worker.js"));
fs.writeFileSync(path.join(out, "afterglow-offline.html"),
  page({ ...common, module: fs.readFileSync(single, "utf8"), worker: read("worker.js") }));
fs.writeFileSync(path.join(out, "cues.json"), cues);
