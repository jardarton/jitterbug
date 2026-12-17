// The served page's renderer worker (index.html loads renderer.js; built
// by web/assemble.cjs). It decides which module worker.js's Afterglow()
// makes, then loads worker.js beside it:
//   threaded       where this worker is cross-origin isolated (the page is:
//                  served with COOP and COEP, or under coi-serviceworker.js)
//                  and has two cores or more: afterglow-threads.js, its
//                  pool made before it starts (jbPoolSize, CMakeLists.txt)
//                  for each of the player's three contexts (the shop, the
//                  enhanced view and the lens) to draw on THREADS threads
//                  (afterglow_set_threads; the worker's own thread is the
//                  first of each context's), THREADS one a core up to 8, or
//                  up to 4 where the page says so (?cap=4: index.html on a
//                  touch screen, where 8 threads would start 21 Workers),
//                  or ?threads=N (1 to 8) on the page's address;
//   single-threaded  elsewhere, or with one thread, or when the threaded
//                  module cannot load (afterglow-threads.js missing or
//                  failing as it loads, or its factory throwing) or has not
//                  started in 15 s (one of its Workers did not: emscripten's
//                  loader cannot fail there): afterglow.js.
// The threaded module's pthreads are Workers this worker makes from its own
// script, this one (emscripten's _scriptName; its Module.mainScriptUrlOrBlob
// is not among the options this build reads), named em-pthread: there it
// loads the module alone, which then waits for its thread's work. The
// renders block this worker while its threads draw, which a Worker may do
// (a page may not). self.afterglowThreads says which it took (1:
// single-threaded), for worker.js to tell the page and for the checks
// (web/check-browser.cjs).
'use strict';
if (/^em-pthread/.test(self.name)) {
  importScripts('afterglow-threads.js');
} else {
  (() => {
    const MAX = 8, DEADLINE_MS = 15000;
    const search = new URLSearchParams(location.search);
    const asked = Number(search.get('threads'));
    const cap = Math.max(1, Math.min(Math.floor(Number(search.get('cap'))) || MAX, MAX));
    const cores = Math.max(1, Math.min(navigator.hardwareConcurrency || 1, cap));
    const threads = Number.isInteger(asked) && asked >= 1 && asked <= MAX ? asked : cores;
    const single = () => {
      self.afterglowThreads = 1;
      importScripts('afterglow.js');
    };
    if (!self.crossOriginIsolated || typeof SharedArrayBuffer !== 'function' || threads < 2) {
      single();
      return;
    }
    // A missing or broken afterglow-threads.js throws here, not in a promise.
    let threaded;
    try {
      importScripts('afterglow-threads.js');
      threaded = self.Afterglow;
      if (typeof threaded !== 'function') throw Error('afterglow-threads.js made no Afterglow()');
    } catch (e) {
      console.warn('Afterglow: the threaded module did not load, so one thread:', e);
      single();
      return;
    }
    self.afterglowThreads = threads;
    self.Afterglow = options => {
      let timer;
      const late = new Promise((_, reject) => {
        timer = setTimeout(() => reject(Error('afterglow-threads.js did not start in ' + DEADLINE_MS / 1000 + ' s')),
          DEADLINE_MS);
      });
      let made;
      try {
        made = threaded({...options, jbPoolSize: 3 * (threads - 1)}).then(m => {
          m._afterglow_set_threads(threads);
          return m;
        });
      } catch (e) {
        made = Promise.reject(e);
      }
      return Promise.race([made, late]).finally(() => clearTimeout(timer)).catch(e => {
        console.warn('Afterglow: the threaded module failed, so one thread:', e);
        single();
        return self.Afterglow(options);
      });
    };
  })();
  importScripts('worker.js');
}
