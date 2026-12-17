// worker.js under Node, as the page's renderer worker runs it, for the
// tests (web/test-module.cjs, web/test-page.cjs):
//   const start = require("./worker-sandbox.cjs");
//   const renderer = await start(workerSource, factory);
//   const reply = await renderer.ask({serial: 1, frame: 900, mode: 1, flags: 87});
// factory is the module's Afterglow (what afterglow.js, or renderer.js's
// threaded wrapper, makes self.Afterglow). start resolves with the
// renderer once worker.js has posted {ready}, and rejects with its error
// if it posts one instead; ask posts a request as the page does and
// resolves with worker.js's reply. renderer.ready is the ready message.
"use strict";
const vm = require("vm");

module.exports = function start(source, factory, threads) {
  return new Promise((resolve, reject) => {
    let waiting = null;
    const self = { afterglowThreads: threads };
    const context = vm.createContext({
      self, Afterglow: factory, performance, console, BigInt,
      postMessage(message) {
        if (waiting) {
          const settle = waiting;
          waiting = null;
          settle(message);
        } else if (message.ready) {
          resolve({ ready: message, ask });
        } else {
          reject(new Error(message.error || "worker.js posted " + JSON.stringify(message)));
        }
      },
    });
    function ask(data) {
      return new Promise(settle => {
        waiting = settle;
        context.onmessage({ data });
      });
    }
    vm.runInContext(source, context, { filename: "worker.js" });
  });
};
