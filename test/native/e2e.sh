#!/bin/sh
# End to end: two simulated IFS units (fake_ifs.py) behind the sim, driven
# like a host would. Usage: make sim && ./e2e.sh
set -e
EMU=$(cd "$(dirname "$0")" && pwd)
D=$(mktemp -d)
python3 "$EMU/fake_ifs.py" --link $D/ifs0 >/dev/null 2>&1 & P0=$!
python3 "$EMU/fake_ifs.py" --link $D/ifs1 >/dev/null 2>&1 & P1=$!
trap 'kill $P0 $P1 $PS 2>/dev/null; rm -rf $D' EXIT
while [ ! -e $D/ifs0 ] || [ ! -e $D/ifs1 ]; do sleep 0.1; done
./sim $D/host $D/ifs0 $D/ifs1 2>/dev/null & PS=$!
while [ ! -e $D/host ]; do sleep 0.1; done
python3 - $D/host <<'PY'
import os, sys, termios, time, tty, select
fd = os.open(sys.argv[1], os.O_RDWR | os.O_NOCTTY); tty.setraw(fd)
def ask(cmd):
    os.write(fd, (cmd + "\r\n").encode()); out = b""; end = time.time() + 1
    while time.time() < end:
        if select.select([fd], [], [], 0.05)[0]: out += os.read(fd, 512); end = time.time() + 0.05
    return out.decode().strip()
for c in ["Z2", "F13", "F24 C6", "F10 C6 L90 S300", "F13", "F112", "F21", "F10 C9"]:
    print(f"{c:18} -> {ask(c)!r}")
PY
