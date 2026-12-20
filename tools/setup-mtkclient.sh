#!/usr/bin/env bash
# fetch mtkclient (github.com/bkerler/mtkclient, GPL-3.0) at the commit this port was tested
# with, into third_party/, with its own python venv. used for the full backup (dump-all.sh) and
# for recovery when fastboot cannot be reached.
# also needed on the host: the udev rules from mtkclient's Setup/Linux folder (see its README).
set -euo pipefail
top=$(cd "$(dirname "$0")/.." && pwd)
tp=$top/third_party
commit=f591dcffa90684ea6e6973c373dd06a8a0a5c640
mkdir -p "$tp"
[ -d "$tp/mtkclient/.git" ] || git clone https://github.com/bkerler/mtkclient.git "$tp/mtkclient"
git -C "$tp/mtkclient" fetch --quiet origin "$commit" 2>/dev/null || true
git -C "$tp/mtkclient" checkout --quiet "$commit"
[ -d "$tp/mtkclient-venv" ] || python3 -m venv "$tp/mtkclient-venv"
"$tp/mtkclient-venv/bin/pip" install --quiet -r "$tp/mtkclient/requirements.txt"
echo "mtkclient ready: tools/mtk"
