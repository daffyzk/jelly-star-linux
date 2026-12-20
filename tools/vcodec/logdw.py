#!/usr/bin/env python3
# minimal stand-in for android logd: receive liblog datagrams on /dev/socket/logdw and print them.
# android log packet: u8 log_id, u16 tid, u32 sec, u32 nsec, then u8 prio, tag\0, msg\0
import os, socket, struct, sys
path = '/dev/socket/logdw'
os.makedirs('/dev/socket', exist_ok=True)
try:
    os.unlink(path)
except FileNotFoundError:
    pass
s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
s.bind(path)
os.chmod(path, 0o666)
prios = 'xxVDIWEF'
while True:
    d = s.recv(65536)
    if len(d) < 12:
        continue
    _, tid, sec, nsec = struct.unpack_from('<BHII', d, 0)
    body = d[11:]
    if not body:
        continue
    prio = body[0]
    parts = body[1:].split(b'\0')
    tag = parts[0].decode(errors='replace')
    msg = parts[1].decode(errors='replace') if len(parts) > 1 else ''
    print('%s %s/%s(%d): %s' % (sec, prios[prio] if prio < 8 else '?', tag, tid, msg.rstrip()), flush=True)
