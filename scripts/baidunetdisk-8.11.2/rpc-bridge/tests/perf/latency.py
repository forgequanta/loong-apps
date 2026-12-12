#!/usr/bin/env python3
"""T23 -- measure proxy RPC latency through the real loong64 proxy.

The proxy is loaded with ctypes from the staged app directory.  It lazily
spawns the x86_64 be-server through LATX, exactly like the application does.
The first calls (server spawn + translation) are warm-up and are not reported.

Usage:
  latency.py --app-dir DIR --calls 1000 --out latency.json
"""
import argparse
import ctypes
import json
import os
import shutil
import statistics
import sys
import tempfile
import time


def descendants(pid):
    out = []
    try:
        with open(f"/proc/{pid}/task/{pid}/children", "r", encoding="ascii") as f:
            children = f.read().split()
    except OSError:
        return out
    for child in children:
        try:
            cpid = int(child)
        except ValueError:
            continue
        out.append(cpid)
        out.extend(descendants(cpid))
    return out


def rss_kb(pid):
    try:
        with open(f"/proc/{pid}/status", "r", encoding="ascii") as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    return int(line.split()[1])
    except (OSError, ValueError, IndexError):
        pass
    return 0


def cmdline(pid):
    try:
        with open(f"/proc/{pid}/cmdline", "rb") as f:
            return f.read().replace(b"\0", b" ").decode("utf-8", "replace")
    except OSError:
        return ""


def stats_us(samples_ns):
    vals = [v / 1000.0 for v in samples_ns]
    vals_sorted = sorted(vals)

    def pct(p):
        if not vals_sorted:
            return 0.0
        idx = min(len(vals_sorted) - 1, int(round((p / 100.0) * (len(vals_sorted) - 1))))
        return vals_sorted[idx]

    return {
        "avg": round(statistics.fmean(vals), 3) if vals else 0.0,
        "p50": round(pct(50), 3),
        "p95": round(pct(95), 3),
        "min": round(min(vals), 3) if vals else 0.0,
        "max": round(max(vals), 3) if vals else 0.0,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--app-dir", required=True)
    ap.add_argument("--calls", type=int, default=1000)
    ap.add_argument("--warmup", type=int, default=50)
    ap.add_argument("--param-id", type=int, default=9)
    ap.add_argument("--tmp-base", default=os.environ.get("TMPDIR", "/tmp/opencode"))
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    app_dir = os.path.abspath(args.app_dir)
    proxy_path = os.path.join(app_dir, "libbrowserengine.so")
    if not os.path.isfile(proxy_path):
        print(f"latency: missing proxy: {proxy_path}", file=sys.stderr)
        return 2
    if args.calls <= 0:
        print("latency: --calls must be positive", file=sys.stderr)
        return 2

    os.makedirs(args.tmp_base, exist_ok=True)
    tmp = tempfile.mkdtemp(prefix="t23-lat-", dir=args.tmp_base)
    home = os.path.join(tmp, "home")
    run = os.path.join(tmp, "run")
    os.makedirs(os.path.join(home, ".config"))
    os.makedirs(os.path.join(home, ".cache"))
    os.makedirs(os.path.join(home, ".local", "share"))
    os.makedirs(run, mode=0o700)

    os.environ["HOME"] = home
    os.environ["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
    os.environ["XDG_CACHE_HOME"] = os.path.join(home, ".cache")
    os.environ["XDG_DATA_HOME"] = os.path.join(home, ".local", "share")
    os.environ["XDG_RUNTIME_DIR"] = run
    os.environ["BE_APP_DIR"] = app_dir
    os.environ["BE_SOCKET_DIR"] = run
    os.environ["BE_DEBUG"] = "0"
    for key in ("BE_TRACE", "BE_TRACE_FILE", "BE_PROXY_SOCK"):
        os.environ.pop(key, None)

    lib = ctypes.CDLL(proxy_path)
    lib.browser_engine_get_version.restype = ctypes.c_char_p
    lib.browser_engine_get_version.argtypes = []
    lib.browser_engine_get_param_by_id.argtypes = [
        ctypes.c_int32,
        ctypes.POINTER(ctypes.c_int32),
    ]
    lib.browser_engine_get_param_by_id.restype = ctypes.c_void_p
    lib.browser_engine_free.argtypes = [ctypes.c_void_p]
    lib.browser_engine_free.restype = ctypes.c_uint32

    version = b""
    for _ in range(max(1, args.warmup)):
        version = lib.browser_engine_get_version()
        v = ctypes.c_int32(0)
        p = lib.browser_engine_get_param_by_id(args.param_id, ctypes.byref(v))
        if p:
            lib.browser_engine_free(p)
    if not version:
        print("latency: browser_engine_get_version() returned empty", file=sys.stderr)
        return 2

    version_samples = []
    for _ in range(args.calls):
        t0 = time.perf_counter_ns()
        lib.browser_engine_get_version()
        version_samples.append(time.perf_counter_ns() - t0)

    param_samples = []
    param_nulls = 0
    for _ in range(args.calls):
        v = ctypes.c_int32(0)
        t0 = time.perf_counter_ns()
        p = lib.browser_engine_get_param_by_id(args.param_id, ctypes.byref(v))
        dt = time.perf_counter_ns() - t0
        param_samples.append(dt)
        if p:
            ctypes.string_at(p)
            lib.browser_engine_free(p)
        else:
            param_nulls += 1

    server_pids = [
        p
        for p in descendants(os.getpid())
        if f"{app_dir}/be-server" in cmdline(p)
    ]
    server_rss = sum(rss_kb(p) for p in server_pids)

    result = {
        "calls": args.calls,
        "warmup": args.warmup,
        "param_id": args.param_id,
        "version": version.decode("utf-8", "replace"),
        "get_version_us": stats_us(version_samples),
        "get_param_by_id_us": stats_us(param_samples),
        "param_nulls": param_nulls,
        "server_pids": server_pids,
        "server_count": len(server_pids),
        "server_rss_kb": server_rss,
    }
    with open(args.out, "w", encoding="utf-8") as f:
        json.dump(result, f, indent=2, sort_keys=True)
        f.write("\n")
    print(
        "latency: get_version %.1f us, get_param_by_id %.1f us (%d calls, server %s)"
        % (
            result["get_version_us"]["avg"],
            result["get_param_by_id_us"]["avg"],
            args.calls,
            ",".join(str(p) for p in server_pids) or "-",
        )
    )
    shutil.rmtree(tmp, ignore_errors=True)
    if param_nulls:
        print(
            f"latency: {param_nulls} get_param_by_id calls returned NULL",
            file=sys.stderr,
        )
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
