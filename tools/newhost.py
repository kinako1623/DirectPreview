"""Is there an AviUtl2 that DirectPreview has not been tried with, and what would work in it?

    python tools/newhost.py             compares the download page with the builds next to AviHook
    python tools/newhost.py --get       also downloads the newest one, if it is not there, and tries it
    python tools/newhost.py EXE         tries a build that is here already, as the installed one

Trying a build runs build/tests.exe, so it is about the sources that were built last. Nothing of AviUtl2 is started.
The result is 0 if everything works, 1 if that takes functions that are only similar, 2 if something does not work, 3 if the
file is not an AviUtl2, 4 if there is a new build that is not here, and 5 if that could not be found out. Add a new build to
the table afterwards with resolve.py.
"""
import io
import re
import subprocess
import sys
import urllib.request
import zipfile
from pathlib import Path

PAGE = "https://spring-fragrance.mints.ne.jp/aviutl/"
ROOT = Path(__file__).resolve().parents[1]
BUILDS = ROOT.parent / "AviHook" / "versions"


def ask(address, method="GET"):
    return urllib.request.urlopen(urllib.request.Request(address, method=method, headers={"User-Agent": "Mozilla/5.0"}), timeout=30)


def newest(page):
    """The file, version and date of the newest AviUtl2 that comes as a zip, or nothing."""
    found = re.findall(r'href="(aviutl2_v([\d.]+[a-z]?)\.zip)".*?<td>(\d{4}/\d+/\d+)</td>', page, re.I)
    return max(found, key=lambda f: ([int(n) for n in re.findall(r"\d+", f[1])], f[1]), default=None)


def attempt(exe):
    print(f"{exe}:", flush=True)
    return subprocess.run([ROOT / "build" / "tests.exe", exe]).returncode


def main(arguments):
    if arguments and arguments[0] != "--get":
        return attempt(Path(arguments[0]))
    latest = newest(ask(PAGE).read().decode("cp932", "replace"))
    if not latest:
        raise RuntimeError(f"no AviUtl2 on {PAGE}, the page may have changed")
    name, version, date = latest
    exe = BUILDS / version / "aviutl2.exe"
    print(f"newest: {version} of {date}, {'here already' if exe.exists() else 'not here'}")
    if not exe.exists():
        if "--get" not in arguments:
            size = int(ask(PAGE + name, "HEAD").headers.get("Content-Length", 0))
            print(f"{PAGE}{name}, {size / 2**20:.1f} MB. --get downloads it")
            return 4
        files = zipfile.ZipFile(io.BytesIO(ask(PAGE + name).read()))
        inside = next(n for n in files.namelist() if n.lower().rsplit("/", 1)[-1] == "aviutl2.exe")
        exe.parent.mkdir(parents=True, exist_ok=True)
        exe.write_bytes(files.read(inside))
    return attempt(exe)


if __name__ == "__main__":
    try:
        result = main(sys.argv[1:])
    except Exception as e:  # no network, another page, half a download, no tests.exe
        print(f"could not find out: {e}", file=sys.stderr)
        result = 5
    sys.exit(result)
