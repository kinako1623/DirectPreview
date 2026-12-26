"""Reads what the options commands, counts and trace of bench.py leave behind.

    python timing.py FOLDER     prints commands.csv and trace.csv of that folder
"""
import bisect, csv, os, statistics, sys


def commands(path, most=12):
    """The costliest kinds of D3D11 command, per frame."""
    with open(path, encoding="utf-8", newline="") as f:
        rows = [{k: v if k == "command" else round(float(v), 3) for k, v in r.items()} for r in csv.DictReader(f)]
    key = "gpu_ms" if any(r["gpu_ms"] for r in rows) else None
    rows.sort(key=lambda r: -(r[key] if key else r["pixels"] + r["threads"]))
    total = {k: round(sum(r[k] for r in rows), 3) for k in ("calls", "gpu_ms", "cpu_ms", "pixels", "threads")}
    return {"per_frame": total, "commands": [{k: v for k, v in r.items() if v} for r in rows[:most]]}


def spread(values):
    if not values:
        return None
    values = sorted(values)
    return {"median": round(statistics.median(values), 2), "p90": round(values[int(len(values) * .9)], 2) if len(values) > 1 else round(values[0], 2),
            "max": round(values[-1], 2), "sum": round(sum(values), 1)}


def trace(path):
    """Whether frames wait for the GPU, for Present or in the queue, and how many were never shown. Times in ms."""
    with open(path, encoding="utf-8", newline="") as f:
        events = [(float(r["ms"]), r["event"], int(r["frame"]), float(r["value"])) for r in csv.DictReader(f)]
    open_, spans, at = {}, {"read": [], "present": [], "picture": [], "update": [], "show": []}, {"read_end": {}, "gpu_done": {}, "show_begin": {}}
    pair = {"read_begin": "read", "present_begin": "present", "picture_wait": "picture", "update_begin": "update", "show_begin": "show"}
    ends = {"read_end": "read", "present_end": "present", "picture_ready": "picture", "update_end": "update", "show_end": "show"}
    for ms, what, frame, _ in events:
        if what in pair:
            open_[pair[what]] = ms
        elif what in ends and ends[what] in open_:
            spans[ends[what]].append(ms - open_.pop(ends[what]))
        if what in at:
            at[what][frame] = ms
    done = sorted(at["gpu_done"].values())
    sent = sorted(ms for f, ms in at["read_end"].items() if f in at["gpu_done"])
    return {
        "frames_drawn": len(at["read_end"]), "frames_shown": len(at["show_begin"]),
        "never_shown": len(at["read_end"].keys() - at["show_begin"].keys()),
        "gpu_frames_behind_max": max((i + 1 - bisect.bisect(done, ms) for i, ms in enumerate(sent)), default=0),
        "gpu_done_after_read_end": spread([max(0, at["gpu_done"][f] - ms) for f, ms in at["read_end"].items() if f in at["gpu_done"]]),
        "read": spread(spans["read"]), "present": spread(spans["present"]), "picture_wait": spread(spans["picture"]),
        "update": spread(spans["update"]), "show": spread(spans["show"]),
    }


def collect(folder, options):
    """The results a playback with these options left in folder."""
    out = {}
    if options.get("commands") or options.get("counts"):
        out["commands"] = commands(os.path.join(folder, "commands.csv"))
    if options.get("trace"):
        out["trace"] = trace(os.path.join(folder, "trace.csv"))
    return out


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    for name, read in (("commands.csv", commands), ("trace.csv", trace)):
        path = os.path.join(sys.argv[1], name)
        if os.path.exists(path):
            result = read(path)
            for row in result.pop("commands", []):
                print("  ".join(f"{k} {v}" for k, v in row.items()))
            print(name, result)
