"""Shared helpers for the T05 lifecycle suite.

Every test compiles tests/unit/lifecycle/probe.c against the real
proxy/spawn.c + proxy/lifecycle.c, then drives it through the line protocol
described in probe.c.  The probe links only T05 sources plus a minimal
be_client stand-in, so the suite does not depend on T01/T02.
"""

import errno
import os
import select
import shutil
import signal
import socket
import stat
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.environ.get("BE_ROOT") or os.path.abspath(
    os.path.join(HERE, "..", "..", ".."))
MOCK = os.path.join(ROOT, "tests", "mock", "mock_t05_server.py")
PROBE_C = os.path.join(HERE, "probe.c")
T05_SOURCES = [os.path.join(ROOT, "proxy", "spawn.c"),
               os.path.join(ROOT, "proxy", "lifecycle.c")]

_HEADER = struct.Struct("<IHHIQII")
_MAGIC = 0x42454E31
_VERSION = 1
_T_REQUEST = 1
_FN_PING = 0xF0000002


def log(*args):
    name = os.path.basename(sys.argv[0]) if sys.argv else "test"
    print("[%s]" % name, *args, flush=True)


def skip(reason):
    log("SKIP:", reason)
    sys.exit(77)


def newdir(name):
    """Unique per run: run_all.sh gives every test its own BE_TEST_TMP;
    outside run_all the pid keeps parallel manual runs apart."""
    base = os.environ.get("BE_TEST_TMP") or os.environ.get("TMPDIR") \
        or "/tmp/opencode"
    leaf = name if os.environ.get("BE_TEST_TMP") else "%s-%d" % (name,
                                                                os.getpid())
    path = os.path.join(base, leaf)
    os.makedirs(path, exist_ok=True)
    return path


def build_probe(outdir):
    """Compile the probe once per test process."""
    probe = os.path.join(outdir, "be_lifecycle_probe")
    if os.path.exists(probe):
        return probe
    zig = os.environ.get("ZIG") or "zig"
    if shutil.which(zig) is None:
        skip("zig not found (needed to build the lifecycle probe)")
    cmd = [zig, "cc", "-target", "loongarch64-linux-gnu", "-std=c11",
           "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter",
           "-I" + ROOT, "-Wl,--export-dynamic",
           *T05_SOURCES, PROBE_C, "-pthread", "-ldl", "-o", probe]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise AssertionError("probe build failed:\n" + proc.stdout +
                             proc.stderr)
    return probe


def built_library():
    """Path of the proxy .so produced by build.sh --task T05 / --full."""
    build = os.environ.get("BE_BUILD_DIR") or os.path.join(
        ROOT, "build", os.environ.get("BE_TASK") or "T05")
    return os.path.join(build, "libbrowserengine-proxy.so")


def library_symbols(so):
    """Defined dynamic symbols of a library, or None if unavailable."""
    if not os.path.exists(so):
        return None
    nm = shutil.which("nm")
    if nm is None:
        return None
    proc = subprocess.run([nm, "-D", "--defined-only", so],
                          capture_output=True, text=True)
    if proc.returncode != 0:
        return None
    names = set()
    for line in proc.stdout.splitlines():
        parts = line.split()
        if parts:
            names.add(parts[-1])
    return names


def make_app_dir(root):
    """Fake install dir; tests override BE_SERVER_PATH with the mock."""
    app = os.path.join(root, "app")
    os.makedirs(app, exist_ok=True)
    return app


def make_socket_dir(root, name="run"):
    path = os.path.join(root, name)
    os.makedirs(path, mode=0o700, exist_ok=True)
    os.chmod(path, 0o700)
    return path


def base_env(app_dir, socket_dir, **overrides):
    env = dict(os.environ)
    for key in list(env):
        if key.startswith("BE_") and not key.startswith("BE_TEST_"):
            del env[key]
    env["BE_APP_DIR"] = app_dir
    env["BE_SERVER_PATH"] = MOCK
    env["BE_SOCKET_DIR"] = socket_dir
    env["BE_SPAWN_TIMEOUT_MS"] = "5000"
    # The mock honours these; BE_SERVER_PASS_ENV proves the passthrough
    # escape hatch of proxy/spawn.c works.
    env["BE_SERVER_PASS_ENV"] = ("MOCK_T05_LINGER,MOCK_T05_QUIET,MOCK_T05_NO_PARENT_WATCH,"
                                 "MOCK_T05_NO_READY,MOCK_T05_IGNORE_SIGTERM")
    env["MOCK_T05_LINGER"] = "1"
    env["MOCK_T05_QUIET"] = "1"
    for key, value in overrides.items():
        if value is None:
            env.pop(key, None)
        else:
            env[key] = str(value)
    return env


