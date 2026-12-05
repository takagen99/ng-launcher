#!/bin/bash
# Build TinyCC (pinned commit used by neogeo-launcher's Windows package) natively. Arg 1: deps dir.
set -eu
D="$1"; mkdir -p "$D"; cd "$D"
[ -d tinycc ] || git clone -q https://repo.or.cz/tinycc.git tinycc
cd tinycc && git checkout -q 79ba9908 && git clean -qfdx
./configure --prefix=/ --config-predefs=no --config-bcheck=no --config-backtrace=no > ../tcc-config.log 2>&1
make -j8 > ../tcc-build.log 2>&1 || { tail -20 ../tcc-build.log; exit 1; }
rm -rf ../tcc-stage && make install DESTDIR="$D/tcc-stage" >> ../tcc-build.log 2>&1
find ../tcc-stage -maxdepth 2 | head -20
