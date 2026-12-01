"""Klipper's ifs module (from Kiln OS) driving LaneTag Hub on plain Klipper.

Runs mainline Klipper in batch mode with ifs.py, on the host link of the
hub simulator (test/native/sim), which drives two simulated IFS units
(fake_ifs.py). Checks that a Klipper printer with no Flashforge firmware
sees one 8-channel IFS and that commands land on the right unit.

Uses the Klipper test harness of KILN_IFSJacker (emulator/klipper_test):
it is imported at run time, not copied.

    python3 test_hub_klipper.py --klipper ~/kiln-klipper \\
        --ifs-py /path/to/ifs.py \\
        --harness /path/to/KILN_IFSJacker/emulator/klipper_test

ifs.py must be the multi-channel version (kiln-os branch ifs-n-channels).
Linux / WSL only.
"""
import argparse
import os
import shutil
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SIM = os.path.join(HERE, "..", "native", "sim")


class Hub:
    """Two fake_ifs.py units behind the hub simulator, host link at LINK."""

    def __init__(self, h, fake_ifs, speed):
        self.h = h
        self.procs = []
        self.logs = []
        self.seen = []
        units = []
        for i in range(2):
            link = "/tmp/hub_unit%d" % i
            log = os.path.join(h.WORK, "unit%d.log" % i)
            if os.path.lexists(link):
                os.unlink(link)
            self.procs.append(subprocess.Popen(
                [sys.executable, "-u", fake_ifs, "--link", link,
                 "--speed", str(speed), "--log", log],
                stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT))
            units.append(link)
            self.logs.append(log)
            self.seen.append(0)
        for link in units:
            for _ in range(50):
                if os.path.exists(link):
                    break
                time.sleep(.1)
        if os.path.lexists(h.LINK):
            os.unlink(h.LINK)
        self.procs.append(subprocess.Popen(
            [SIM, h.LINK] + units,
            stdout=subprocess.DEVNULL,
            stderr=open(os.path.join(h.WORK, "sim.log"), "w")))
        for _ in range(50):
            if os.path.exists(h.LINK):
                break
            time.sleep(.1)
        time.sleep(.5)

    def unit_log(self):
        """Commands each unit got since the last call, without polls."""
        out = []
        for i, path in enumerate(self.logs):
            try:
                lines = open(path).read().splitlines()
            except OSError:
                lines = []
            new, self.seen[i] = lines[self.seen[i]:], len(lines)
            out.append([c for c in new if c not in ("F13", "F22", "F21")])
        return out

    def stop(self):
        for p in reversed(self.procs):
            p.terminate()
            p.wait()


