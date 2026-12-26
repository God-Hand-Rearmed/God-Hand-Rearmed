"""The Android test build's fights: made on the PC, played on the handheld, read on the PC.

    python -I tools/android/measure.py prepare <folder for the handheld's GHR> <case> [<case> ...]
    python -I tools/android/measure.py report <the handheld's GHR/results> [...]

prepare unpacks recorded cases into measure/<name>.test / .state / .pad / .env: scripts KAMITE_TEST plays with play's own
code (a replay hashes and reads back every picture, so it doesn't measure play). TestActivity lists them as Measure buttons.
report reads each run's frame times (PS2X_FRAME_TIMES) and thread times (KAMITE_THREAD_TIMES: android_platform.cpp).
"""

import collections
import csv
import itertools
import re
import statistics
import sys
from pathlib import Path

SETTLE = 3.0  # seconds after the state loaded that are left out
TAIL = 1.0  # and at the end: the window closing
FIELDS = 59.94  # the PS2's vblanks a second


def sections(path):
    data = path.read_bytes()
    if not data.startswith(b"KAMITE-CASE 1\n"):
        raise SystemExit(f"{path.name}: not a case file")
    at, found = 14, {}
    while at < len(data):
        eol = data.index(b"\n", at)
        line = data[at:eol].decode()
        at = eol + 1
        if line == "end":
            break
        _, name, size = line.split(" ")
        found[name] = data[at : at + int(size)]
        at += int(size) + 1
    return found


def pad_seconds(pad):
    """The recording's length: a line of hex a poll, 60 polls a second."""
    return sum(1 for line in pad.decode(errors="replace").splitlines() if re.fullmatch(r"[0-9A-Fa-f ]{64,}", line.strip())) / 60.0


def prepare(out, cases):
    folder = Path(out) / "measure"
    folder.mkdir(parents=True, exist_ok=True)
    for case in map(Path, cases):
        parts = sections(case)
        name = re.sub(r"[^A-Za-z0-9]+", "_", case.stem)[:40]
        seconds = pad_seconds(parts["pad"])
        if not seconds:
            raise SystemExit(f"{case.name}: no pad polls read")
        (folder / f"{name}.state").write_bytes(parts["state"])
        (folder / f"{name}.pad").write_bytes(parts["pad"])
        # the recorder's settings, but those of its machine; the button's own (rate, resolution, API) win over these
        env = [line[4:] for line in parts["meta"].decode(errors="replace").splitlines()
               if line.startswith("env.") and "=" in line and not line.startswith("env.PS2X_WINDOW_SIZE")]
        (folder / f"{name}.env").write_text("\n".join(env) + "\n", encoding="utf-8", newline="\n")
        # relative paths: against the play folder (test_mode.cpp readScript); no fps60 line: KAMITE_FPS60 says it
        (folder / f"{name}.test").write_text(
            f"mode = play\nstate = measure/{name}.state\ninput = measure/{name}.pad\ncsv = results/{name}.csv\n"
            f"frames = {int(seconds * 30)}\n", encoding="utf-8", newline="\n")
        print(f"{name}: {seconds:.1f} s")


def rows(path):
    with open(path, newline="", encoding="utf-8", errors="replace") as f:
        return [r for r in csv.DictReader(f) if None not in r.values()]  # a last line cut short by the process's end


def percentile(values, share):
    return values[min(len(values) - 1, int(len(values) * share))]


def run_report(frames_path):
    seconds = None
    name = frames_path.name.split(".")[0]
    script = frames_path.parent.parent / "measure" / f"{name}.test"
    if script.exists():
        seconds = int(re.search(r"^frames = (\d+)", script.read_text(encoding="utf-8"), re.MULTILINE).group(1)) / 30.0
    frames = [(float(r["seconds"]), int(r["field"]), float(r["present_ms"])) for r in rows(frames_path)]
    end = frames[-1][0] - TAIL
    # the fight is the run's last `seconds` (slower when the device can't keep up: then the part before it is not in this)
    begin = max(frames[0][0], frames[-1][0] - (seconds or 20.0) + SETTLE)
    # a turn of the window's loop that waited its 20 ms out brought no picture (renderer.cpp Present), so it is no frame
    shown = [f for f in frames if begin <= f[0] <= end and not 20.0 <= f[2] < 22.0]
    if len(shown) < 30:
        return f"{frames_path.name}: too few pictures ({len(shown)})\n"
    span = shown[-1][0] - shown[0][0]
    gaps = sorted((b[0] - a[0]) * 1000.0 for a, b in itertools.pairwise(shown))
    text = [frames_path.name.removesuffix(".frames.csv")]
    text.append(f"  game speed {100.0 * (shown[-1][1] - shown[0][1]) / span / FIELDS:6.1f} %   pictures a second {len(gaps) / span:5.1f}"
                f"   over {span:.0f} s")
    text.append(f"  between pictures: median {statistics.median(gaps):.1f} ms, slowest 1% from {percentile(gaps, 0.99):.1f}, "
                f"longest {gaps[-1]:.1f}, over 25 ms {100.0 * sum(g > 25.0 for g in gaps) / len(gaps):.1f} %")
    threads_path = frames_path.with_name(frames_path.name.replace(".frames.csv", ".threads.csv"))
    if threads_path.exists():
        samples = collections.defaultdict(dict)
        names = {}
        cores = collections.defaultdict(collections.Counter)  # thread name -> the cores it was seen on
        clocks = collections.defaultdict(list)  # a group of cores -> (seconds, MHz)
        for r in rows(threads_path):
            if r["tid"] == "clock":
                clocks[r["name"]].append((float(r["seconds"]), float(r["cpu_ms"])))
                continue
            if r.get("core"):
                cores[r["name"]][int(r["core"])] += 1
            samples[float(r["seconds"])][r["tid"]] = float(r["cpu_ms"])
            names[r["tid"]] = r["name"]
        times = sorted(samples)
        inside = [t for t in times if times[-1] - span <= t <= times[-1] - TAIL]
        if len(inside) > 1:
            first, last = samples[inside[0]], samples[inside[-1]]
            used = collections.Counter()
            for tid, value in last.items():
                used[names[tid]] += (value - first.get(tid, 0.0)) / (inside[-1] - inside[0])  # ms of CPU a second
            text.append(f"  CPU, % of one core: all {sum(used.values()) / 10.0:.0f}; " +
                        ", ".join(f"{n} {v / 10.0:.0f}" for n, v in used.most_common(9) if v >= 5.0))
            for group, seen in sorted(clocks.items(), key=lambda c: int(c[0].split()[0])):
                mhz = sorted(m for t, m in seen if inside[0] <= t <= inside[-1])
                if mhz:
                    text.append(f"  cores {group}: median {statistics.median(mhz):.0f} MHz, {mhz[0]:.0f} to {mhz[-1]:.0f}")
            for thread in ("GameThread", "IOPThread", "VUThread", "GIFThread", "RenderThread"):
                if cores[thread]:
                    total = sum(cores[thread].values())
                    text.append(f"  {thread} on core " + ", ".join(f"{c} {100 * n // total} %" for c, n in cores[thread].most_common(4)))
    return "\n".join(text) + "\n"


def main(argv):
    if len(argv) >= 3 and argv[0] == "prepare":
        prepare(argv[1], argv[2:])
    elif len(argv) >= 2 and argv[0] == "report":
        for folder in map(Path, argv[1:]):
            for path in sorted(folder.glob("*.frames.csv")):
                print(run_report(path))
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
