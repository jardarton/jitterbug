#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
out=$(CDPATH= cd -- "$here/../../build-afterglow" && pwd)
"$out/afterglow" cues > "$out/cues.json"
node "$here/soundtrack.cjs" "$out/cues.json" "$out/soundtrack.wav"
node "$here/soundtrack.cjs" "$out/cues.json" "$out/soundtrack-check.wav"
cmp "$out/soundtrack.wav" "$out/soundtrack-check.wav"
sha256sum "$out/soundtrack.wav" "$out/soundtrack-check.wav" > "$out/audio.sha256"
cat "$out/audio.sha256"
ffmpeg -hide_banner -i "$out/soundtrack.wav" -af ebur128=peak=true -f null - 2> "$out/loudness.log"
tail -14 "$out/loudness.log"
ffmpeg -v error -y -i "$out/soundtrack.wav" -lavfi \
    'showspectrumpic=s=1800x780:legend=1:color=viridis:scale=log:fscale=log:win_func=hann' \
    -frames:v 1 "$out/spectrogram.png"
