#!/bin/sh
# Lays a package out as SXL does before it runs a plugin: the zip on a "card", and in RAM every folder made anew,
# plugin.json and the library copied, every other file a link to the card. Also puts sample folders on the card.
#   sh stage_sxl.sh <zip> <work folder>   prints the library's path
set -eu
ZIP=$(realpath "$1"); W=$2; rm -rf "$W"; mkdir -p "$W/card/SXL/VST2 Plugins" "$W/ram"; W=$(realpath "$W")
python3 -m zipfile -e "$ZIP" "$W/card/SXL/VST2 Plugins"
F=$(ls "$W/card/SXL/VST2 Plugins"); P="$W/card/SXL/VST2 Plugins/$F"; R="$W/ram/$F"
(cd "$P" && find . -type d) | while read -r d; do mkdir -p "$R/$d"; done
(cd "$P" && find . -type f ! -name plugin.json ! -name '*.so') | while read -r p; do ln -s "$P/$p" "$R/$p"; done
cp "$P/plugin.json" "$P"/*.so "$R/"
B="$P/data/Breaks"
mkdir -p "$W/card/Samples/Kit/Deep" "$W/card/Samples/Empty"
for i in 1 2 3 4 5 6 7 8 9 10; do cp "$B/Demo A 170.wav" "$W/card/Samples/Kit/Kit $((i + 10)).wav"; done
cp "$B/Demo C 174.wav" "$W/card/Samples/Kit/Deep/Only One.wav"
printf 'not a wav at all, just text' > "$W/card/Samples/Broken.wav"
ls "$R"/*.so
