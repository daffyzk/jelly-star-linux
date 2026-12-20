#!/usr/bin/env bash
# read-only full dump of the jelly star via mtkclient (stock DA, preloader mode).
# one connection, only read commands: gpt, rl, r. userdata is skipped (encrypted, ~228 GB).
# output: private/dump/mtk (about 11 GB). keep it: it is your only way back to stock Android.
set -u
cd "$(dirname "$0")/.."
out=private/dump/mtk
mkdir -p "$out/parts" "$out/gpt"
cmds="gpt $out/gpt;rl $out/parts --skip userdata;r preloader $out/boot1_lu0.bin --parttype boot1;r preloader $out/boot2_lu1.bin --parttype boot2"
./tools/mtk --stock multi "$cmds"
echo "== mtk exit $?"
( cd "$out" && find . -type f \( -name '*.bin' -o -name '*.img' \) | sort | xargs -r sha256sum > SHA256SUMS )
echo "== all done"
