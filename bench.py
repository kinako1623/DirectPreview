"""PreviewDirect benchmark runner for the PreviewTrial copy of AviUtl2.

Dialogs are reported and closed as they appear.

Runs as a stdio MCP server (no arguments) or once from the command line:
    python bench.py run spec.json        (spec.json or "-" for stdin)
It installs build/PreviewDirect.aux2, opens a project, plays it through the
host's own menu commands (so the window can stay in the background) and
returns the rows the plugin appended to PreviewTrial/bench.csv. It fails instead
if the host logged an error, such as an object it could not load.
"""
import csv, ctypes, json, os, re, shutil, subprocess, sys, threading, time
from ctypes import wintypes

import timing

ROOT = os.path.dirname(os.path.abspath(__file__))
TRIAL = os.environ.get("PREVIEW_TRIAL") or os.path.join(ROOT, "PreviewTrial")
PROJECTS = os.path.join(ROOT, "projects")
EXE = os.path.join(TRIAL, "aviutl2.exe")
CSV = os.path.join(TRIAL, "bench.csv")
FLAG = os.path.join(TRIAL, "PreviewBench.flag")
PLUGIN = os.path.join(TRIAL, "data", "Plugin", "PreviewDirect.aux2")
BUILD = os.path.join(ROOT, "build", "PreviewDirect.aux2")
METER = os.path.join(ROOT, "build", "PreviewMeter.aux2")
METER_CSV = os.path.join(TRIAL, "meter.csv")
LOG = os.path.join(TRIAL, "data", "Log")
PLAY = ["表示", "プレビュー再生", "プレビュー再生・停止"]
STANDARD = ["設定", "プラグイン設定", "AviStudio メイン画面を切り替え"]

user32 = ctypes.WinDLL("user32", use_last_error=True)
user32.GetMenu.restype = wintypes.HMENU
user32.GetSubMenu.restype = wintypes.HMENU
user32.GetSubMenu.argtypes = [wintypes.HMENU, ctypes.c_int]
user32.GetMenuItemCount.argtypes = [wintypes.HMENU]
user32.GetMenuItemID.restype = wintypes.UINT
user32.GetMenuItemID.argtypes = [wintypes.HMENU, ctypes.c_int]
user32.GetMenuStringW.argtypes = [wintypes.HMENU, wintypes.UINT, wintypes.LPWSTR, ctypes.c_int, wintypes.UINT]
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.SendMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.SendMessageTimeoutW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, ctypes.c_void_p, wintypes.UINT, wintypes.UINT, ctypes.c_void_p]
user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
user32.SetWindowPos.argtypes = [wintypes.HWND, wintypes.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.UINT]
WM_COMMAND, WM_CLOSE, WM_INITMENUPOPUP = 0x111, 0x10, 0x117
MF_BYPOSITION = 0x400


def norm(text):
    return " ".join(text.split("\t")[0].replace("&", "").split())


