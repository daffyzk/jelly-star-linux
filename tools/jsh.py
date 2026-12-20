#!/usr/bin/env python3
# run a shell command on the phone over the stage A telnet shell and print its output.
# usage: jsh.py '<command>' [timeout_seconds]
# stdlib only (telnetlib is gone from python 3.13), refuses every telnet option.
import socket
import sys
import time

HOST, PORT = "172.16.42.1", 23
IAC, DONT, DO, WONT, WILL, SB, SE = 255, 254, 253, 252, 251, 250, 240
MARK = "__JSH_DONE__"


def strip_telnet(buf, sock):
    out, i = bytearray(), 0
    while i < len(buf):
        b = buf[i]
        if b != IAC:
            out.append(b)
            i += 1
            continue
        if i + 1 >= len(buf):
            break
        cmd = buf[i + 1]
        if cmd in (DO, DONT, WILL, WONT) and i + 2 < len(buf):
            opt = buf[i + 2]
            if cmd == DO:
                sock.sendall(bytes([IAC, WONT, opt]))
            elif cmd == WILL:
                sock.sendall(bytes([IAC, DONT, opt]))
            i += 3
        elif cmd == SB:
            end = buf.find(bytes([IAC, SE]), i)
            i = len(buf) if end < 0 else end + 2
        else:
            i += 2
    return bytes(out)


def main():
    cmd = sys.argv[1]
    timeout = float(sys.argv[2]) if len(sys.argv) > 2 else 30
    s = socket.create_connection((HOST, PORT), timeout=5)
    s.settimeout(0.5)
    time.sleep(0.5)
    try:
        strip_telnet(s.recv(65536), s)
    except socket.timeout:
        pass
    # disable echo so the output is just the command's output
    # markers are split in the sent text so the terminal echo never contains them
    s.sendall(f"stty -echo 2>/dev/null; echo __JSH_''BEGIN__; {cmd}; echo __JSH_''DONE__\n".encode())
    data, deadline = b"", time.time() + timeout
    while time.time() < deadline:
        try:
            chunk = s.recv(65536)
        except socket.timeout:
            continue
        if not chunk:
            break
        data += strip_telnet(chunk, s)
        if (MARK + "\r\n").encode() in data or data.rstrip().endswith(MARK.encode()):
            break
    s.close()
    text = data.decode(errors="replace").replace("\r\n", "\n")
    if "__JSH_BEGIN__\n" in text:
        text = text.split("__JSH_BEGIN__\n", 1)[1]
    text = text.split(MARK, 1)[0]
    print(text.rstrip())


if __name__ == "__main__":
    main()