def parse_kv(line):
    out = {}
    for token in line.split():
        if "=" in token:
            key, _, value = token.partition("=")
            out[key] = value
    return out


class Probe:
    """Long-lived probe daemon (stdin/stdout line protocol)."""

    def __init__(self, binary, env, stderr_path=None, cwd=ROOT,
                 preexec=None):
        self.binary = binary
        self.env = env
        self.stderr_file = None
        if stderr_path:
            self.stderr_file = open(stderr_path, "wb")
        self.proc = subprocess.Popen(
            [binary, "daemon"], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=self.stderr_file or subprocess.DEVNULL,
            text=True, bufsize=1, env=env, cwd=cwd,
            preexec_fn=preexec)
        self.closed = False

    # -- protocol -----------------------------------------------------
    def cmd(self, line, timeout=30.0):
        if self.proc.poll() is not None and not self.closed:
            raise AssertionError("probe exited with %s before %r"
                                 % (self.proc.returncode, line))
        try:
            self.proc.stdin.write(line + "\n")
            self.proc.stdin.flush()
        except (BrokenPipeError, ValueError) as exc:
            raise AssertionError("probe stdin closed: %s" % exc)
        ready, _, _ = select.select([self.proc.stdout], [], [], timeout)
        if not ready:
            raise AssertionError("probe timed out (%ss) on %r"
                                 % (timeout, line))
        out = self.proc.stdout.readline()
        if out == "":
            raise AssertionError("probe closed stdout on %r" % line)
        return out.strip()

    def ok(self, line, timeout=30.0, **expect):
        out = self.cmd(line, timeout=timeout)
        if not out.startswith("OK"):
            raise AssertionError("%r -> %s (expected OK)" % (line, out))
        kv = parse_kv(out)
        kv["_raw"] = out
        for key, value in expect.items():
            if key not in kv:
                raise AssertionError("%r: missing %s in %s" % (line, key, out))
            if str(kv[key]) != str(value):
                raise AssertionError("%r: %s=%r, expected %r (%s)"
                                     % (line, key, kv[key], value, out))
        return kv

    def err(self, line, timeout=30.0, rc=None, contains=None):
        out = self.cmd(line, timeout=timeout)
        if not out.startswith("ERR"):
            raise AssertionError("%r -> %s (expected ERR)" % (line, out))
        # Format: "ERR <rc> <free-form message> [key=value ...]"
        rest = out[4:].strip()
        head, _, tail = rest.partition(" ")
        words = tail.split()
        kv = {"rc": head}
        msg = []
        idx = 0
        while idx < len(words) and "=" not in words[idx]:
            msg.append(words[idx])
            idx += 1
        while idx < len(words):
            key, _, value = words[idx].partition("=")
            kv[key] = value
            idx += 1
        kv["msg"] = " ".join(msg)
        kv["_raw"] = out
        if rc is not None and str(kv["rc"]) != str(rc):
            raise AssertionError("%r: rc=%r, expected %r (%s)"
                                 % (line, kv["rc"], rc, out))
        if contains is not None and contains not in out:
            raise AssertionError("%r: %r not in %s" % (line, contains, out))
        return kv

    # -- lifecycle ----------------------------------------------------
    def pid(self):
        return self.proc.pid

    def kill9(self):
        if self.proc.poll() is None:
            self.proc.kill()

    def close(self):
        if self.closed:
            return
        self.closed = True
        try:
            if self.proc.poll() is None:
                try:
                    self.cmd("exit", timeout=15)
                except Exception:
                    self.kill9()
        finally:
            try:
                self.proc.wait(timeout=15)
            except subprocess.TimeoutExpired:
                self.kill9()
                self.proc.wait(timeout=10)
            if self.stderr_file:
                self.stderr_file.close()


# ----------------------------------------------------------------------
# process / socket helpers
# ----------------------------------------------------------------------

