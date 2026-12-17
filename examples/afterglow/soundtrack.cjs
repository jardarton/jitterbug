// Write interleaved stereo PCM. No audio packages or browser required.
const fs = require('node:fs');
const {rate, renderSecond} = require('./sound.js');
const cues = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));
const seconds = cues.frames / cues.fps;
const data = Buffer.alloc(44 + 4 * rate * seconds);
data.write('RIFF');
data.writeUInt32LE(data.length - 8, 4);
data.write('WAVEfmt ', 8);
data.writeUInt32LE(16, 16);
data.writeUInt16LE(1, 20);
data.writeUInt16LE(2, 22);
data.writeUInt32LE(rate, 24);
data.writeUInt32LE(rate * 4, 28);
data.writeUInt16LE(4, 32);
data.writeUInt16LE(16, 34);
data.write('data', 36);
data.writeUInt32LE(data.length - 44, 40);
let p = 44;
for (let sec = 0; sec < seconds; sec++) {
  const [l,r] = renderSecond(cues, sec);
  for (let i=0; i<rate; ++i) {
    data.writeInt16LE(Math.round(l[i]*32767), p);
    data.writeInt16LE(Math.round(r[i]*32767), p+2);
    p += 4;
  }
}
fs.writeFileSync(process.argv[3], data);
