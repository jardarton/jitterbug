# coi-serviceworker

A service worker that makes a page cross-origin isolated on hosts that cannot send the `Cross-Origin-Opener-Policy` and `Cross-Origin-Embedder-Policy` headers (GitHub Pages among them), by adding those headers to the responses it serves. The web pages of `examples/first-light` and `examples/demo` load it so that they can use their threaded WebAssembly module (`JB_WASM_THREADS`), which needs `SharedArrayBuffer`. Not part of the jitterbug library, and not compiled: it is served as it is, beside each page.

- **Origin:** [https://github.com/gzuidhof/coi-serviceworker](https://github.com/gzuidhof/coi-serviceworker), release `0.1.7` (2023-07-09), as published to npm (`coi-serviceworker-0.1.7.tgz`, integrity `sha512-bjSUqEngCPOkErY2vbyWsaIGCNRODYzlNycaREVw5s12/C8SM+RnRUUeX6pZbTtov6C52ZLY/+tvHK+BDxuUuA==`, built from commit `6229991f4651cdfc5ec755599680547a9c3bd9f2` according to its `gitHead`).
- **Files:** `coi-serviceworker.js` (the unminified script, version 0.1.7) and `LICENSE` (MIT), copied unchanged.
  - SHA-256 `coi-serviceworker.js`: `d12bd536e27e39a773d7dc7adb1a1167d24002293e97ac81c995fb00cf8d4d5a`
  - SHA-256 `LICENSE`: `3ee2c88cec9f3036fd4b0cba94e94485bb8b4673be7b8e0f3b1496c5baff75cb`
- **Local changes:** none.

Each page configures it through the `window.coi` object the script reads, in an inline script before it (`examples/*/web/index.html`): `require-corp` rather than `credentialless` (the pages load nothing from another origin), and a reload of its own that waits for the service worker to be active and happens only once in a tab session until a load is isolated, so that a worker that fails to take the page cannot reload it in a loop. The examples' CMake builds copy the script beside `index.html` with this licence as `coi-serviceworker.LICENSE` (the script's one-line banner does not carry it), and `packages.first-light-web` and `packages.demo-web` (and so the published demo) include both.
