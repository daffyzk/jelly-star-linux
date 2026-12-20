#!/usr/bin/env bash
# copy a small local file to the phone's /tmp over the telnet shell (base64 chunks), verify sha256.
# usage: jpush.sh <local_file> [remote_name]
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
f=$1; name=${2:-$(basename "$f")}
sum=$(sha256sum "$f" | cut -d' ' -f1)
python3 "$here/jsh.py" "rm -f /tmp/$name.b64" 10 >/dev/null
for chunk in $(base64 -w0 "$f" | fold -w 1000); do
	python3 "$here/jsh.py" "echo -n '$chunk' >> /tmp/$name.b64" 10 >/dev/null
done
python3 "$here/jsh.py" "base64 -d /tmp/$name.b64 > /tmp/$name && rm /tmp/$name.b64 && chmod +x /tmp/$name && sha256sum /tmp/$name" 10 | grep -q "$sum" && echo "/tmp/$name ok" || { echo "/tmp/$name hash mismatch" >&2; exit 1; }
