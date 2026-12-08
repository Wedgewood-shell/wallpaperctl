#!/usr/bin/env bash
# Analyze a song with the C engine and render its visualizer video.
# usage: render-song.sh AUDIO NAME   ->  build/videos/NAME/NAME-visualizer.mp4
set -euo pipefail
script=$(realpath "${BASH_SOURCE[0]}")
root=$(cd "$(dirname "$script")/../../../../../.." && pwd)
audio=$1 name=$2 out="$root/build/videos/$name"
mkdir -p "$out"
"$root/build/crystal-analyze" --json "$out/engine.json" "$audio" "$out/music.txt"
"$root/build/crystallize-music" --render-video "$out/music.txt" 1920 1080 60 2>"$out/render.log" |
    ffmpeg -v error -y -f rawvideo -pix_fmt rgba -s 1920x1080 -r 60 -i - -i "$audio" -map 0:v -map 1:a \
        -vf vflip -c:v libx264 -preset medium -crf 18 -pix_fmt yuv420p -movflags +faststart \
        -c:a aac -b:a 256k -shortest "$out/$name-visualizer.mp4"
tail -1 "$out/render.log"
echo "$out/$name-visualizer.mp4"
