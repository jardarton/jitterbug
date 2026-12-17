// One audio clock for Guided and manual playback. The renderer owns the
// timeline. Never let an old source play through a seek or a buffering pause.
const cues = JSON.parse(el('cues').textContent);
const seconds = cues.frames / cues.fps;
const soundButton = el('sound');
let audible = false, audioContext, synth, synthesizing = false;
let audioStart, audioBus, nextSecond;
const chunks = new Array(seconds);
try { audible = localStorage.getItem('afterglow.sound') === 'on'; } catch {}
function showSound() {
  soundButton.setAttribute('aria-pressed', String(audible));
  soundButton.title = audible ? (audioContext ? 'Mute' : 'Sound enabled on first interaction') : 'Enable sound';
}
showSound();
function renderAudio() {
  if (!synth || synthesizing) return;
  // Prioritize the new playhead after a seek. Never block on a full reel.
  for (let i=0; i<seconds; i++) {
    const second = (Math.floor(frame/cues.fps) + i) % seconds;
    if (chunks[second]) continue;
    synthesizing = true;
    synth.postMessage({second});
    return;
  }
  synth.terminate();
  synth = null;
}
function silence() {
  if (!audioBus) return;
  const bus = audioBus;
  const now = audioContext.currentTime;
  bus.gain.cancelScheduledValues(now);
  bus.gain.setTargetAtTime(0,now,.002);
  setTimeout(()=>bus.disconnect(),20);
  audioBus = null;
  audioStart = undefined;
}
function syncAudio() {
  if (!audible || !playing || reserve || pending || document.hidden ||
      audioContext?.state !== 'running') return silence();
  const now = audioContext.currentTime;
  // Follow the fractional frame clock, capped at the next frame on stalls.
  const pictureTime = frame/cues.fps;
  const clock = (performance.now()-origin)/1000 % seconds;
  const t = Math.min(pictureTime + 1/cues.fps, Math.max(pictureTime,clock));
  if (audioBus && Math.abs(now-audioStart-t) > .040) silence();
  if (!audioBus) {
    nextSecond = Math.floor(t);
    if (!chunks[nextSecond]) return;
    audioBus = audioContext.createGain();
    audioBus.gain.setValueAtTime(0,now);
    audioBus.gain.linearRampToValueAtTime(1,now+.005);
    audioBus.connect(audioContext.destination);
    audioStart = now-t;
  }
  // Start adjacent chunks on the same sample clock, including across loop zero.
  while (nextSecond < t + .85 && chunks[nextSecond % seconds]) {
    const source = audioContext.createBufferSource();
    source.buffer = chunks[nextSecond % seconds];
    source.connect(audioBus);
    const when = audioStart + nextSecond++;
    if (when+1 > now) source.start(Math.max(now,when),Math.max(0,now-when));
  }
}
function unlock(event) {
  if (!event.isTrusted || !audible) return;
  if (!audioContext) {
    audioContext = new AudioContext();
    const url = URL.createObjectURL(new Blob([el('synth').textContent],{type:'text/javascript'}));
    synth = new Worker(url);
    synth.postMessage({cues});
    synth.onmessage = ({data:{second,l,r}}) => {
      URL.revokeObjectURL(url);
      const chunk = audioContext.createBuffer(2,l.length,l.length);
      chunk.copyToChannel(l,0);
      chunk.copyToChannel(r,1);
      chunks[second] = chunk;
      synthesizing = false;
      renderAudio();
      syncAudio();
    };
    renderAudio();
  }
  if (audioContext.state !== 'running') audioContext.resume().then(syncAudio);
  showSound();
}
soundButton.onclick = event => {
  audible = !audible;
  try { localStorage.setItem('afterglow.sound', audible ? 'on' : 'off'); } catch {}
  if (audible) unlock(event);
  else silence();
  showSound();
};
for (const type of ['pointerdown','keydown']) document.addEventListener(type, event => {
  if (!soundButton.contains(event.target)) unlock(event);
});
document.addEventListener('visibilitychange',syncAudio);