def run(args, h):
    check, wait_for = h.check, h.wait_for
    print("\n== plain Klipper + ifs.py + LaneTag Hub: 2 IFS units ==")
    hub = Hub(h, args.fake_ifs, args.speed)
    k = h.Klippy(args, "")
    api = k.api
    try:
        check("klippy ready", k.state == "ready", k.state)
        api.gcode("SET_KINEMATIC_POSITION X=100 Y=100 Z=10")
        st = wait_for(lambda: (lambda s: s if s['ifs']['connected'] else
                               None)(api.query("ifs")), 15)
        st = st and st['ifs']
        check("ifs connects through the hub", bool(st))
        if not st:
            return
        check("8 channels from the hub's channel_count",
              st['channel_count'] == 8 and st['board_channels'] == 8,
              "channel_count %s, board_channels %s" % (
                  st['channel_count'], st['board_channels']))
        check("loaded_channels 1-8",
              st['loaded_channels'] == list(range(1, 9)),
              st['loaded_channels'])
        hub.unit_log()

        ok, err, out = api.gcode("T5")
        st = api.query("ifs")['ifs']
        log = hub.unit_log()
        check("T5 loads channel 6", ok and st['channel'] == 6,
              err or "channel %s" % st['channel'])
        check("channel 6 = unit 2 channel 2 on the wire",
              "F24 C2" in log[1] and "F10 C2 L1000 S1200" in log[1],
              "unit 2: %s" % (log[1],))
        check("no move or select on unit 1 (only the F112 broadcast)",
              not any(c.split()[0] in ("F10", "F11", "F24") for c in log[0]),
              log[0])

        seen = set()
        stop = threading.Event()

        def sample():
            while not stop.is_set():
                s = api.query("ifs")['ifs']
                seen.add((s['activity'], s['activity_channel']))
                time.sleep(.05)
        th = threading.Thread(target=sample, daemon=True)
        th.start()
        ok, err, out = api.gcode("T6")
        stop.set()
        th.join()
        acts = {a for a in seen if a[0] in ("loading", "unloading")}
        check("T6 swaps 6 -> 7", ok and api.query("ifs")['ifs']['channel']
              == 7, err)
        check("activity names channels 6 and 7 (state shift)",
              ("unloading", 6) in acts and ("loading", 7) in acts
              and not acts - {("unloading", 6), ("loading", 7)},
              sorted(acts))

        ok, err, out = api.gcode("T8")
        check("T8 refused (8 channels)", not ok, err)
        hub.unit_log()
        ok, err, out = api.gcode("IFS_RETRACT CHANNEL=5 LENGTH=152.3 "
                                 "SPEED=600.5")
        log = hub.unit_log()
        check("channel 5 = unit 2 channel 1, integer L/S",
              ok and "F11 C1 L152 S600" in log[1],
              err or "unit 2: %s" % (log[1],))

        ok, err, out = api.gcode("IFS_EJECT SLOT=8")
        time.sleep(2.)
        st = api.query("ifs")['ifs']
        check("IFS_EJECT SLOT=8 empties channel 8",
              ok and 8 not in st['loaded_channels'],
              err or st['loaded_channels'])

        hub.unit_log()
        ok, err, out = api.gcode("IFS_STOP")
        log = hub.unit_log()
        check("IFS_STOP reaches both units (F112 broadcast)",
              ok and "F112" in log[0] and "F112" in log[1],
              err or "%s / %s" % (log[0], log[1]))
    finally:
        k.stop()
        hub.stop()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--klipper", required=True)
    ap.add_argument("--ifs-py", required=True, help="multi-channel ifs.py")
    ap.add_argument("--harness", required=True,
                    help="KILN_IFSJacker/emulator/klipper_test")
    ap.add_argument("--python", default=sys.executable,
                    help="Python with Klipper's requirements")
    ap.add_argument("--speed", type=float, default=20.)
    args = ap.parse_args()
    harness = os.path.abspath(os.path.expanduser(args.harness))
    args.fake_ifs = os.path.join(os.path.dirname(harness), "fake_ifs.py")
    if not os.path.exists(SIM):
        sys.exit("build the simulator first: make -C ../native sim")
    sys.path.insert(0, harness)
    import test_kiln_jacker as h

    extras = os.path.join(os.path.expanduser(args.klipper), "klippy",
                          "extras")
    links = {"ifs.py": os.path.abspath(os.path.expanduser(args.ifs_py)),
             "kiln_test_probe.py": os.path.join(harness,
                                                "kiln_test_probe.py")}
    for name, target in links.items():
        path = os.path.join(extras, name)
        if os.path.lexists(path):
            os.unlink(path)
        os.symlink(target, path)
    # The harness's probe asks for its plugin's objects too; absent ones
    # just read None.
    shutil.rmtree(h.WORK, ignore_errors=True)
    os.makedirs(os.path.join(h.WORK, "gcodes"))
    open(os.path.join(h.WORK, "variables.cfg"), "w").close()
    try:
        run(args, h)
    finally:
        for name in links:
            os.unlink(os.path.join(extras, name))
    failed = [r for r in h.results if not r[1]]
    print("\n%d checks, %d failed" % (len(h.results), len(failed)))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
