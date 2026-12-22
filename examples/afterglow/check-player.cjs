// Chromium DevTools Protocol over private pipes. No server or npm packages.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const {spawn} = require('node:child_process');
const {once} = require('node:events');
const {setTimeout: delay} = require('node:timers/promises');
// Integration: web/check-browser.cjs gives the page (served, or the single
// file) and a scratch directory for the profile, screenshots and cues.json.
const out = process.env.AFTERGLOW_OUT || path.resolve(__dirname, '../../build-afterglow');
const page = process.env.AFTERGLOW_PAGE || pathToFileURL(path.join(out, 'web/index.html')).href;
// Every frame of the 1x run, then 3x, then Guided (web/reference.cjs).
const expected = require('./web/reference.cjs').load(path.join(__dirname, 'expected.txt')).table;
const profile = fs.mkdtempSync(path.join(out, 'chromium-'));
const browser = spawn(process.env.CHROMIUM || 'chromium', [
    '--headless', '--remote-debugging-pipe', '--no-first-run', '--no-default-browser-check',
    '--disable-background-networking', '--user-data-dir=' + profile, 'about:blank'
], {stdio:['ignore','ignore','inherit','pipe','pipe']});
let serial = 0, buffer = '', sessionId;
const pending = new Map(), errors = [];
browser.stdio[4].setEncoding('utf8');
browser.stdio[4].on('data', chunk => {
    const packets = (buffer + chunk).split('\0');
    buffer = packets.pop();
    for (const packet of packets) {
        const {id,result,error,method,params} = JSON.parse(packet);
        if (method === 'Runtime.exceptionThrown') errors.push(params.exceptionDetails.text);
        if (method === 'Runtime.consoleAPICalled' && params.type === 'error')
            errors.push(params.args.map(a => a.description || a.value).join(' '));
        if (!pending.has(id)) continue;
        const {resolve,reject,timer} = pending.get(id);
        clearTimeout(timer);
        pending.delete(id);
        if (error) reject(Error(error.message));
        else resolve(result);
    }
});
function send(method, params = {}) {
    return new Promise((resolve,reject) => {
        const id = ++serial;
        // Only against a hang: a loaded machine has taken over 15 s to answer.
        const timer = setTimeout(() => reject(Error('Timeout at ' + method)), 60000);
        pending.set(id,{resolve,reject,timer});
        browser.stdio[3].write(JSON.stringify({id,sessionId,method,params}) + '\0');
    });
}
async function js(expression) {
    const r = await send('Runtime.evaluate',{expression,returnByValue:true,awaitPromise:true});
    if (r.exceptionDetails) throw Error(r.exceptionDetails.exception?.description || expression);
    return r.result.value;
}
const resize = (width,height) => send('Emulation.setDeviceMetricsOverride',
    {width,height,deviceScaleFactor:1,mobile:width < 600});
async function screenshot(name) {
    const {data} = await send('Page.captureScreenshot',{format:'png'});
    fs.writeFileSync(path.join(out, 'player-' + name + '.png'),Buffer.from(data,'base64'));
}
async function settled() {
    for (let i=0;i<500;i++) {
        if (errors.length) throw Error(errors.join('\n'));
        if (await js("!pending && +picture.dataset.frame===frame")) return;
        await delay(10);
    }
    throw Error('Worker timeout');
}
const click = async selector => {
    await js('document.querySelector('+JSON.stringify(selector)+').click()');
    if (selector!=='#low') await settled();
};
const seek = async n => { await js(`document.querySelector('#seek').value=${n};
    document.querySelector('#seek').dispatchEvent(new Event('input'))`); await settled(); };