def main_window(pid, timeout=60):
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def visit(hwnd, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(hwnd) and user32.GetMenu(hwnd):
            found.append(hwnd)
        return True

    end = time.time() + timeout
    while time.time() < end:
        found.clear()
        user32.EnumWindows(visit, 0)
        if found:
            return found[0]
        time.sleep(0.25)
    raise RuntimeError("AviUtl2 main window did not appear")


class Dialogs:
    """Reports every dialog of the process on stderr the moment it appears, and presses its first button so that the run goes on."""
    def __init__(self, pid):
        self.pid, self.on, self.seen, self.found = pid, True, set(), []
        self.thread = threading.Thread(target=self.watch, daemon=True)
        self.thread.start()

    def watch(self):
        kind = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

        def name(hwnd):
            buf = ctypes.create_unicode_buffer(256)
            user32.GetClassNameW(hwnd, buf, 256)
            return buf.value

        def text(hwnd):
            buf = ctypes.create_unicode_buffer(4096)
            user32.SendMessageTimeoutW(hwnd, 0xD, 4096, buf, 2, 300, None)  # WM_GETTEXT
            return " ".join(buf.value.split())

        def visit(hwnd, _):
            owner = wintypes.DWORD()
            user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
            if owner.value == self.pid and hwnd not in self.seen and user32.IsWindowVisible(hwnd) and name(hwnd) == "#32770":
                self.seen.add(hwnd)
                children = []
                user32.EnumChildWindows(hwnd, kind(lambda child, _: children.append(child) or True), 0)
                if any(name(c) == "msctls_progress32" for c in children):
                    return True  # shows how far some work is, and its button would cancel it
                buttons = [c for c in children if name(c) == "Button"]
                said = " | ".join(t for t in [text(hwnd)] + [text(c) for c in children if c not in buttons] if t)
                self.found.append(said)
                print("dialog:", said, file=sys.stderr, flush=True)
                if buttons:
                    user32.PostMessageW(buttons[0], 0xF5, 0, 0)  # BM_CLICK
            return True

        while self.on:
            user32.EnumWindows(kind(visit), 0)
            time.sleep(0.1)

    def stop(self):
        self.on = False
        self.thread.join(2)
        return self.found


def command(hwnd, path):
    menu = user32.GetMenu(hwnd)
    for depth, name in enumerate(path):
        # Let the host fill menus it builds on demand.
        user32.SendMessageW(hwnd, WM_INITMENUPOPUP, menu, 0)
        index = None
        for i in range(user32.GetMenuItemCount(menu)):
            buf = ctypes.create_unicode_buffer(256)
            user32.GetMenuStringW(menu, i, buf, 256, MF_BYPOSITION)
            if norm(buf.value) == norm(name):
                index = i
                break
        if index is None:
            raise RuntimeError(f"menu item not found: {' > '.join(path[:depth + 1])}")
        if depth == len(path) - 1:
            item = user32.GetMenuItemID(menu, index)
            if item == 0xFFFFFFFF:
                raise RuntimeError(f"menu path ends at a submenu: {' > '.join(path)}")
            user32.PostMessageW(hwnd, WM_COMMAND, item, 0)
            return
        menu = user32.GetSubMenu(menu, index)


def window_event(hwnd, event):
    action = event["action"]
    if action == "minimize":
        user32.ShowWindow(hwnd, 6)
    elif action == "restore":
        user32.ShowWindow(hwnd, 4)  # SW_SHOWNOACTIVATE
    elif action == "resize":
        user32.SetWindowPos(hwnd, None, 0, 0, int(event["width"]), int(event["height"]), 0x0016)
    elif action == "menu":
        command(hwnd, event["path"])
    else:
        raise ValueError(f"unknown event action: {action}")


def read_rows(path=CSV):
    if not os.path.exists(path):
        return []
    with open(path, newline="", encoding="utf-8") as f:
        return list(csv.DictReader(f))


def numbers(row):
    out = {}
    for key, value in row.items():
        try:
            out[key] = int(value)
        except ValueError:
            try:
                out[key] = float(value)
            except ValueError:
                out[key] = value
    return out


def logs():
    return set(os.listdir(LOG)) if os.path.isdir(LOG) else set()


def check_loaded(old_logs):
    """Raise if the host failed to load an object, effect or media file since old_logs was taken.

    It then plays what is left of the project, so the numbers would look fine but measure something else.
    """
    # The host creates a log only once it has something to write, so no log means no error
    # as long as errors are logged at all (levels 1 to 4).
    with open(os.path.join(TRIAL, "data", "aviutl2.ini"), encoding="utf-8", errors="replace") as f:
        level = re.search(r"^FileLogLevel=(\d+)", f.read(), re.M)
    if level and not 1 <= int(level.group(1)) <= 4:
        raise RuntimeError(f"FileLogLevel={level.group(1)} in data/aviutl2.ini hides load failures; set it to 4")
    errors = []
    for name in sorted(logs() - old_logs):
        with open(os.path.join(LOG, name), encoding="cp932", errors="replace") as f:
            # An entry can span lines; each one starts with its date.
            errors += [" ".join(e.split()) for e in re.split(r"\n(?=\[\d)", f.read()) if "[ERROR]" in e]
    if errors:
        raise RuntimeError(f"the host reported {len(errors)} error(s), nothing was measured:\n" +
                           "\n".join(e[:300] for e in errors[:5]))


def running():
    """True if the PreviewTrial copy (not the user's own AviUtl2) is already open."""
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.OpenProcess.restype = wintypes.HANDLE
    pids = (wintypes.DWORD * 4096)()
    size = wintypes.DWORD()
    ctypes.WinDLL("psapi").EnumProcesses(pids, ctypes.sizeof(pids), ctypes.byref(size))
    target = os.path.normcase(EXE)
    for pid in pids[:size.value // ctypes.sizeof(wintypes.DWORD)]:
        handle = kernel32.OpenProcess(0x1000, False, pid)
        if not handle:
            continue
        buf = ctypes.create_unicode_buffer(32768)
        length = wintypes.DWORD(32768)
        ok = kernel32.QueryFullProcessImageNameW(handle, 0, buf, ctypes.byref(length))
        kernel32.CloseHandle(handle)
        if ok and os.path.normcase(buf.value) == target:
            return True
    return False


def process_cpu_seconds(pid):
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.OpenProcess.restype = wintypes.HANDLE
    handle = kernel32.OpenProcess(0x1000, False, pid)
    times = [wintypes.FILETIME() for _ in range(4)]
    ok = kernel32.GetProcessTimes(handle, *[ctypes.byref(t) for t in times])
    kernel32.CloseHandle(handle)
    if not ok:
        return 0.0
    return sum((t.dwHighDateTime << 32 | t.dwLowDateTime) for t in times[2:]) / 1e7


class THREADENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD), ("th32ThreadID", wintypes.DWORD),
                ("th32OwnerProcessID", wintypes.DWORD), ("tpBasePri", ctypes.c_long),
                ("tpDeltaPri", ctypes.c_long), ("dwFlags", wintypes.DWORD)]


