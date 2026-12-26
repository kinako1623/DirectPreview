"""Model files with and without kept vertices (the option models): speed and unscaled pictures.

    python modelcheck.py speed [scene...]     every scene, 3 plays each with models=0 and models=1 and the host alone
    python modelcheck.py pixels [scene...]    needs visual.cmd first (check/now/PreviewDirect.aux2)
PREVIEW_TRIAL selects another copy of AviUtl2. The models and projects are made in its folder "models".
"""
import glob, json, math, os, statistics, struct, sys, zlib
import bench

OUT = os.path.join(bench.TRIAL, "models")


def png(path, w=64, h=64):
    rows = b"".join(b"\0" + b"".join(bytes(((x * 4) & 255, (y * 4) & 255, 255 * ((x // 8 + y // 8) & 1), 255)) for x in range(w)) for y in range(h))
    chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def sphere(name, triangles, parts):
    """parts: a list of (material, with uv, with normals), each a ball of its share of the triangles."""
    path = os.path.join(OUT, name + ".obj")
    if os.path.exists(path):
        return path
    side = max(3, round(math.sqrt(triangles / len(parts) / 2)))
    with open(path, "w", encoding="ascii") as f:
        f.write("mtllib balls.mtl\n")
        base = 1
        for p, (material, uv, normal) in enumerate(parts):
            cx = (p - (len(parts) - 1) / 2) * 2.6  # the host draws a model at 100 times its size
            f.write(f"usemtl {material}\n")
            for i in range(side + 1):
                for j in range(side + 1):
                    a, b = math.pi * i / side, 2 * math.pi * j / side
                    n = (math.sin(a) * math.cos(b), math.cos(a), math.sin(a) * math.sin(b))
                    f.write(f"v {n[0] * 1.2 + cx:.6f} {n[1] * 1.2:.6f} {n[2] * 1.2:.6f}\nvt {j / side:.5f} {i / side:.5f}\nvn {n[0]:.5f} {n[1]:.5f} {n[2]:.5f}\n")
            at = lambda i, j: base + i * (side + 1) + j
            ref = lambda k: f"{k}/{k}/{k}" if uv and normal else f"{k}/{k}" if uv else f"{k}//{k}" if normal else str(k)
            for i in range(side):
                for j in range(side):
                    a, b, c, d = at(i, j), at(i, j + 1), at(i + 1, j + 1), at(i + 1, j)
                    f.write(f"f {ref(a)} {ref(b)} {ref(c)}\nf {ref(a)} {ref(c)} {ref(d)}\n")
            base += (side + 1) ** 2
    return path


DRAW = "X={x}\nY={y}\nZ={z}\n中心X=0.00\n中心Y=0.00\n中心Z=0.00\nX軸回転=20.00\nY軸回転=0.00,180.00,直線移動,0\nZ軸回転=0.00\n拡大率=100.000\n縦横比=0.000\n透明度={alpha}\n合成モード={mode}\n"


def draw(x=0, y=0, z=0, alpha="0.00", mode="通常"):
    return "標準描画", DRAW.format(x=x, y=y, z=z, alpha=alpha, mode=mode)


def model(path, *effects):
    return [("モデルファイル", f"ファイル={path}\n座標系を調整=0\n"), *effects]


def camera(*lights):
    return [("カメラ制御", "X=200.00\nY=-300.00\nZ=-1024.00\nGroup=1\n目標X=0.00\n目標Y=0.00\n目標Z=0.00\nGroup2=1\n目標レイヤー=0\n焦点レイヤー=0\n"
             "傾き=0.00\n深度ぼけ=0.00\n視野角=0.00\n対象レイヤー数=0\n"), *lights]


def light(shadow, turn=30):
    return "平行光源(カメラ制御)", f"緯度=-25.00\n経度={turn}.00\n傾き=0.00\n明るさ=60.00\n色=ffffff\n影を付ける={shadow}\n影の範囲=20000\n"


def figure(size, *effects):
    return [("図形", f"図形の種類=四角形\nサイズ={size}\n縦横比=0.00\nライン幅=4000\n色=808080\n角を丸くする=0\n"), *effects]


def project(name, objects, child=(), frames=240):
    path = os.path.join(OUT, name + ".aup2")
    head = lambda scene: (f"[scene.{scene}]\nscene={scene}\nname={name}{scene}\nvideo.width=1920\nvideo.height=1080\n"
            "video.rate=60\nvideo.scale=1\naudio.rate=48000\ncursor.frame=0\ndisplay.frame=0\ndisplay.layer=0\ndisplay.zoom=10000\ndisplay.order=0\ndisplay.camera=\n")
    text = "[project]\nversion=2012200\ndisplay.scene=0\n" + head(0)
    for i, effects in enumerate([*objects, *child]):
        if child and i == len(objects):
            text += head(1)
        text += f"[{i}]\nlayer={i if i < len(objects) else i - len(objects)}\n{'scene=1' + chr(10) if i >= len(objects) else ''}frame=0,{frames - 1}\n"
        for j, (effect, items) in enumerate(effects):
            text += f"[{i}.{j}]\neffect.name={effect}\n{items}"
    with open(path, "w", encoding="utf-8", newline="\r\n") as f:
        f.write(text)
    return path


def scenes():
    os.makedirs(OUT, exist_ok=True)
    png(os.path.join(OUT, "ball.png"))
    with open(os.path.join(OUT, "balls.mtl"), "w", encoding="ascii") as f:
        f.write("newmtl picture\nKd 1 1 1\nmap_Kd ball.png\nnewmtl red\nKd 0.9 0.2 0.1\nnewmtl glass\nKd 0.1 0.5 0.9\nd 0.5\nnewmtl unused\nKd 1 1 1\n")
    kinds = [("picture", True, True), ("red", False, True), ("glass", False, False), ("picture", True, False)]
    small, mid, big = (sphere(f"balls{n}", n, kinds) for n in (1000, 10000, 100000))
    huge = sphere("ball500000", 500000, kinds[:1])
    whole = sphere("full100000", 100000, [("picture", True, True), ("red", True, True), ("glass", True, True)])
    floor = figure(1600, draw(0, 0, 400))
    particle = "パーティクル出力", "出力頻度=20.0\n出力速度=60.0\n生存時間=2.0\n"
    return {
        "plain1k": project("plain1k", [model(small, draw())]),
        "plain10k": project("plain10k", [model(mid, draw())]),
        "plain100k": project("plain100k", [model(big, draw())]),
        "plain500k": project("plain500k", [model(huge, draw())]),
        "ten10k": project("ten10k", [model(mid, draw((i % 5 - 2) * 300, (i // 5) * 500 - 250, i * 10)) for i in range(10)]),
        "camera": project("camera", [camera(), floor, model(big, draw())]),
        "light": project("light", [camera(light(0)), floor, model(big, draw())]),
        "shadow": project("shadow", [camera(light(1), light(1, -40)), floor, model(big, draw())]),
        "blend": project("blend", [floor, model(mid, draw(alpha="35.00", mode="加算")), model(mid, draw(0, 200, alpha="60.00"))]),
        "filter": project("filter", [camera(light(1)), floor, model(mid, ("座標", "X=0.00,200.00,直線移動,0\nY=50.00\nZ=0.00\n"), draw())]),
        # Builds before 2.1.22 cannot read faces without a uv or a normal.
        "full": project("full", [camera(light(1), light(1, -40)), floor, model(whole, draw())]),
        "nested": project("nested", [floor, *([("シーン", "再生位置=0.000,0.000,再生範囲,0\n再生速度=100.00\nシーン=1\nループ再生=0\n"), draw(x, 0, x)] for x in (-300, 300))],
                          [camera(light(1)), floor, model(whole, draw())]),
        "particle": project("particle", [model(small, particle)]),
    }


def speed(names):
    out = {}
    for name in names:
        path = PROJECTS[name]
        plays = [{"label": f"models{k}", "options": {"models": k}, "pause": 0.5} for _ in range(3) for k in (0, 1)]
        rows = {"host": bench.run(path, [{"pause": 0.5}] * 3, meter=True)["rows"]}
        for r in bench.run(path, plays)["rows"]:
            rows.setdefault(r["label"], []).append(r)
        out[name] = rows
        middle = lambda label, value: statistics.median(value(r) for r in rows[label])
        print(name, "host", f"{middle('host', lambda r: r['fps']):.1f} fps", *(
            f"| {k} {middle(k, lambda r: r['fps']):.1f} fps {middle(k, lambda r: r['task_ms'] / max(r['tasks'], 1)):.2f} ms cpu {middle(k, lambda r: r['task_cpu_ms'] / max(r['tasks'], 1)):.2f} ms"
            for k in ("models0", "models1")), "failure", max(r["failure"] for k in ("models0", "models1") for r in rows[k]), flush=True)
    return out


def pixels(names):
    plugin = os.path.join(bench.ROOT, "check", "now", "PreviewDirect.aux2")
    ok = True
    for name in names:
        shots = {}
        for label, options in (("off", {"models": 0}), ("on", {"models": 1}), ("off again", {"models": 0})):
            for f in glob.glob(os.path.join(bench.TRIAL, "check-*.rgba")):
                os.remove(f)
            bench.run(PROJECTS[name], [{"options": {"verify": 1, "wait": 1, **options}}], plugin=plugin)
            shots[label] = {}
            for f in glob.glob(os.path.join(bench.TRIAL, "check-*.rgba")):
                with open(f, "rb") as h:
                    shots[label][os.path.basename(f)] = h.read()
                os.remove(f)
        for f, p in shots["on"].items():
            with open(os.path.join(OUT, f"{name}-{f}"), "wb") as h:
                h.write(p)
        same = lambda a, b: [sum(1 for i in range(0, len(shots[a][f]), 4) if shots[a][f][i:i + 4] != shots[b][f][i:i + 4]) if shots[a][f] != shots[b][f] else 0
                             for f in sorted(shots[a].keys() & shots[b].keys())]
        drawn = [len(set(p[i:i + 4] for i in range(0, len(p), 4 * 997))) for p in shots["on"].values()]
        diff = same("off", "on")
        ok &= bool(diff) and not any(diff)
        print(name, "pictures", len(diff), "different pixels", diff, "| repeat", same("off", "off again"), "| colors", min(drawn, default=0), max(drawn, default=0), flush=True)
    return ok


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    PROJECTS = scenes()
    chosen = sys.argv[2:] or list(PROJECTS)
    if sys.argv[1] == "speed":
        json.dump(speed(chosen), open(os.path.join(OUT, "speed.json"), "w", encoding="utf-8"), ensure_ascii=False)
    else:
        sys.exit(not pixels(chosen))
