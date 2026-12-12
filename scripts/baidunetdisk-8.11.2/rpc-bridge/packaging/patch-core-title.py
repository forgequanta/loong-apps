#!/usr/bin/env python3
"""Add a <title> to core.asar/index.html so the window/taskbar title is the
product name instead of "index.html".

Electron/Chromium derive a window title from document.title; when the page has
no <title>, the URL's file name is used.  Patching the HTML keeps the packaged
JavaScript untouched (the app's own setTitle() calls for dialogs still work).

Usage: patch-core-title.py <core.asar> [--title 百度网盘]
"""

import argparse
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile


def asar(*args: str) -> None:
    subprocess.run(["npx", "--yes", "@electron/asar", *args],
                   check=True, stdout=subprocess.DEVNULL)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("core_asar")
    ap.add_argument("--title", default="百度网盘")
    a = ap.parse_args()

    core = pathlib.Path(a.core_asar)
    if not core.is_file():
        print(f"patch-core-title: missing {core}", file=sys.stderr)
        return 1
    if not shutil.which("npx"):
        print("patch-core-title: npx not found", file=sys.stderr)
        return 1

    tmp = tempfile.mkdtemp(prefix="core-asar-")
    # Pack next to the target: os.replace() must stay on one filesystem.
    out = str(core.parent / (core.name + ".tmp"))
    try:
        asar("extract", str(core), tmp)
        index = pathlib.Path(tmp) / "index.html"
        if not index.is_file():
            print("patch-core-title: index.html not found", file=sys.stderr)
            return 1
        html = index.read_text(encoding="utf-8")
        if "<title>" in html.lower():
            print("patch-core-title: <title> already present")
            return 0
        if "<head>" in html:
            html = html.replace("<head>",
                                f"<head><title>{a.title}</title>", 1)
        else:
            html = f"<title>{a.title}</title>" + html
        index.write_text(html, encoding="utf-8")
        asar("pack", tmp, out)
        os.replace(out, core)
        print(f"patch-core-title: patched {core} -> {a.title}")
        return 0
    except subprocess.CalledProcessError as exc:
        print(f"patch-core-title: asar failed: {exc}", file=sys.stderr)
        return 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
        if os.path.exists(out):
            os.unlink(out)


if __name__ == "__main__":
    sys.exit(main())