def module_ranges(pid):
    """[(base, size, name)] of the modules loaded in pid."""
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    psapi = ctypes.WinDLL("psapi", use_last_error=True)
    kernel32.OpenProcess.restype = wintypes.HANDLE
    handle = kernel32.OpenProcess(0x0410, False, pid)
    mods = (wintypes.HMODULE * 1024)()
    need = wintypes.DWORD()
    out = []
    if psapi.EnumProcessModulesEx(handle, mods, ctypes.sizeof(mods), ctypes.byref(need), 3):
        class MODULEINFO(ctypes.Structure):
            _fields_ = [("base", ctypes.c_void_p), ("size", wintypes.DWORD), ("entry", ctypes.c_void_p)]
        for m in mods[:need.value // ctypes.sizeof(wintypes.HMODULE)]:
            info = MODULEINFO()
            name = ctypes.create_unicode_buffer(260)
            psapi.GetModuleInformation(handle, ctypes.c_void_p(m), ctypes.byref(info), ctypes.sizeof(info))
            psapi.GetModuleBaseNameW(handle, ctypes.c_void_p(m), name, 260)
            out.append((info.base or 0, info.size, name.value))
    kernel32.CloseHandle(handle)
    return out


def thread_start(tid, modules):
    """Module and offset of a thread's start routine, e.g. aviutl2.exe+0x1234."""
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.OpenThread.restype = wintypes.HANDLE
    handle = kernel32.OpenThread(0x0040, False, tid)
    address = ctypes.c_void_p()
    ctypes.WinDLL("ntdll").NtQueryInformationThread(handle, 9, ctypes.byref(address), ctypes.sizeof(address), None)
    kernel32.CloseHandle(handle)
    a = address.value or 0
    for base, size, name in modules:
        if base <= a < base + size:
            return f"{name}+0x{a - base:x}"
    return hex(a)


def thread_cpu_seconds(pid):
    """{thread id: (CPU seconds, description)} for every thread of pid."""
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    kernel32.OpenThread.restype = wintypes.HANDLE
    snap = kernel32.CreateToolhelp32Snapshot(4, 0)
    entry = THREADENTRY32(dwSize=ctypes.sizeof(THREADENTRY32))
    out = {}
    ok = kernel32.Thread32First(snap, ctypes.byref(entry))
    while ok:
        if entry.th32OwnerProcessID == pid:
            handle = kernel32.OpenThread(0x0800, False, entry.th32ThreadID)
            if handle:
                times = [wintypes.FILETIME() for _ in range(4)]
                name = ctypes.c_wchar_p()
                if kernel32.GetThreadTimes(handle, *[ctypes.byref(t) for t in times]):
                    kernel32.GetThreadDescription(handle, ctypes.byref(name))
                    out[entry.th32ThreadID] = (sum((t.dwHighDateTime << 32 | t.dwLowDateTime) for t in times[2:]) / 1e7,
                                               name.value or "")
                kernel32.CloseHandle(handle)
        ok = kernel32.Thread32Next(snap, ctypes.byref(entry))
    kernel32.CloseHandle(snap)
    return out


class Load:
    """Whole-process CPU use, the busiest threads and GPU utilization while one playback runs."""
    def __init__(self, pid, ui_thread=0):
        self.pid, self.ui = pid, ui_thread
        self.threads = thread_cpu_seconds(pid)
        self.start, self.cpu = time.time(), process_cpu_seconds(pid)
        self.smi = None
        if shutil.which("nvidia-smi"):
            self.smi = subprocess.Popen(["nvidia-smi", "--query-gpu=utilization.gpu,power.draw,clocks.gr", "--format=csv,noheader,nounits",
                                         "-lms", "100"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                        stdin=subprocess.DEVNULL, text=True)

    def finish(self):
        wall = max(time.time() - self.start, 1e-6)
        out = {"proc_cpu_cores": round((process_cpu_seconds(self.pid) - self.cpu) / wall, 3)}
        busy = sorted(((cpu - self.threads.get(tid, (0.0, ""))[0], tid, name)
                       for tid, (cpu, name) in thread_cpu_seconds(self.pid).items()), reverse=True)[:4]
        modules = module_ranges(self.pid)
        out["busiest_threads"] = [{"tid": tid, "ui": tid == self.ui, "name": name, "start": thread_start(tid, modules),
                                   "cores": round(d / wall, 3)} for d, tid, name in busy]
        if self.smi:
            self.smi.terminate()
            readings = list(csv.reader(self.smi.communicate()[0].splitlines(), skipinitialspace=True))
            samples = [int(r[0]) for r in readings if r and r[0].isdigit()]
            if samples:
                out.update(gpu_util_pct=round(sum(samples) / len(samples), 1), gpu_util_max=max(samples))
            for i, key in ((1, "power_w"), (2, "gpu_mhz")):
                values = [float(r[i]) for r in readings if len(r)>i and r[i].replace(".", "", 1).isdigit()]
                if values:
                    out[key] = round(sum(values) / len(values), 1)
        return out


def play_once(hwnd, play, timeout, path=CSV, pid=None):
    options = {"seed": 1, "recover": 1}
    options.update(play.get("options", {}))
    with open(FLAG, "w", encoding="ascii") as f:
        f.writelines(f"{k}={int(bool(v))}\n" for k, v in options.items())
    for menu in play.get("before", []):
        command(hwnd, menu)
        time.sleep(0.5)
    before = len(read_rows(path))
    load = Load(pid, user32.GetWindowThreadProcessId(hwnd, None)) if pid else None
    start = time.time()
    command(hwnd, PLAY)
    events = sorted(play.get("events", []), key=lambda e: e["at"])
    row = None
    while time.time() - start < timeout:
        while events and time.time() - start >= events[0]["at"]:
            window_event(hwnd, events.pop(0))
        if len(read_rows(path)) > before:
            time.sleep(0.3)
            row = numbers(read_rows(path)[before])
            break
        time.sleep(0.05)
    if row is None:
        command(hwnd, PLAY)  # stop a playback that did not end by itself
        time.sleep(1)
        rows = read_rows(path)
        if len(rows) <= before:
            if load:
                load.finish()
            raise RuntimeError("no benchmark row was written; is the preview panel in auto zoom and the project loaded?")
        row = dict(numbers(rows[before]), timed_out=True)
    if load:
        row.update(load.finish())
    if path == CSV:
        row.update(timing.collect(TRIAL, options))
    return row


def run(project, plays, standard=True, plugin=BUILD, timeout=120, settle=3, meter=False):
    """Launch the trial AviUtl2 with project, play each entry of plays, close it."""
    if running():
        raise RuntimeError("the PreviewTrial aviutl2.exe is already running; close it first")
    if not os.path.isabs(project):
        ours = os.path.join(PROJECTS, project)
        project = ours if os.path.exists(ours) else os.path.join(TRIAL, project)
    if not os.path.exists(project):
        raise FileNotFoundError(project)
    if meter:  # measure the host alone: the counting-only plugin takes the trusted file name
        plugin = METER
    if plugin:
        shutil.copyfile(plugin, PLUGIN)
    old_logs = logs()
    # Keep the host off this process's stdio, which carries the MCP stream.
    proc = subprocess.Popen([EXE, project], cwd=TRIAL, stdin=subprocess.DEVNULL,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    results = []
    dialogs = Dialogs(proc.pid)
    try:
        hwnd = main_window(proc.pid)
        time.sleep(settle)
        check_loaded(old_logs)
        if dialogs.found:
            raise RuntimeError("the host showed a dialog, nothing was measured: " + "; ".join(dialogs.found))
        if standard and os.path.exists(os.path.join(TRIAL, "data", "Plugin", "AviStudio.aux2")):
            command(hwnd, STANDARD)
            time.sleep(1.5)
        for play in plays:
            row = play_once(hwnd, play, timeout, METER_CSV if meter else CSV, proc.pid)
            check_loaded(old_logs)  # media and scripts can also fail while playing
            row["label"] = play.get("label", "")
            results.append(row)
            time.sleep(play.get("pause", 1.0))
        user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
        proc.wait(timeout=20)
    finally:
        dialogs.stop()
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=20)  # the next run starts by checking that this one is gone
    return {"project": os.path.basename(project), "rows": results, "dialogs": dialogs.found}


TOOL = {
    "name": "run",
    "description": "Launch the PreviewTrial AviUtl2 with a project, install build/PreviewDirect.aux2, play the project "
                   "once per entry of plays through the host's menu (window stays in the background), then close it. "
                   "Returns one bench.csv row per play: fps, displayed, startup_ms, bytes (CPU readback), mapped, "
                   "peak_shared, seeded, dropped, missed, failure, gpu_ms/gpu_frames.",
    "inputSchema": {
        "type": "object",
        "required": ["project", "plays"],
        "properties": {
            "project": {"type": "string", "description": "Project file name in projects or PreviewTrial, e.g. Orbit-6K60.aup2"},
            "standard": {"type": "boolean", "default": True, "description": "Switch AviStudio to the standard screen after launch"},
            "plugin": {"type": "string", "description": "aux2 to install; default build/PreviewDirect.aux2, empty to keep the installed one"},
            "timeout": {"type": "number", "default": 120},
            "meter": {"type": "boolean", "default": False,
                      "description": "Run without PreviewDirect: install the counting-only PreviewMeter in its place and "
                                     "return meter.csv rows (displayed, fps) counted at the same call sites"},
            "plays": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "label": {"type": "string"},
                        "options": {"type": "object", "description": "direct, figures, texts, outlines, patterns, tags, ahead, blocks, stills, wait, seed, recover, clock (fills gpu_ms, off by default), commands (GPU and CPU time by D3D11 command, off by default), counts (pixels, threads and vertices by command instead of time, off by default), trace (when each frame is drawn, finished by the GPU and shown, off by default): 0 or 1"},
                        "before": {"type": "array", "items": {"type": "array", "items": {"type": "string"}},
                                   "description": "Menu paths to run before playing, e.g. [[\"編集\",\"キャッシュを破棄\"]]"},
                        "events": {"type": "array", "items": {"type": "object"},
                                   "description": "{at: seconds after start, action: minimize|restore|resize|menu, width, height, path}"},
                        "pause": {"type": "number", "default": 1.0},
                    },
                },
            },
        },
    },
}


