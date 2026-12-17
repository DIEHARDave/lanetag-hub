#!/bin/sh
# Install Klipper's IFS module (ifs.py, from Kiln OS) for LaneTag Hub on a
# Klipper printer, and AFC's IFS unit (AFC_IFS.py) when AFC is installed:
# links them into Klipper's extras so a `git pull` here updates them.
# Usage: ./install.sh [path to klipper, default ~/klipper]
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
KLIPPER=${1:-$HOME/klipper}
EXTRAS="$KLIPPER/klippy/extras"
EXCLUDE="$KLIPPER/.git/info/exclude"
if [ ! -d "$EXTRAS" ]; then
    echo "No Klipper at $KLIPPER (give its path as the first argument)" >&2
    exit 1
fi

# link <file>: links $HERE/<file> into Klipper's extras unless a file of
# that name is there that is not ours (Kiln OS ships its own ifs.py, AFC
# may ship its own AFC_IFS.py one day).
link() {
    if [ -e "$EXTRAS/$1" ] && [ ! -L "$EXTRAS/$1" ]; then
        echo "$EXTRAS/$1 exists and is not ours; not touching it" >&2
        return 1
    fi
    ln -sf "$HERE/$1" "$EXTRAS/$1"
    # Klipper's update manager flags untracked files in its tree as "dirty"
    if [ -f "$EXCLUDE" ] && ! grep -qx "klippy/extras/$1" "$EXCLUDE"; then
        echo "klippy/extras/$1" >> "$EXCLUDE"
    fi
    echo "Linked $EXTRAS/$1 -> $HERE/$1"
}

link ifs.py || exit 1
# AFC's IFS unit: only where AFC is installed (its AFC.py is in extras).
if [ -e "$EXTRAS/AFC.py" ]; then
    link AFC_IFS.py || echo "AFC's own AFC_IFS.py stays." >&2
else
    echo "AFC is not installed: AFC_IFS.py not linked (run this again after installing AFC)."
fi
echo "Add an [ifs] section (and the AFC IFS unit, if you use AFC; see"
echo "klipper/README.md), then restart Klipper."
