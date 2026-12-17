#!/bin/sh
# Hash raw C scanout before video conversion. Each export gets an independent replay.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
out=$(CDPATH= cd -- "$here/../../build-afterglow" && pwd)
mode=${1:-render}
case "$mode" in
    render|--record|--check|--encode) ;;
    *) echo "usage: $0 [--record|--check|--encode]" >&2; exit 2 ;;
esac

pass() {
    preset=$1
    dir=$2
    if [ "$mode" = --check ]; then dir=-; fi
    "$out/afterglow" "$preset" "$dir" > "$out/hashes-$preset.txt" 2> "$out/peak-$preset.log" ||
        { cat "$out/peak-$preset.log" >&2; return 1; }
    cat "$out/peak-$preset.log"
    if [ "$mode" != --check ]; then
        AFTERGLOW_TIMES=1 "$out/afterglow" "$preset" - > "$out/check-$preset.txt" 2> "$out/timing-$preset.log" ||
            { tail "$out/timing-$preset.log" >&2; return 1; }
        cmp "$out/hashes-$preset.txt" "$out/check-$preset.txt"
    fi
}
if [ "$mode" != --encode ]; then
    mkdir -p "$out/native" "$out/enhanced" "$out/guided"
    pass 1 "$out/native" &
    plain=$!
    pass 3 "$out/enhanced" &
    enhanced=$!
    pass guided "$out/guided" &
    guided=$!
    result=0
    wait "$plain" || result=1
    wait "$enhanced" || result=1
    wait "$guided" || result=1
    [ "$result" = 0 ] || exit 1
    cat "$out/hashes-1.txt" "$out/hashes-3.txt" "$out/hashes-guided.txt" > "$out/expected.txt"
    if [ "$mode" = --record ]; then cp "$out/expected.txt" "$here/expected.txt"; fi
    cmp "$out/expected.txt" "$here/expected.txt"
    echo "All 6660 frames match expected.txt"
    if [ "$mode" = --check ]; then exit 0; fi
fi

video() {
    ffmpeg -v error -y -framerate 30 -i "$out/$1/%03d.png" -frames:v 2220 \
        -vf "${3:-}scale=out_color_matrix=bt709,format=yuv420p" -c:v libx264 -threads 4 \
        -crf 14 -preset fast -colorspace bt709 -color_primaries bt709 -color_trc bt709 \
        -movflags +faststart "$out/$2.mp4"
}
"$here/audio.sh"
video guided reel-video
ffmpeg -v error -y -i "$out/reel-video.mp4" -i "$out/soundtrack.wav" \
    -map 0:v -map 1:a -c:v copy -c:a aac -b:a 192k -movflags +faststart "$out/reel.mp4"
ffmpeg -hide_banner -i "$out/reel.mp4" -vn -af ebur128=peak=true -f null - 2> "$out/aac-loudness.log"
tail -14 "$out/aac-loudness.log"
video native reel-plain 'scale=960:720:flags=neighbor,format=gbrp,'
video enhanced reel-3x

guided="$out/guided/%03d.png"
sheet() {
    ffmpeg -v error -y -framerate 30 -i "$guided" -vf "$1" -frames:v 1 "$out/$2.png"
}
sheet "select='eq(n,610)+eq(n,633)+eq(n,656)',tile=3x1" sweep-floor
sheet "select='not(mod(n,15))',scale=320:240:flags=neighbor,tile=10x15" reel-sheet
# Labels are added to the contact sheet only. The captions are in C.
shots="eq(n,111)+eq(n,210)+eq(n,560)+eq(n,876)+eq(n,1141)"
shots="$shots+eq(n,1470)+eq(n,1630)+eq(n,1812)+eq(n,1940)+eq(n,2092)"
labels=""
i=0
for label in 'A   Neon' 'B   Window' 'C   TV wall' 'D   Bench' 'E   Live VRAM' \
             'F   Push in' 'G   Aurora' 'H   Sunset' 'I   Return' 'J   Last light'; do
    labels="${labels}drawtext=text='$label':enable='eq(n,$i)':fontsize=21:fontcolor=white:x=18:y=18:box=1:boxborderw=6:boxcolor=black@0.8,"
    i=$((i+1))
done
sheet "select='$shots',scale=640:480:flags=neighbor,${labels}tile=5x2" segments
strip="0"
for n in 120 450 750 1020 1260 1560 1740 1754 1860 2070; do
    strip="$strip+between(n,$((n-3)),$((n+2)))"
done
sheet "select='$strip',scale=320:240:flags=neighbor,tile=6x10" boundaries
# A clean diagonal split for README use, with both sides from the same tick.
ffmpeg -v error -y -i "$out/native/1396.png" -i "$out/enhanced/1396.png" \
    -filter_complex "[0:v]scale=960:720:flags=neighbor,format=gbrp[l];[1:v]format=gbrp[r];[l][r]blend=all_expr='if(lt(X+Y/7,530),A,if(lt(X+Y/7,532),245,B))'" \
    -frames:v 1 "$out/banner.png"