def serve():
    out = sys.stdout
    for line in sys.stdin:
        if not line.strip():
            continue
        msg = json.loads(line)
        mid, method = msg.get("id"), msg.get("method")
        if method == "initialize":
            version = msg.get("params", {}).get("protocolVersion", "2025-06-18")
            result = {"protocolVersion": version, "capabilities": {"tools": {}},
                      "serverInfo": {"name": "previewdirect-bench", "version": "0.1.0"}}
        elif method == "tools/list":
            result = {"tools": [TOOL]}
        elif method == "tools/call":
            try:
                data = run(**msg["params"].get("arguments", {}))
                result = {"content": [{"type": "text", "text": json.dumps(data, ensure_ascii=False)}]}
            except Exception as e:  # report to the client instead of dropping the connection
                result = {"content": [{"type": "text", "text": f"{type(e).__name__}: {e}"}], "isError": True}
        elif mid is None:
            continue
        else:
            out.write(json.dumps({"jsonrpc": "2.0", "id": mid, "error": {"code": -32601, "message": method}}) + "\n")
            out.flush()
            continue
        out.write(json.dumps({"jsonrpc": "2.0", "id": mid, "result": result}, ensure_ascii=False) + "\n")
        out.flush()


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stdin.reconfigure(encoding="utf-8")
    if len(sys.argv) >= 3 and sys.argv[1] == "run":
        spec = json.load(sys.stdin if sys.argv[2] == "-" else open(sys.argv[2], encoding="utf-8"))
        print(json.dumps(run(**spec), ensure_ascii=False, indent=1))
    else:
        serve()
