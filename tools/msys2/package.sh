#!/bin/bash
# Assemble the portable package layout of build_windows.sh from the native build. Arg 1: launcher source dir.
set -eu
R="$1"; B="$R/build/native"; D="$R/build/deps"; P="$R/dist/NeoGeoLauncher"
mkdir -p "$P/tools" "$P/src" "$P/third_party/neogeorecomp" "$P/fonts" "$P/tcc" "$P/python"
cp "$B/neogeo-launcher.exe" "$B/m68krecomp.exe" "$B/kof-studio.exe" "$P/"
for dll in $(ldd "$B/neogeo-launcher.exe" "$B/m68krecomp.exe" | awk '/ucrt64/{print $3}' | sort -u); do cp "$dll" "$P/"; done
[ -f /ucrt64/bin/SDL3.dll ] && cp /ucrt64/bin/SDL3.dll "$P/"      # sdl2-compat forwards to SDL3
for dll in $(ldd "$P/SDL3.dll" 2>/dev/null | awk '/ucrt64/{print $3}' | sort -u); do cp "$dll" "$P/"; done
cp "$R/tools/recomp_ngcd.py" "$P/tools/"
cp "$R/src/recomp_rt.h" "$P/src/" && rm -rf "$P/src/rt" && cp -r "$R/src/rt" "$P/src/rt"
rm -rf "$P/third_party/neogeorecomp/include" && cp -r "$R/third_party/neogeorecomp/include" "$P/third_party/neogeorecomp/include"
rm -rf "$P/shaders" && cp -r "$R/third_party/shaders" "$P/shaders"
cp "$R/third_party/fonts/"* "$P/fonts/"
T=$(find "$D/tcc-stage" -name tcc.exe | head -1); TD=$(dirname "$T")
cp "$TD/tcc.exe" "$TD/libtcc.dll" "$P/tcc/" ; cp -r "$TD/include" "$TD/lib" "$P/tcc/"; rm -f "$P/tcc/lib/"*.o
(cd "$P/python" && unzip -oq "$D/python-3.12.10-embed-amd64.zip")
cp "$R/README.md" "$R/docs/MANUAL.md" "$R/docs/STUDIO.md" "$P/"
mkdir -p "$P/music" "$P/assets/kof98/hd"
mkdir -p "$P/assets" && cp -r "$R/assets/kof98" "$P/assets/"
ls "$P"; du -sh "$P"