const mode = n => click('[data-mode="' + n + '"]');
const pixels = canvas => js(`(() => {
    const c = document.getElementById('${canvas}');
    const data = c.getContext('2d').getImageData(0,0,c.width,c.height).data;
    return hash(data);
})()`);
async function key(key,code) {
    for (const type of ['keyDown','keyUp']) await send('Input.dispatchKeyEvent',{type,key,code});
}
async function verify(n,scale = 1) {
    const ref = expected[n + (scale === 3 ? 2220 : scale === 0 ? 4440 : 0)];
    assert.equal(await js("el('digest').textContent"),ref,'readout at '+n);
    assert.equal(await js("el('verdict').textContent"),'matches native ✓');
    assert.equal(await pixels(scale === 3 ? 'high' : 'low'),ref,'canvas at '+n);
}
async function pressSound() {
    const [x,y] = await js(`(() => { const b=el('sound').getBoundingClientRect();
        return [b.x+b.width/2,b.y+b.height/2]; })()`);
    for (const type of ['mousePressed','mouseReleased'])
        await send('Input.dispatchMouseEvent',{type,x,y,button:'left',clickCount:1});
}
async function audioCheck() {
    await pressSound();
    for (let i=0;i<150 && !(await js("!!audioBus && audioContext.state==='running'"));i++) await delay(20);
    assert.equal(await js("el('sound').getAttribute('aria-pressed')"),'true');
    assert.equal(await js("localStorage.getItem('afterglow.sound')"),'on');
    assert.equal(await js("audioContext.state"),'running');
    assert.equal(await js('!!audioBus'),true);
    await seek(876);
    await js(`window.drift=[];
        window.avObserver=new MutationObserver(()=>{
            if (audioBus) drift.push((audioContext.currentTime-audioStart-frame/30)*1000);
        });
        avObserver.observe(el('digest'),{childList:true})`);
    for (let i=0; i<240 && await js('drift.length<24'); i++) await delay(30);
    const samples=await js('avObserver.disconnect();drift');
    assert.ok(samples.length>=12,'audio after seek');
    const peak=Math.max(...samples.map(Math.abs));
    assert.ok(peak<40,'seek drift '+peak);
    console.log('AudioContext unlocked by trusted click, seek to 876, maximum drift',
        peak.toFixed(2),'ms over',samples.length,'presentations');
    // Inject a scheduling error larger than the drift tolerance.
    await js('audioStart-=.17');
    await delay(180);
    assert.ok(await js('!!audioBus && Math.abs(audioContext.currentTime-audioStart-frame/30)<.055'));
    await js('soundButton.blur()');
    await key('7','Digit7');
    await settled();
    await delay(230);
    assert.ok(await js('!!audioBus && Math.abs(audioContext.currentTime-audioStart-frame/30)<.055'));
    await key(' ','Space');
    assert.equal(await js('!!audioBus'),false);
    await pressSound();
    assert.equal(await js("localStorage.getItem('afterglow.sound')"),'off');
    await pressSound();
    await js('soundButton.blur()');
    assert.equal(await js('!!audioBus'),false);
    await key(' ','Space');
    await delay(120);
    assert.equal(await js('!!audioBus'),true);
    const {renderSecond} = require('./sound.js');
    const cues = JSON.parse(fs.readFileSync(path.join(out,'cues.json'), 'utf8'));
    // The same absolute samples must be heard after random access, with
    // no dependence on the order in which the worker filled its buffers.
    const probes = [0,18,29,58,70,73];
    for (let i=0;i<100 && !await js('!synth');i++) await delay(30);
    for (const second of probes) {
        const wanted=renderSecond(cues,second);
        const actual=await js(`[0,1].map(c=>Array.from(chunks[${second}].getChannelData(c).filter((_,i)=>i%137===0)))`);
        for (const c of [0,1])
            assert.ok(actual[c].every((v,i)=>Math.abs(v-wanted[c][i*137])<1e-6));
    }
    console.log('Audio pause, mute, storage, chapter, resume, drift recovery and six Node waveforms passed');
}
async function test() {
    const {targetId} = await send('Target.createTarget',{url:'about:blank'});
    ({sessionId} = await send('Target.attachToTarget',{targetId,flatten:true}));
    await send('Runtime.enable');
    await resize(1440,960);
    await send('Page.navigate',{url:page});
    for (let i=0; i<150 && !errors.length; i++) {
        if (await js("document.querySelector('#digest')?.textContent?.length === 16")) break;
        await delay(100);
    }
    assert.deepEqual(errors,[]);
    if (!process.env.AFTERGLOW_PAGE) assert.equal(await js('location.protocol'),'file:');
    for(let i=0;i<350 && await js('!!reserve');i++) await delay(30);
    const first = await js('+seek.value');
    await delay(800);
    // On a loaded machine the next frame may take longer than that.
    for(let i=0;i<100 && await js('+seek.value') <= first;i++) await delay(100);
    assert.ok(await js('+seek.value') > first,'playback');
    assert.equal(await js("typeof audioContext==='undefined' && !audible && !synth"),true);
    await audioCheck();
    await key(' ','Space');
    const held = await js('+seek.value');
    await delay(160);
    assert.equal(await js('+seek.value'),held,'pause');
    await click('#low');
    await delay(200);
    await click('#low');
    assert.ok(await js('+seek.value') > held,'picture click');
    console.log('Playback, Space, click and pause passed');
    assert.equal(await js('mode'),3);
    const starts = [0,120,450,750,1020,1260,1560,1740,1860,2070,2220];
    for (const m of [3,0]) {
        await mode(m);
        for (let i=0;i<10;i++) {
            await key(String(i),'Digit'+i);
            await settled();
            assert.equal(await js('+seek.value'),starts[i]);
            assert.equal(await js("document.querySelector('#chapters [aria-current]').textContent"),String(i));
            for (const n of [starts[i],(starts[i]+starts[i+1])>>1,starts[i+1]-1]) {
                await seek(n);
                await verify(n,m===3?0:1);
            }
        }
    }
    console.log('Guided default, all chapters, 60 guided and plain hash labels and canvas readbacks passed');
    await mode(3);
    for (const n of [239,240,299,300,359,360,419,420]) {
        await seek(n);
        await verify(n,0);
    }
    console.log('All four Guided resolution transitions passed');
    const copy = `new Uint32Array(el('low').getContext('2d').getImageData(0,0,320,240).data.buffer)`;
    for (let i=0;i<10;i++) {
        const n=await js('tips['+i+'][1]');
        await mode(0);
        await seek(n);
        await js('window.baseline='+copy+';true');
        await mode(3);
        await verify(n,0);
        await click('#try');
        assert.equal(await js('mode'),0);
        assert.equal(await js('frame'),n);
        const changed=await js(copy+'.reduce((sum,p,j)=>sum+(p!==baseline[j]),0)');
        console.log('Hint '+String.fromCharCode(65+i),n,changed,'pixels changed');
        assert.ok(changed>50);
        await click('#try');
        await verify(n);
    }
    await mode(3);
    await click('#cache');
    assert.equal(await js('mode'),0);
    await mode(3);
    await verify(2092,0);
    console.log('Switch leaves Guided, Guided restores its reference');
    await click('summary');
    for (const [id,n,m] of [['dither',81,0],['perspective',1630,0],['precise',655,1],
                             ['subdivide',655,0],['fog',1630,0],['wide',590,0],['cache',105,0],['ids',655,0]]) {
        await mode(m);
        await seek(n);
        const canvas = m ? 'high' : 'low';
        const before = await pixels(canvas);
        await click('#'+id);
        assert.equal(await js("el('verdict').textContent"),'switches changed');
        assert.notEqual(await pixels(canvas),before,id);
        if (id === 'ids') {
            assert.ok(await js(`new Set(new Uint32Array(el('low').getContext('2d')
                .getImageData(0,0,320,240).data.buffer)).size`) > 100);
            assert.match(await js("el('stats').textContent"),/\d records$/);
        }
        await click('#'+id);
        await verify(n,m ? 3 : 1);
        console.log(id,'changed pixels and restored them');
    }
    // The inspection uses the current Enhanced resolution even outside
    // the circular crop. Check scanout and the independent ID plane.
    await mode(1);
    for (const n of [797,798,876,982,983]) {
        await seek(n);
        await verify(n,3);
    }
    await seek(876);
    const highPixels = `Array.from(new Uint32Array(el('high').getContext('2d').getImageData(0,0,960,720).data.buffer))`;
    await js(`window.plainHigh=${highPixels}`);
    // The ID plane the renderer returns: 3x, a word a pixel, presented as
    // it came (not packed), and spread over many draws, none of which
    // covers most of the picture.
    await js(`window.idPlanes=[]; window.plainPresent=present;
        present=packet=>{ if (packet.high) idPlanes.push([packet.high.scale,packet.high.size,
            packet.high.data.length]); plainPresent(packet); }`);
    await click('#ids');
    await js('present=plainPresent');
    assert.deepEqual(await js('idPlanes[idPlanes.length-1]'),[3,3,960*720],'3x ID plane');
    assert.equal(await js("el('high').width"),960);
    assert.equal(await js("el('high').height"),720);
    const [colours,top] = await js(`(() => {
        const ids = new Uint32Array(el('high').getContext('2d').getImageData(0,0,960,720).data.buffer);
        const count = new Map();
        for (const id of ids) count.set(id,(count.get(id)||0)+1);
        return [count.size,Math.max(...count.values())/ids.length];
    })()`);
    console.log('3x IDs at 876:',colours,'colours, the largest',(top*100).toFixed(1)+'% of the picture');
    assert.ok(colours>400,'3x ID colours '+colours);
    assert.ok(top<.2,'3x ID largest share '+top);
    // Not the ordinary picture: the IDs share almost none of its pixels.
    const same = await js(`(() => { const ids=${highPixels}; let n=0;
        for (let i=0;i<ids.length;i++) if (ids[i]===plainHigh[i]) n++; return n; })()`);
    assert.ok(same<960*720/20,'3x IDs share '+same+' pixels with the picture');
    await click('#ids');
    await verify(876,3);
    console.log('Enhanced lens boundaries, 3x surround and 3x IDs passed');
    // A renderer error from a request a seek has made obsolete is dropped:
    // no verdict, playback state as it was, and the next seek is drawn.
    await js(`worker.onmessage({data:{serial:serial-1,frame:876,error:'Error: stale'}})`);
    assert.notEqual(await js("el('verdict').textContent"),'Error: stale');
    await seek(982);
    await verify(982,3);
    console.log('A stale renderer error is dropped');
    await click('summary');
    await mode(2);
    await seek(655);
    await verify(655);
    assert.equal(await pixels('high'),expected[2220+655]);
    const [x,y] = await js(`(() => { const r=picture.getBoundingClientRect();
        return [r.x+r.width/2,r.y+r.height/2]; })()`);
    for (const [type,dx] of [['mousePressed',0],['mouseMoved',100],['mouseReleased',100]])
        await send('Input.dispatchMouseEvent',{type,x:x+dx,y,button:'left',clickCount:1});
    assert.ok(await js("+divider.getAttribute('aria-valuenow')") > 57);
    assert.equal(await js('playing'),false);
    await js('split(50)');
    await mode(3);
    await seek(1940);
    await screenshot('desktop');
    await resize(390,844);
    await mode(0);
    await seek(97);
    await click('summary');
    await verify(97);
    for (const m of [1,2,0,3]) {
        await mode(m);
        assert.ok(await js(`document.documentElement.scrollWidth <= 390 &&
            picture.clientWidth >= 360 && Math.abs(picture.clientWidth*.75-picture.clientHeight)<1 &&
            [...document.querySelectorAll('button,input,label,summary')].every(e => {
                const r=e.getBoundingClientRect(); return r.left>=0 && r.right<=390 && r.bottom<=844;
            })`),'390 px layout in mode '+m);
    }
    await mode(3);
    await seek(165);
    await screenshot('phone');
    assert.deepEqual(errors,[]);
    console.log('All modes, compare drag, draw IDs, counters and 390 px layout passed');
    if (process.argv.includes('--playthrough')) {
        await click('summary');
        await resize(1440,960);
        for (const m of [3,0]) {
            await mode(m);
            await seek(0);
            await js(`window.originalPresent=present;
                window.presentCosts=[];
                present=packet=>{
                    const now=performance.now();
                    originalPresent(packet);
                    presentCosts.push([frame,performance.now()-now]);
                };
                window.loopCheck={start:performance.now(),prev:0,shown:1,bad:0,shots:new Set(),timings:[]};
                window.observer=new MutationObserver(() => {
                    const s=window.loopCheck;
                    if (s.elapsed) return;
                    if (s.prev===0) {
                        s.warmup=sample-s.start;
                        s.start=sample;
                    }
                    if (el('verdict').dataset.state!=='ok') s.bad++;
                    if (frame<s.prev) s.elapsed=performance.now()-s.start;
                    else if (frame!==s.prev) s.shown++;
                    s.prev=frame;
                    s.shots.add(shot);
                    s.timings.push([frame,performance.now()-s.start,parseFloat(el('speed').textContent.split(' · ')[1]),ahead.length]);
                });
                observer.observe(el('digest'),{childList:true});
                el('play').click()`);
            for(let i=0;i<200 && !(await js('!!loopCheck.elapsed'));i++) await delay(500);
            await js("play(false);observer.disconnect();present=originalPresent");
            const costs=await js("presentCosts");
            console.log('Peak presentation cost', Math.max(...costs.map(r=>r[1])),
                'ms, lens',Math.max(...costs.filter(r=>r[0]>=798 && r[0]<=982).map(r=>r[1])),'ms');
            const [elapsed,shown,bad,shots,rows]=await js(
                '[loopCheck.elapsed,loopCheck.shown,loopCheck.bad,loopCheck.shots.size,loopCheck.timings]');
            fs.writeFileSync(path.join(out,m===3?'chromium-guided.json':'chromium-1.json'),JSON.stringify(rows));
            console.log('Startup lead',await js('loopCheck.warmup'),'ms');
            if (m===3) {
                for(const [start,end] of [[240,420],[300,360],[567,699],[798,983],[1920,2000]]) {
                    const span=rows[end-2][1]-rows[start-2][1];
                    const minimum=Math.min(...rows.slice(start-1,end-1).map(r=>r[3]));
                    const ms=rows.slice(start-1,end-1).map(r=>r[2]);
                    console.log('Render mean / peak', (ms.reduce((a,b)=>a+b)/ms.length).toFixed(2),Math.max(...ms),'ms');
                    console.log('Beat',start,end-1,((end-start)*1000/span).toFixed(2),'fps, minimum lead',minimum);
                    assert.ok(minimum>0,'render queue emptied at beat '+start);
                }
            }
            console.log('Loop',m,elapsed,'ms, rendered',shown,'of 2220 frames, mismatches',bad);
            assert.equal(shown,2220);
            assert.equal(bad,0);
            assert.equal(shots,10);
            assert.deepEqual(errors,[]);
            assert.ok(Math.abs(elapsed-74000)<300);
        }
    }
}
test().catch(e => { console.error(e); process.exitCode = 1; }).finally(async () => {
    if (browser.exitCode === null) {
        const closed = once(browser,'exit');
        browser.kill();
        await closed;
    }
    fs.rmSync(profile,{recursive:true,force:true});
});
