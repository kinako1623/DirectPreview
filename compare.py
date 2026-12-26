"""Compare the host alone and with the plugin on the same projects with bench.run."""
import json, sys
import bench

out = {}
for project in sys.argv[1:] or ["Proxy-Heavy.aup2", "Orbit-6K60.aup2"]:
    plays = lambda options: [{"label": f"run{i}", "options": options} for i in range(1, 5)]
    out[project] = {
        "none": bench.run(project, plays({}), meter=True)["rows"],
        "plugin": bench.run(project, plays({}))["rows"],
    }
    for mode, rows in out[project].items():
        print(project, mode, " ".join(f"{r['displayed']}/{r['fps']:.2f}" for r in rows), flush=True)
json.dump(out, open("compare.out.json", "w", encoding="utf-8"), ensure_ascii=False, indent=1)
