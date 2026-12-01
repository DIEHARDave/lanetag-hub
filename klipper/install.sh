#!/bin/sh
# Install Klipper's IFS module (ifs.py, from Kiln OS) for LaneTag Hub on a
# Klipper printer: links it into Klipper's extras so a `git pull` here
# updates it. Usage: ./install.sh [path to klipper, default ~/klipper]
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
KLIPPER=${1:-$HOME/klipper}
EXTRAS="$KLIPPER/klippy/extras"
if [ ! -d "$EXTRAS" ]; then
    echo "No Klipper at $KLIPPER (give its path as the first argument)" >&2
    exit 1
fi
if [ -e "$EXTRAS/ifs.py" ] && [ ! -L "$EXTRAS/ifs.py" ]; then
    echo "$EXTRAS/ifs.py exists and is not ours (Kiln OS?); not touching it" >&2
    exit 1
fi
ln -sf "$HERE/ifs.py" "$EXTRAS/ifs.py"
# Klipper's update manager flags untracked files in its tree as "dirty"
EXCLUDE="$KLIPPER/.git/info/exclude"
if [ -f "$EXCLUDE" ] && ! grep -qx "klippy/extras/ifs.py" "$EXCLUDE"; then
    echo "klippy/extras/ifs.py" >> "$EXCLUDE"
fi
echo "Linked $EXTRAS/ifs.py -> $HERE/ifs.py"
echo "Add an [ifs] section (see klipper/README.md) and restart Klipper."
