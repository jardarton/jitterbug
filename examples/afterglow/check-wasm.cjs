// Independent JS FNV over the actual module bytes, including Guided's composite.
const hash = require('./hash.js');
require(process.argv[2])().then(m => {
    const start = performance.now();
    m._afterglow_prepare();
    console.error('Lens preparation', (performance.now() - start).toFixed(3), 'ms');
    for (const guided of [false, true]) {
        const s = guided ? 3 : 1;
        for (let i = 0; i < 2220; i += process.env.AFTERGLOW_TIMES ? 1 : 10) {
            const before = performance.now();
            const ptr = m._render(i, guided ? 131 : 3, 1);
            if (!ptr) throw new Error('Render failed at frame ' + i);
            if (process.env.AFTERGLOW_TIMES)
                console.error(guided ? 'guided' : '1', i, (performance.now() - before).toFixed(6));
            if (i % 10 === 0) {
                const bytes = m.HEAPU8.subarray(ptr, ptr + 320 * 240 * 4 * s * s);
                const digest = hash(bytes);
                if (digest !== BigInt.asUintN(64, m._afterglow_hash(ptr,s)).toString(16).padStart(16,'0'))
                    throw new Error('FNV mismatch at ' + i);
                console.log(String(i).padStart(3, '0'), digest);
            }
        }
    }
    m._afterglow_shutdown();
}).catch(error => { console.error(error); process.exitCode = 1; });
