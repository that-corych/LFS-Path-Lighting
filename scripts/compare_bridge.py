"""Summarize saved LFS runs. Use one fixed replay/quality/HSF setting per folder."""
import argparse
import math
import re
from collections import defaultdict
from pathlib import Path
from statistics import median


def summarize(run):
    records = defaultdict(list)
    for line in (run / "LfsPathLighting.log").read_text(errors="replace").splitlines():
        kind = line.partition(" ")[0]
        if kind not in ("bridge", "live", "presented"):
            continue
        fields = dict(re.findall(r"(\w+)=([^ ]+)", line))
        for name, value in fields.items():
            if name.endswith("_ms") and float(value)>=0:
                records[(kind, name)].append(float(value))
        if kind == "bridge" and fields.get("mode") == "1":
            records[("rr", "resets")].append(int(fields["reset"]))
    print(run)
    for (kind, name), values in sorted(records.items()):
        if kind == "rr":
            print(f"  RR history resets in logged frames: {sum(values)}/{len(values)}")
            continue
        values.sort()
        p95 = values[math.ceil(0.95 * len(values)) - 1]
        print(f"  {kind:9} {name:16} n={len(values):5} "
              f"median={median(values):7.2f} p95={p95:7.2f} max={values[-1]:7.2f}")
    hsf = run / "HSF.log"
    if not hsf.is_file():
        print("  HSF.log missing")
        return
    log = hsf.read_text(errors="replace")
    samples = re.findall(r"DLSS-G presenter: real ([\d.]+)/s, shown ([\d.]+)/s .*?generating (yes|no)", log)
    if samples:
        real, shown, generating = zip(*samples)
        print(f"  HSF samples={len(samples)}, generating yes={generating.count('yes')}, "
              f"no={generating.count('no')}, median real={median(map(float, real)):.1f}, "
              f"median shown={median(map(float, shown)):.1f} FPS")
    else:
        print("  No HSF presenter samples")
    trips = [line for line in log.splitlines() if re.search(r"GPU guard: \d+ GPU waits over", line)]
    print(f"  HSF GPU guard trips={len(trips)}")
    for line in trips:
        print(f"    {line}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", type=Path, nargs="+")
    for directory in parser.parse_args().runs:
        summarize(directory)