def proc_state(pid):
    """State letter from /proc/<pid>/stat, or None if the pid is gone."""
    try:
        with open("/proc/%d/stat" % pid, "r") as fh:
            data = fh.read()
    except (FileNotFoundError, ProcessLookupError):
        return None
    except OSError:
        return None
    close = data.rfind(")")
    if close < 0 or close + 2 >= len(data):
        return None
    return data[close + 2]


def pid_alive(pid):
    """True only for a live process; zombies count as gone (we reaped or the
    parent has not got to it yet, but it cannot do anything)."""
    if pid is None or pid <= 0:
        return False
    state = proc_state(pid)
    if state is None:
        return False
    return state != "Z"


def wait_for(predicate, timeout=5.0, what="condition"):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if predicate():
            return True
        time.sleep(0.02)
    raise AssertionError("timed out after %.1fs waiting for %s"
                         % (timeout, what))


def wait_gone(pid, timeout=5.0):
    return wait_for(lambda: not pid_alive(pid), timeout,
                    "pid %s to exit" % pid)


def sock_mode(path):
    return stat.S_IMODE(os.lstat(path).st_mode)


def is_socket(path):
    try:
        return stat.S_ISSOCK(os.lstat(path).st_mode)
    except FileNotFoundError:
        return False


def scan_procs(needle):
    """PIDs whose cmdline contains `needle` (a unique path we created)."""
    found = []
    needle_b = needle.encode()
    for name in os.listdir("/proc"):
        if not name.isdigit():
            continue
        try:
            with open("/proc/%s/cmdline" % name, "rb") as fh:
                argv = fh.read().split(b"\0")
        except OSError:
            continue
        if any(needle_b in arg for arg in argv):
            found.append(int(name))
    return found


def raw_ping(path, timeout=2.0):
    """Independent PING using common/protocol.h framing."""
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.settimeout(timeout)
    try:
        sock.connect(path)
        sock.sendall(_HEADER.pack(_MAGIC, _VERSION, _T_REQUEST, 0, 1,
                                  _FN_PING, 0))
        data = b""
        while len(data) < _HEADER.size:
            chunk = sock.recv(_HEADER.size - len(data))
            if not chunk:
                return False
            data += chunk
        magic, version, mtype, flags, req_id, fn_id, plen = \
            _HEADER.unpack(data)
        return (magic == _MAGIC and mtype == 2 and req_id == 1
                and fn_id == _FN_PING)
    except OSError:
        return False
    finally:
        sock.close()


def make_stale_socket(path):
    """Bind/listen then close, leaving the inode behind (stale socket)."""
    if os.path.exists(path):
        os.unlink(path)
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.bind(path)
    sock.listen(1)
    sock.close()
    return path


def start_mock(path, app_dir, extra_env=None, timeout=5.0):
    """Start the mock directly (not through the proxy) for attach tests."""
    env = dict(os.environ)
    env["MOCK_T05_QUIET"] = "1"
    env["MOCK_T05_LINGER"] = "1"
    if extra_env:
        env.update(extra_env)
    proc = subprocess.Popen([MOCK, path], env=env, stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    wait_for(lambda: is_socket(path), timeout, "mock socket %s" % path)
    return proc


def stop_mock(proc):
    if proc is None:
        return
    if proc.poll() is None:
        proc.terminate()
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=5)


class Cleanup:
    """finally-friendly registry: probes, mocks, extra pids."""

    def __init__(self):
        self.probes = []
        self.mocks = []
        self.pids = []

    def probe(self, *args, **kwargs):
        p = Probe(*args, **kwargs)
        self.probes.append(p)
        return p

    def mock(self, *args, **kwargs):
        m = start_mock(*args, **kwargs)
        self.mocks.append(m)
        return m

    def track(self, pid):
        if pid and pid > 0:
            self.pids.append(pid)
        return pid

    def close(self):
        for p in self.probes:
            try:
                p.close()
            except Exception:
                try:
                    p.kill9()
                except Exception:
                    pass
        for m in self.mocks:
            try:
                stop_mock(m)
            except Exception:
                pass
        for pid in self.pids:
            try:
                if pid_alive(pid):
                    os.kill(pid, signal.SIGKILL)
            except OSError:
                pass
