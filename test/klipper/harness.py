"""Klipper in batch mode for the tests: a test printer (printer.cfg), G-code
in through a FIFO, results and status out through hub_test_probe.py."""
import json
import os
import subprocess
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
WORK = os.path.expanduser("~/lanetag_hub_test")
LINK = "/tmp/ifs"
PROBE_OBJECTS = "ifs, print_stats, idle_timeout"

results = []

def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("%s  %s%s" % ("PASS" if ok else "FAIL", name,
                        "  (%s)" % (detail,) if detail else ""), flush=True)
    return ok

class Api:
    """Klipper in batch mode, driven like its API: G-code goes into the
    input FIFO wrapped in TEST_RUN (hub_test_probe.py), results come back
    in results.jsonl, status from status.json."""
    def __init__(self, writer):
        self.writer = writer
        self.next_id = 0
        self.lock = threading.Lock()
        self.results = os.path.join(WORK, "results.jsonl")
        self.status = os.path.join(WORK, "status.json")
        self.seen = 0
    def _result(self, rid, timeout):
        end = time.time() + timeout
        while time.time() < end:
            if os.path.exists(self.results):
                for line in open(self.results).read().splitlines():
                    r = json.loads(line)
                    if r['id'] == rid:
                        return r
            time.sleep(.05)
        raise TimeoutError("no result for TEST_RUN %s" % (rid,))
    def gcode(self, script, timeout=180.):
        """Run G-code lines in order, stopping at the first error; returns
        (ok, error message, output lines)."""
        out = []
        with self.lock:
            for line in [l for l in script.split("\n") if l.strip()]:
                self.next_id += 1
                rid = str(self.next_id)
                os.write(self.writer, ('TEST_RUN ID=%s CMD="%s"\n' % (
                    rid, line.replace('"', "'"))).encode())
                r = self._result(rid, timeout)
                out += r['output']
                if not r['ok']:
                    return False, r['error'], out
        time.sleep(.15)          # the next status.json
        return True, "", out
    def query(self, *objects):
        for i in range(20):
            try:
                st = json.load(open(self.status))['status']
                break
            except (OSError, ValueError):
                time.sleep(.05)
        return {o: st.get(o) for o in objects}

class Klippy:
    def __init__(self, args, cfg_extra):
        cfg = open(os.path.join(HERE, "printer.cfg")).read().replace(
            "/tmp/lanetag_hub_test", WORK) + cfg_extra
        cfg += "\n[hub_test_probe]\ndir: %s\nobjects: %s\n" % (
            WORK, PROBE_OBJECTS)
        self.cfg = os.path.join(WORK, "printer.cfg")
        open(self.cfg, "w").write(cfg)
        for name in ("results.jsonl", "status.json"):
            if os.path.exists(os.path.join(WORK, name)):
                os.unlink(os.path.join(WORK, name))
        self.fifo = os.path.join(WORK, "input.fifo")
        if os.path.exists(self.fifo):
            os.unlink(self.fifo)
        os.mkfifo(self.fifo)
        self.log = os.path.join(WORK, "klippy.log")
        k = os.path.expanduser(args.klipper)
        # Keep the batch input open (EOF ends klippy); klippy opens it
        # without blocking, so it must have a writer before it starts
        self.writer = os.open(self.fifo, os.O_RDWR)
        self.proc = subprocess.Popen(
            [args.python, os.path.join(k, "klippy", "klippy.py"), self.cfg,
             "-i", self.fifo, "-o", os.path.join(WORK, "out.serial"),
             "-d", os.path.join(k, "out", "klipper.dict"), "-l", self.log],
            stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        self.api = Api(self.writer)
        status = os.path.join(WORK, "status.json")
        for i in range(100):
            if os.path.exists(status) or self.proc.poll() is not None:
                break
            time.sleep(.1)
        self.state = "ready" if os.path.exists(status) else "not ready"
    def stop(self):
        try:
            os.close(self.writer)
        except OSError:
            pass
        try:
            self.proc.wait(10)
        except subprocess.TimeoutExpired:
            self.proc.kill()

def wait_for(fn, timeout, step=.25):
    end = time.time() + timeout
    while time.time() < end:
        v = fn()
        if v:
            return v
        time.sleep(step)
    return fn()
