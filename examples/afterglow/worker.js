// The only WebAssembly instance lives here. The UI can present queued
// frames on schedule while this single thread draws the expensive sweeps.
let engine;
// Most 3x3 cells are uniform, including everything outside the lens.
// Zero escapes a literal nine-pixel cell. Switch to raw once packing
// would no longer save memory.
const packed = new Uint32Array(960*720 + 10);
// The module's memory as it is now. Any call into the module may grow it
// (the first Draw IDs frame allocates its ID plane), which detaches the
// buffer views were made on, or with threads leaves them short; so views
// are made only after a pass's last call, from the memory itself where the
// module exports it (wasmMemory), else from HEAPU8, which the module
// renews when it grows.
const memory = () => (engine.wasmMemory || engine.HEAPU8).buffer;
// Startup failures carry no serial; a frame's failure carries its request's.
Afterglow().then(m => {
  m._afterglow_prepare();
  engine = m;
  postMessage({ready:true, threads:self.afterglowThreads || 1});
}).catch(e => postMessage({error:String(e)}));

function pass(frame, flags, s, verify) {
  const start = performance.now();
  const ptr = engine._render(frame,flags,s);
  if (!ptr) throw Error('Render failed at ' + frame);
  const ms = performance.now() - start;
  const guided = !!(flags & 128);
  const size = guided ? 3 : s;
  const digest = verify ? BigInt.asUintN(64,engine._afterglow_hash(ptr,size))
      .toString(16).padStart(16,'0') : null;
  const idsAt = flags & 64 ? engine._afterglow_ids() : 0;
  if ((flags & 64) && !idsAt) throw Error('Draw IDs failed at ' + frame);
  const records = engine._afterglow_records(), prims = engine._afterglow_primitives();
  // No calls into the module from here on.
  const buffer = memory();
  let data, scale = size;
  if (flags & 64) {
    const ids = new Uint32Array(buffer,idsAt,320*240*scale*scale);
    data = new Uint32Array(ids.length);
    for (let i = 0; i < ids.length; ++i) {
      const h = Math.imul(ids[i],0x9e3779b1);
      data[i] = 0xff000000 | ((h ^ h>>>16) & 0xffffff);
    }
  } else {
    const rgba = new Uint32Array(buffer,ptr,320*240*size*size);
    if (guided) {
      let i = 0;
      outer: for (let y=0; y<720; y+=3) {
        for (let j=y*960; j<(y+1)*960; j+=3) {
          const c = rgba[j];
          if (c && c===rgba[j+1] && c===rgba[j+2] && c===rgba[j+960] && c===rgba[j+961] &&
              c===rgba[j+962] && c===rgba[j+1920] && c===rgba[j+1921] && c===rgba[j+1922]) {
            packed[i++] = c;
          } else {
            packed[i++] = 0;
            for (let k=j; k<=j+1920; k+=960) {
              packed[i++] = rgba[k];
              packed[i++] = rgba[k+1];
              packed[i++] = rgba[k+2];
            }
          }
          if (i >= rgba.length) break outer;
        }
      }
      if (i < rgba.length) {
        data = packed.slice(0,i);
        scale = 1;
      }
    }
    if (scale === size) data = rgba.slice();
  }
  return {digest,scale,size,ms,data,records,prims};
}

onmessage = ({data:{serial,frame,mode,flags}}) => {
  try {
    const low = mode !== 1 && pass(frame,mode === 2 ? flags & ~20 : flags,1,true);
    const high = (mode === 1 || mode === 2) && pass(frame,flags,3,mode === 1);
    postMessage({serial,frame,mode,flags,low,high},[low,high].filter(Boolean).map(p=>p.data.buffer));
  } catch (e) { postMessage({serial,frame,error:String(e)}); }
};
