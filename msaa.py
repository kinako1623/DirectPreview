"""Proxy-Heavy at several MultiSampleCount values, without the plugin and with PreviewDirect (proxy off).
Restores the original aviutl2.ini value afterwards."""
import json, os, re, shutil, sys
import bench

INI = os.path.join(bench.TRIAL, "data", "aviutl2.ini")
project = "Proxy-Heavy.aup2"
counts = sys.argv[1:] or ["8", "4", "1"]
if os.path.exists(bench.CSV):  # the CSV columns changed; keep the earlier rows apart
    shutil.move(bench.CSV, bench.CSV.replace(".csv", "-before-load.csv"))
with open(INI, encoding="utf-8") as f:
    original = f.read()
match = re.search(r"^MultiSampleCount=(\d+)$", original, re.M)
assert match, "MultiSampleCount not found in aviutl2.ini"
out = {"original": match.group(1)}
plays = [{"label": f"run{i}", "options": {"proxy": 0}} for i in range(1, 4)]
try:
    for count in counts:
        with open(INI, "w", encoding="utf-8") as f:
            f.write(original.replace(match.group(0), f"MultiSampleCount={count}"))
        out[count] = {"none": bench.run(project, plays, meter=True)["rows"], "off": bench.run(project, plays)["rows"]}
        for mode, rows in out[count].items():
            print(count, mode, " | ".join(
                f"{r['displayed']} {r['fps']:.2f}fps cpu{r['proc_cpu_cores']} gpu{r.get('gpu_util_pct')}%"
                + (f" task{r['task_ms']/max(r['tasks'],1):.2f}ms cpu{r['task_cpu_ms']/max(r['tasks'],1):.2f}ms" if 'tasks' in r else "")
                for r in rows), flush=True)
finally:
    with open(INI, encoding="utf-8") as f:
        now = f.read()
    with open(INI, "w", encoding="utf-8") as f:
        f.write(re.sub(r"^MultiSampleCount=\d+$", match.group(0), now, flags=re.M))
json.dump(out, open("msaa.out.json", "w", encoding="utf-8"), ensure_ascii=False, indent=1)
