// The worker and Node call the same random-access, one-second synthesizer.
// Filter histories settle over a private 125 ms lead-in. Randomness is keyed
// by absolute sample or drip slot, so seeking never changes the waveform.
'use strict';
const rate = 48000;
const turn = 2 * Math.PI;
function noise(i) {
  let n = Math.imul(i ^ (i >>> 16), 0x7feb352d);
  n = Math.imul(n ^ (n >>> 15), 0x846ca68b);
  return ((n ^ (n >>> 16)) | 0) / 2147483648;
}
function smooth(u) {
  u = Math.max(0, Math.min(1, u));
  return u * u * (3 - 2 * u);
}
function air() {
  let hiss = 0, rain = 0, pane = 0, body = 0, bass = 0, wind = 0;
  return (n, outside, shower, room, rush, snow) => {
    // Cascaded one-poles. Through glass, trade the 6 kHz patter for
    // the same rain heard through a roughly 600 Hz low-pass.
    hiss += .55 * (n - hiss);
    rain += .52 * (hiss - rain);
    pane += .076 * (rain - pane);
    body += .025 * (pane - body);
    bass += .006 * (body - bass);
    wind += .003 * (bass - wind);
    return shower * (outside * (.33 * (rain - pane) + .58 * (pane - body)) +
                     (.48 + .46 * outside) * (pane - bass)) +
           room * (.84 * (body - bass) + 1.4 * (bass - wind)) +
           rush * (1.5 * (body - wind) + .52 * (pane - body)) +
           snow * (.19 * (n - rain) + .62 * (hiss - body));
  };
}
function renderSecond(c, second) {
  const left = new Float32Array(rate), right = new Float32Array(rate);
  const airL = air(), airR = air();
  const samples = rate / c.fps;
  const {sin, exp, abs, floor, tanh} = Math;
  const strike = c.strike / c.fps, interval = c.interval / c.fps;
  const through = c.through / c.fps, pull = c.pull / c.fps;
  const off = c.off / c.fps, end = c.title / c.fps;
  let gate = 0, bank = 0, strikeNoise = 0;
  for (let i = -rate / 8; i < rate; ++i) {
    const sample = second * rate + i, t = sample / rate;
    if (sample < 0 || t >= end) continue;
    const f = floor(sample / samples), u = (sample % samples) / samples;
    const a = c.controls[f], b = c.controls[f+1];
    const outside = (a[0] + u * (b[0] - a[0])) * .001;
    const pan = (a[3] + u * (b[3] - a[3])) * .001;
    // A 2 ms electrical attack keeps the actual CLUT edges click-free.
    bank += .011 * (a[1] * .001 - bank);
    gate += .011 * (a[2] * .001 - gate);
    const tube = smooth((t - through + .7) / 1.1) * smooth((pull + .65 - t) / 1.1);
    const room = (1 - outside) * (1 - .53 * tube);
    const shower = (.94 + .095 * sin(1.31*t) + .068 * sin(2.67*t + .9)) * (1 - .55*tube);
    const rush = exp(-7 * (t-through)**2) + exp(-6 * (t-pull)**2);
    const burst = f >= c.retune[0] && f < c.retune[1] ? c.retune :
                  f >= c.static[0] && f < c.static[1] ? c.static : null;
    const snow = burst ? (burst === c.retune ? .37 : .53) *
      smooth((t - burst[0]/c.fps)*230) * smooth((burst[1]/c.fps - t)*60) *
      (.89 + .11 * sin(turn * 59.94 * t)) : 0;
    const nl = noise(2*sample), nr = noise(2*sample+1);
    strikeNoise += .48 * (nl - strikeNoise);
    let l = airL(nl, outside, shower, room, rush, snow);
    let r = airR(nr, outside, shower, room, rush, snow);

    // A few larger drops hit the sill. Each has a short rising bubble
    // resonance and a sharper impact, at a different stereo position.
    const slot = floor(t * 4), key = slot * 71;
    const age = t - slot * .25 - .083 * (noise(key+1) + 1);
    if (age >= 0 && age < .08 && noise(key+2) > -.06) {
      const pitch = 1080 + 530 * noise(key+3);
      const drop = (.15 + .85 * outside) * (.105 + .043 * noise(key+4)) *
        smooth(age * 1000) * smooth((.08 - age) * 250) *
        (sin(turn * age * (pitch + 5600 * age)) * exp(-80 * age) +
         .87 * (nl + nr) * exp(-440 * age));
      l += drop * (1 - .86 * noise(key+5));
      r += drop * (1 + .86 * noise(key+5));
    }
    // Mains and rectifier harmonics. The failing tube adds a rougher edge
    // on the right of the sign. The rest of the transformer keeps running.
    const phase = turn * 50 * t;
    let buzz = (.09 + .91 * outside) *
      (bank * (.053*sin(phase) + .051*sin(2*phase) + .021*sin(4*phase)) +
       gate * (.031*sin(6*phase) + .016*sin(10*phase) + .011*sin(14*phase) +
               .012 * nl * abs(sin(phase))));
    const ignition = t - strike, letter = floor(ignition / interval);
    if (letter >= 0 && letter < 6) {
      const dt = ignition - letter * interval;
      buzz += smooth(dt * 920) *
        (.29 * (strikeNoise + .55*sin(turn * (1810 + 67*letter)*dt)) * exp(-195*dt) +
         .094 * sin(phase*8) * exp(-19*dt));
    }
    l += buzz * (1 - pan);
    r += buzz * (1 + pan);

    // Slow fan beating, a very low line whistle, then the relay and
    // collapsing flyback. The line oscillator bends continuously at cutoff.
    const dt = Math.max(0, t - off);
    const fan = room * (.049*sin(phase*2+.4) + .033*sin(turn*99.41*t) +
                       .025*sin(turn*150.3*t) + .017*sin(turn*200*t+.1));
    // Keep the flyback just audible without a steady piercing line.
    const whine = (.00047 * room + .00065 * smooth(t-off+1)) *
        sin(turn * (15734*t - 8700*dt*dt) + .55*sin(2.3*t)) * exp(-7 * dt);
    const relay = smooth(dt * 1200) * (
        .39 * (strikeNoise + .65*sin(turn*2430*dt)) * exp(-225*dt) +
        .25 * sin(turn*390*dt) * exp(-64*dt) +
        .018 * sin(turn * (3220*dt - 2030*dt*dt)) * exp(-6*dt));
    const mono = fan + whine + relay;
    const gain = .84 * smooth(t*4) * smooth((end-t)/1.32);
    if (i >= 0) {
      left[i] = .81 * tanh(gain * (l + mono) / .81);
      right[i] = .81 * tanh(gain * (r + mono) / .81);
    }
  }
  return [left, right];
}

if (typeof module !== 'undefined') module.exports = {rate, renderSecond};
else self.onmessage = ({data:{cues, second}}) => {
  if (cues) {
    self.timeline = cues;
    return;
  }
  const [l,r] = renderSecond(self.timeline, second);
  postMessage({second, l, r}, [l.buffer,r.buffer]);
};
