#!/usr/bin/env python3
"""T03: generate the libbrowserengine RPC bridge glue from common/api.json.

Owner: T03.  This is the ONLY writer of generated/*.

Inputs
------
`common/api.json` (frozen by T00).  It is validated first with the exact same
logic as `tools/check_spec.py` (imported, not copied), so a broken API table
fails here before anything is written.

Outputs
-------
    generated/fn_ids.h            name -> fn_id / proto_id constants + counts
    generated/callbacks.h         143 callback typedefs (exact C prototypes)
    generated/proxy_exports.c     385 `browser_engine_*` exports + the 143
                                  callback-invoke decoders
    generated/server_dispatch.c   be_dispatch_generated + 385 exact-signature
                                  call sites + closure stub + name tables

Design notes
------------
* The C signature of every export is fully implied by api.json; koffi binds by
  name and calls with that ABI, so these signatures must not drift.
* Proxy wrapper flow (per docs/rpc-bridge/INTERFACES.md):
      special registry -> be_client_call() -> decode ret/inout -> adapters
  A failed call never returns a wild pointer and never aborts: `uint32_t`
  returns get BE_BROWSER_ERROR_UNAVAILABLE, other scalars 0, strings "",
  FreeStr NULL, void nothing.
* Server dispatch flow:
      be_lib_symbol(name) -> exact prototype cast -> call -> encode ret/inout
  Callback arguments are tokens (BE_VAL_U64); they are materialized with
  server/callbacks.h (`be_callbacks_token_to_fn`, T04).  Specials are tried
  through `be_special_try_call` for direct callers of the dispatcher; the
  frozen server lookup order (special BEFORE dispatch) stays with T02.
* Every generated translation unit carries *weak* fallbacks for the Wave-2
  helpers it can use (T04/T06 and the T01/T02 registries), exactly like the
  §6.1 weak-symbol plan.  Strong definitions from T04/T06/T01/T02 always win;
  until they land the code still links and fails closed.
* Determinism: functions are emitted sorted by fn_id, protos by proto_id, no
  timestamps, byte-identical output for byte-identical input.
* Atomic write: all files are written under one `flock` held on
  `<out>/.gen_api.lock`, each through `<name>.tmp.<pid>` + os.replace().

Known gaps (documented in docs/rpc-bridge/notes/T03.md):
* `be_generated_make_closure()` is emitted as a weak stub returning
  BE_ERR_UNSUPPORTED.  A libffi closure needs the x86_64 ffi headers, which
  are not part of this repository/toolchain; T04 owns the strong definition
  (server/ffi_closure.c), matching INTERFACES.md §6.1.
* server/adapters.h only offers writer-based FreeStr/string encoders while
  `be_dispatch_generated()` must return a `be_value`; the generated code
  therefore implements the documented copy+free ownership rule locally
  (`be_gen_take_free_str_value`) instead of using `be_server_take_free_str`.
* `be_dispatch_generated()` has no request_id argument, so server-c trace
  lines use request_id 0; T02/T18 correlate through server-wire instead.

Usage
-----
    python3 tools/gen_api.py                 # write generated/*
    python3 tools/gen_api.py --check         # verify generated/* is current
    python3 tools/gen_api.py --out DIR       # write DIR/<files> (tests)
    python3 tools/gen_api.py --list-degraded # print functions with a fallback
"""

from __future__ import annotations

import argparse
import fcntl
import json
import os
import pathlib
import re
import sys
import tempfile
from typing import Any

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
DEFAULT_API = ROOT / "common" / "api.json"
DEFAULT_OUT = ROOT / "generated"

EXPECTED_FUNCS = 385
EXPECTED_PROTOS = 143
RESERVED_MASK = 0xF0000000

GENERATOR_VERSION = "T03/1"

# ---------------------------------------------------------------------------
# type mapping
# ---------------------------------------------------------------------------

# kind "value" -> exact C type koffi/JS sees
VALUE_CTYPE = {
    "i32": "int32_t",
    "u32": "uint32_t",
    "i64": "int64_t",
    "u64": "uint64_t",
    "bool": "bool",
    "f32": "float",
    "f64": "double",
    "string": "const char *",
}

# kind "value" -> be_value constructor / accessor
VALUE_CTOR = {
    "i32": "be_value_i32",
    "u32": "be_value_u32",
    "i64": "be_value_i64",
    "u64": "be_value_u64",
    "bool": "be_value_bool",
    "f32": "be_value_f32",
    "f64": "be_value_f64",
}
VALUE_AS = {
    "i32": "be_value_as_i32",
    "u32": "be_value_as_u32",
    "i64": "be_value_as_i64",
    "u64": "be_value_as_u64",
    "bool": "be_value_as_bool",
    "f32": "be_value_as_f32",
    "f64": "be_value_as_f64",
}
VALUE_IS_BOOL = {"bool"}

# inout scalar types with a frozen proxy adapter (proxy/adapters.h)
INOUT_CTYPE = {
    "i32": "int32_t *",
    "u32": "uint32_t *",
    "i64": "int64_t *",
    "bool": "bool *",
    "f64": "double *",
}
INOUT_ADAPTER = {
    "i32": "be_adapter_inout_i32",
    "u32": "be_adapter_inout_u32",
    "i64": "be_adapter_inout_i64",
    "bool": "be_adapter_inout_bool",
    "f64": "be_adapter_inout_f64",
}
INOUT_CTOR = {
    "i32": "be_value_inout_i32",
    "u32": "be_value_inout_u32",
    "i64": "be_value_inout_i64",
    "bool": "be_value_inout_bool",
    "f64": "be_value_inout_f64",
}

SUPPORTED_RET_KINDS = {"void", "value", "free_str"}
SUPPORTED_ARG_KINDS = {"value", "inout", "callback", "string_array", "ptr"}


class Unsupported(Exception):
    """A value shape in api.json has no clean C/be_value mapping."""


def macro_suffix(name: str) -> str:
    """Stable uppercase C identifier used by BE_FN_/BE_PROTO_/be_cb_."""
    out = re.sub(r"[^A-Za-z0-9_]", "_", name).upper()
    if not out or out[0].isdigit():  # defensive; names never start with a digit
        out = "_" + out
    return out


def cb_typedef_name(proto: dict[str, Any]) -> str:
    return "be_cb_" + macro_suffix(proto["name"])


def proto_by_id(api: dict[str, Any]) -> dict[int, dict[str, Any]]:
    return {int(p["proto_id"]): p for p in api["protos"]}


def ret_ctype(ret: dict[str, Any]) -> str:
    kind = ret.get("kind")
    if kind == "void":
        return "void"
    if kind == "free_str":
        return "char *"
    if kind == "value":
        t = ret.get("type")
        if t not in VALUE_CTYPE:
            raise Unsupported(f"return value type {t!r}")
        return VALUE_CTYPE[t]
    if kind == "inout":
        raise Unsupported(f"function return kind inout({ret.get('type')})")
    raise Unsupported(f"return kind {kind!r}")


def arg_ctype(arg: dict[str, Any], protos: dict[int, dict[str, Any]]) -> str:
    kind = arg.get("kind")
    if kind == "value":
        t = arg.get("type")
        if t not in VALUE_CTYPE:
            raise Unsupported(f"argument value type {t!r}")
        return VALUE_CTYPE[t]
    if kind == "inout":
        t = arg.get("type")
        if t not in INOUT_CTYPE:
            raise Unsupported(f"inout type {t!r}")
        return INOUT_CTYPE[t]
    if kind == "callback":
        pid = arg.get("proto")
        if pid not in protos:
            raise Unsupported(f"callback proto id {pid!r}")
        return cb_typedef_name(protos[pid])
    if kind == "string_array":
        return "char **"
    if kind == "ptr":
        return "void *"
    raise Unsupported(f"argument kind {kind!r}")


def arg_ctype_lenient(arg: dict[str, Any],
                      protos: dict[int, dict[str, Any]]) -> str:
    """Best-effort C type for documented-fallback signatures (never raises)."""
    try:
        return arg_ctype(arg, protos)
    except Unsupported:
        return "void *"


def ret_ctype_lenient(ret: dict[str, Any]) -> str:
    try:
        return ret_ctype(ret)
    except Unsupported:
        return "uint32_t"


def arg_problem(arg: dict[str, Any], protos: dict[int, dict[str, Any]]) -> str | None:
    try:
        arg_ctype(arg, protos)
    except Unsupported as exc:
        return str(exc)
    if arg.get("kind") == "string_array":
        idx = arg.get("count_arg")
        if not isinstance(idx, int):
            return "string_array without count_arg"
    return None


def func_problem(func: dict[str, Any], protos: dict[int, dict[str, Any]]) -> str | None:
    """Return a human-readable reason if this function needs a fallback."""
    try:
        ret_ctype(func.get("ret", {}))
    except Unsupported as exc:
        return f"return: {exc}"
    for i, arg in enumerate(func.get("args", [])):
        problem = arg_problem(arg, protos)
        if problem:
            return f"arg[{i}]: {problem}"
    # inout bookkeeping must agree (check_spec already enforces it, belt+braces)
    expect = [i for i, a in enumerate(func.get("args", [])) if a.get("kind") == "inout"]
    if list(func.get("inout", [])) != expect:
        return "inout index list disagrees with args"
    return None


def proto_problem(proto: dict[str, Any], protos: dict[int, dict[str, Any]]) -> str | None:
    ret = proto.get("ret", {})
    kind = ret.get("kind")
    if kind not in ("void", "value", "inout"):
        return f"callback return kind {kind!r}"
    if kind == "value" and ret.get("type") not in VALUE_CTYPE:
        return f"callback return type {ret.get('type')!r}"
    if kind == "inout" and ret.get("type") != "string":
        return f"callback inout return type {ret.get('type')!r}"
    for i, arg in enumerate(proto.get("args", [])):
        problem = arg_problem(arg, protos)
        if problem:
            return f"arg[{i}]: {problem}"
    return None


# ---------------------------------------------------------------------------
# validation (reuse tools/check_spec.py, do not copy it)
# ---------------------------------------------------------------------------

def load_and_validate(path: pathlib.Path) -> dict[str, Any]:
    sys.path.insert(0, str(HERE))
    try:
        import check_spec  # type: ignore
    finally:
        sys.path.pop(0)

    errors, _summary = check_spec.validate(path)
    if errors:
        for err in errors:
            print(f"gen_api: api.json: {err}", file=sys.stderr)
        raise SystemExit(1)
    try:
        api = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        print(f"gen_api: cannot read {path}: {exc}", file=sys.stderr)
        raise SystemExit(1)
    if len(api.get("funcs", [])) != EXPECTED_FUNCS:
        print(f"gen_api: expected {EXPECTED_FUNCS} funcs", file=sys.stderr)
        raise SystemExit(1)
    if len(api.get("protos", [])) != EXPECTED_PROTOS:
        print(f"gen_api: expected {EXPECTED_PROTOS} protos", file=sys.stderr)
        raise SystemExit(1)
    return api


# ---------------------------------------------------------------------------
# fn_ids.h
# ---------------------------------------------------------------------------

def render_fn_ids(api: dict[str, Any]) -> str:
    funcs = sorted(api["funcs"], key=lambda f: int(f["fn_id"]))
    protos = sorted(api["protos"], key=lambda p: int(p["proto_id"]))
    lines = [
        "/*",
        " * generated/fn_ids.h -- AUTO-GENERATED by tools/gen_api.py; DO NOT EDIT.",
        f" * source: common/api.json  generator: {GENERATOR_VERSION}",
        f" * {len(funcs)} functions / {len(protos)} callback protos",
        " *",
        " * Owner: T03.  Regenerate with:",
        " *     python3 tools/gen_api.py",
        " *",
        " * Ids are FNV-1a32(name) with the reserved 0xF0000000 mask avoided;",
        " * see common/protocol.h and docs/rpc-bridge/INTERFACES.md §2.4.",
        " */",
        "#ifndef BE_GENERATED_FN_IDS_H",
        "#define BE_GENERATED_FN_IDS_H",
        "",
        "#include <stdint.h>",
        "",
        f"#define BE_GENERATED_FUNC_COUNT {len(funcs)}u",
        f"#define BE_GENERATED_PROTO_COUNT {len(protos)}u",
        "",
        "/* ---- function ids (sorted by fn_id) ------------------------------ */",
    ]
    for f in funcs:
        lines.append("#define BE_FN_%s 0x%08Xu" % (macro_suffix(f["name"]), int(f["fn_id"])))
    lines += ["", "/* ---- callback proto ids (sorted by proto_id) --------------------- */"]
    for p in protos:
        lines.append("#define BE_PROTO_%s 0x%08Xu"
                     % (macro_suffix(p["name"]), int(p["proto_id"])))
    lines += ["", "#endif /* BE_GENERATED_FN_IDS_H */", ""]
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# callbacks.h
# ---------------------------------------------------------------------------

def ret_for_typedef(proto: dict[str, Any]) -> str:
    ret = proto.get("ret", {})
    kind = ret.get("kind")
    if kind == "void":
        return "void"
    if kind == "inout":  # browserEnginePlayerBufCallback: C ABI is a char*
        return "const char *"
    t = ret.get("type")
    if t not in VALUE_CTYPE:
        raise Unsupported(f"proto return {t!r}")
    return VALUE_CTYPE[t]


def render_callbacks_h(api: dict[str, Any]) -> str:
    protos = sorted(api["protos"], key=lambda p: int(p["proto_id"]))
    pd = proto_by_id(api)
    lines = [
        "/*",
        " * generated/callbacks.h -- AUTO-GENERATED by tools/gen_api.py; DO NOT EDIT.",
        f" * source: common/api.json  generator: {GENERATOR_VERSION}",
        f" * {len(protos)} callback prototypes",
        " *",
        " * Owner: T03.  Used by generated/proxy_exports.c (exact koffi callback",
        " * ABI), generated/server_dispatch.c (token -> native pointer) and by",
        " * T04's closure code.",
        " *",
        " * `be_cb_<UPPER_NAME>` is the exact C prototype koffi registers for",
        " * `<name>`; `BE_PROTO_<UPPER_NAME>` is the frozen proto id.",
        " */",
        "#ifndef BE_GENERATED_CALLBACKS_H",
        "#define BE_GENERATED_CALLBACKS_H",
        "",
        "#include <stdbool.h>",
        "#include <stdint.h>",
        "",
        "#ifndef BE_GENERATED_PROTO_COUNT",
        f"#define BE_GENERATED_PROTO_COUNT {len(protos)}u",
        "#endif",
        "",
        "/* ---- proto ids --------------------------------------------------- */",
    ]
    for p in protos:
        macro = macro_suffix(p["name"])
        lines.append("#ifndef BE_PROTO_%s" % macro)
        lines.append("#define BE_PROTO_%s 0x%08Xu" % (macro, int(p["proto_id"])))
        lines.append("#endif")
    lines += ["", "/* ---- exact callback typedefs (sorted by proto_id) ---------------- */"]
    for p in protos:
        name = cb_typedef_name(p)
        try:
            rtype = ret_for_typedef(p)
        except Unsupported:
            rtype = "void *"
        params = ", ".join(arg_ctype_lenient(a, pd) + f" arg{i}"
                           for i, a in enumerate(p.get("args", []))) or "void"
        problem = proto_problem(p, pd)
        lines.append(f"/* {p['name']} (proto_id 0x{int(p['proto_id']):08X}) */")
        if problem:
            lines.append(f"/* DEGRADED callback prototype: {problem}. */")
        lines.append(f"typedef {rtype} (*{name})({params});")
    lines += ["", "#endif /* BE_GENERATED_CALLBACKS_H */", ""]
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# shared C fragments
# ---------------------------------------------------------------------------

BANNER = """/*
 * {file} -- AUTO-GENERATED by tools/gen_api.py; DO NOT EDIT.
 * source: common/api.json  generator: {version}
 * {counts}
 *
 * Owner: T03.  Other tasks treat this file as read-only; report codegen
 * bugs to T03 instead of editing it.
 */
"""

PROXY_WEAK_PRELUDE = """\
#if defined(__GNUC__) || defined(__clang__)
#define BE_GEN_WEAK __attribute__((weak))
#else
#define BE_GEN_WEAK
#endif

/*
 * Weak fallbacks for helpers owned by other tasks (INTERFACES.md §6.1 /
 * T04 / T06).  A strong definition in the real build always overrides
 * these; they exist so a partial build still links and fails closed
 * instead of returning garbage.
 */
BE_GEN_WEAK int be_special_try_call(uint32_t fn_id, const char *fn_name,
                                    be_value *args, uint32_t argc,
                                    be_value *ret)
{
    (void)fn_id; (void)fn_name; (void)args; (void)argc; (void)ret;
    return 0; /* no handler registered */
}

BE_GEN_WEAK be_callback_token be_callbacks_token_for(void *fn_ptr,
                                                     uint32_t proto_id)
{
    (void)fn_ptr; (void)proto_id;
    return BE_CALLBACK_TOKEN_INVALID; /* T04 registers the real token */
}

BE_GEN_WEAK char *be_adapter_take_free_str(be_value *ret)
{
    char *out = NULL;
    if (!ret) return NULL;
    if ((ret->kind == BE_VAL_FREE_STR || ret->kind == BE_VAL_STRING) && ret->v.str) {
        out = (char *)malloc((size_t)ret->len + 1u);
        if (out) {
            if (ret->len) memcpy(out, ret->v.str, (size_t)ret->len);
            out[ret->len] = '\\0';
        }
    }
    be_value_release(ret);
    return out;
}

BE_GEN_WEAK const char *be_adapter_string(be_value *ret)
{
    static _Thread_local char *tls;
    const char *src = NULL;
    uint32_t len = 0u;
    if (ret && (ret->kind == BE_VAL_STRING || ret->kind == BE_VAL_FREE_STR)) {
        src = ret->v.str;
        len = ret->len;
    }
    free(tls);
    tls = (char *)malloc((size_t)len + 1u);
    if (!tls) {
        be_value_release(ret);
        return "";
    }
    if (src && len) memcpy(tls, src, (size_t)len);
    tls[len] = '\\0';
    be_value_release(ret);
    return tls;
}

BE_GEN_WEAK be_value be_adapter_string_array(const char *const *items,
                                             uint32_t count)
{
    return be_value_string_array(items, count);
}

BE_GEN_WEAK void *be_adapter_void_ptr(const be_value *v)
{
    (void)v;
    return NULL;
}

BE_GEN_WEAK int be_adapter_inout_i32(const be_value *v, int32_t *out)
{
    if (!v || !out || v->kind != BE_VAL_I32) return BE_ERR_BAD_VALUE;
    *out = v->v.i32;
    return 0;
}

BE_GEN_WEAK int be_adapter_inout_u32(const be_value *v, uint32_t *out)
{
    if (!v || !out || v->kind != BE_VAL_U32) return BE_ERR_BAD_VALUE;
    *out = v->v.u32;
    return 0;
}

BE_GEN_WEAK int be_adapter_inout_i64(const be_value *v, int64_t *out)
{
    if (!v || !out || v->kind != BE_VAL_I64) return BE_ERR_BAD_VALUE;
    *out = v->v.i64;
    return 0;
}

BE_GEN_WEAK int be_adapter_inout_bool(const be_value *v, bool *out)
{
    if (!v || !out || v->kind != BE_VAL_BOOL) return BE_ERR_BAD_VALUE;
    *out = (v->v.b != 0u);
    return 0;
}

BE_GEN_WEAK int be_adapter_inout_f64(const be_value *v, double *out)
{
    if (!v || !out || v->kind != BE_VAL_F64) return BE_ERR_BAD_VALUE;
    *out = v->v.f64;
    return 0;
}

/* Never listened to on the proxy (kept only for adapter symmetry). */
BE_GEN_WEAK void be_adapter_set_allow_void_ptr(int allow) { (void)allow; }
BE_GEN_WEAK int be_adapter_allow_void_ptr(void) { return 0; }
"""


def proxy_uses(api: dict[str, Any]) -> dict[str, bool]:
    uses = {
        "strlen": False,
        "free_str": False,
        "plain_string": False,
        "string_array": False,
        "void_ptr": False,
        "inout": set(),
        "callback": False,
        "special": True,
        "release": True,
        "trace": True,
    }
    for f in api["funcs"]:
        if f["ret"].get("kind") == "free_str":
            uses["free_str"] = True
            uses["strlen"] = True
        if f["ret"].get("kind") == "value" and f["ret"].get("type") == "string":
            uses["plain_string"] = True
        for a in f["args"]:
            if a.get("kind") == "value" and a.get("type") == "string":
                uses["strlen"] = True
            if a.get("kind") == "inout":
                uses["inout"].add(a.get("type"))
            if a.get("kind") == "callback":
                uses["callback"] = True
            if a.get("kind") == "string_array":
                uses["string_array"] = True
            if a.get("kind") == "ptr":
                uses["void_ptr"] = True
    return uses


def emit_proxy_helpers(api: dict[str, Any]) -> list[str]:
    uses = proxy_uses(api)
    out: list[str] = []
    out.append(PROXY_WEAK_PRELUDE)
    # Conditionally referenced helpers are static, so emit them only when used
    # to stay -Wunused-function clean.
    if uses["string_array"]:
        out.append(
            """\
/*
 * koffi pointer("str") passes a char**; the API also carries the element
 * count as a separate i32 argument.  A negative count means "terminated"
 * in some app paths, so scan defensively (bounded) instead of encoding
 * garbage lengths.
 */
static uint32_t be_gen_str_array_count(char *const *items, int32_t count)
{
    int32_t i;
    if (!items) return 0u;
    if (count >= 0) return (uint32_t)count;
    for (i = 0; i < 4096 && items[i]; ++i) { }
    return (uint32_t)i;
}
""")
    return out


SERVER_WEAK_PRELUDE = """\
#if defined(__GNUC__) || defined(__clang__)
#define BE_GEN_WEAK __attribute__((weak))
#else
#define BE_GEN_WEAK
#endif

/*
 * Weak fallbacks for the Wave-2 helpers the dispatcher uses (INTERFACES.md
 * §6.1).  T02 (special registry), T04 (token->closure) and T06 (server
 * adapters) provide the strong definitions in the full build.
 */
BE_GEN_WEAK int be_special_try_call(uint32_t fn_id, const char *fn_name,
                                    be_value *args, uint32_t argc,
                                    be_value *ret)
{
    (void)fn_id; (void)fn_name; (void)args; (void)argc; (void)ret;
    return 0;
}

BE_GEN_WEAK int be_callbacks_token_to_fn(uint64_t token, uint32_t proto_id,
                                         void **out_fn)
{
    (void)token; (void)proto_id;
    if (out_fn) *out_fn = NULL;
    return BE_ERR_CALLBACK;
}

/* Strong definition expected from T04's server/ffi_closure.c (libffi). */
BE_GEN_WEAK int be_generated_make_closure(uint64_t token, uint32_t proto_id,
                                          void *user, void **out_fn)
{
    (void)token; (void)proto_id; (void)user;
    if (out_fn) *out_fn = NULL;
    return BE_ERR_UNSUPPORTED;
}

/*
 * T02 owns server-c trace emission (INTERFACES.md §8): it snapshots the
 * decoded arguments, calls be_lib_call() and writes exactly one line per
 * request.  The generated dispatcher only annotates that line with the
 * resolved name/symbol and the call outcome.  Strong definition lives in
 * server/library.c (T02); this weak fallback keeps partial builds linking.
 */
BE_GEN_WEAK void be_server_call_info_set(const char *fn_name,
                                         const char *symbol,
                                         int32_t status, int32_t lib_status)
{
    (void)fn_name; (void)symbol; (void)status; (void)lib_status;
}

BE_GEN_WEAK const char *be_server_cstr(be_arena *arena, const be_value *v)
{
    if (!arena || !v) return NULL;
    if (v->kind != BE_VAL_STRING && v->kind != BE_VAL_FREE_STR) return NULL;
    if (!v->v.str) return NULL;
    return be_arena_strndup(arena, v->v.str, v->len);
}

BE_GEN_WEAK const char **be_server_string_array(be_arena *arena,
                                                const be_value *v,
                                                uint32_t *out_count)
{
    char **arr;
    uint32_t i;
    uint32_t n;
    if (out_count) *out_count = 0u;
    if (!arena || !v || v->kind != BE_VAL_STRING_ARRAY) return NULL;
    if (!v->v.str_array.items || v->count == 0u) return NULL;
    n = v->count;
    arr = (char **)be_arena_alloc(arena, ((size_t)n + 1u) * sizeof(char *));
    if (!arr) return NULL;
    for (i = 0; i < n; ++i) {
        const char *item = v->v.str_array.items[i];
        arr[i] = (char *)be_arena_strndup(arena, item,
                                          item ? (uint32_t)strlen(item) : 0u);
    }
    arr[n] = NULL;
    if (out_count) *out_count = n;
    return (const char **)arr;
}

BE_GEN_WEAK void *be_server_void_ptr(const be_value *v) { (void)v; return NULL; }

BE_GEN_WEAK be_value be_server_inout_i32(int32_t value) { return be_value_inout_i32(value); }
BE_GEN_WEAK be_value be_server_inout_u32(uint32_t value) { return be_value_inout_u32(value); }
BE_GEN_WEAK be_value be_server_inout_i64(int64_t value) { return be_value_inout_i64(value); }
BE_GEN_WEAK be_value be_server_inout_bool(int value) { return be_value_inout_bool(value); }
BE_GEN_WEAK be_value be_server_inout_f64(double value) { return be_value_inout_f64(value); }
"""


def emit_server_helpers(api: dict[str, Any], used_helpers: set[str]) -> list[str]:
    out: list[str] = [SERVER_WEAK_PRELUDE]
    if "take_free_str" in used_helpers:
        out.append(
            """\
/*
 * FreeStr return: the bytes are copied out and the library allocation is
 * released in the x86 process (INTERFACES.md §4.4).  The copy is marked
 * BE_VAL_F_OWNED so T02's response encoder releases it after the bytes are
 * on the wire.
 */
static be_value be_gen_take_free_str_value(char *value)
{
    be_value v = be_value_free_str(NULL, 0u);
    if (!value) return v;
    {
        size_t n = strlen(value);
        char *copy = (char *)malloc(n + 1u);
        if (!copy) {
            free(value); /* never leak the library allocation */
            return v;
        }
        memcpy(copy, value, n + 1u);
        free(value);
        v = be_value_free_str(copy, (uint32_t)n);
        v.flags |= BE_VAL_F_OWNED;
    }
    return v;
}
""")
    return out


# ---------------------------------------------------------------------------
# proxy_exports.c
# ---------------------------------------------------------------------------

def gen_proxy_arg_encode(i: int, arg: dict[str, Any],
                         protos: dict[int, dict[str, Any]]) -> str:
    kind = arg.get("kind")
    p = f"arg{i}"
    if kind == "value":
        t = arg["type"]
        if t == "string":
            return (f"    args[{i}] = be_value_str({p}, "
                    f"{p} ? (uint32_t)strlen({p}) : 0u);")
        if t == "bool":
            return f"    args[{i}] = be_value_bool({p} ? 1 : 0);"
        return f"    args[{i}] = {VALUE_CTOR[t]}({p});"
    if kind == "inout":
        t = arg["type"]
        # A NULL inout pointer must not crash (koffi/JS can pass null):
        # send the zero initial value and skip the write-back below.
        if t == "bool":
            return f"    args[{i}] = be_value_inout_bool({p} ? (*{p} ? 1 : 0) : 0);"
        return f"    args[{i}] = {INOUT_CTOR[t]}({p} ? *{p} : 0);"
    if kind == "callback":
        proto = protos[int(arg["proto"])]
        return (
            "    {\n"
            "        void *fnp = NULL;\n"
            f"        _Static_assert(sizeof(fnp) == sizeof({p}),\n"
            "                       \"function pointer / void* size mismatch\");\n"
            f"        memcpy(&fnp, &{p}, sizeof(fnp));\n"
            f"        args[{i}] = be_value_u64(\n"
            f"            (uint64_t)be_callbacks_token_for(fnp, "
            f"BE_PROTO_{macro_suffix(proto['name'])}));\n"
            "    }")
    if kind == "string_array":
        idx = int(arg["count_arg"])
        return (
            "    {\n"
            f"        uint32_t n = be_gen_str_array_count({p}, arg{idx});\n"
            f"        args[{i}] = be_adapter_string_array(\n"
            f"            (const char *const *)(const void *){p}, n);\n"
            "    }")
    if kind == "ptr":
        return (f"    (void){p};\n"
                f"    args[{i}] = be_value_ptr(NULL);")
    raise Unsupported(f"arg kind {kind!r}")


def gen_proxy_error_return(ret: dict[str, Any]) -> str:
    kind = ret.get("kind")
    if kind == "void":
        return "        return;"
    if kind == "free_str":
        return "        return NULL;"
    if kind == "value":
        t = ret.get("type")
        if t == "u32":
            return "        return BE_BROWSER_ERROR_UNAVAILABLE;"
        if t == "string":
            return '        return "";'
        return "        return 0;"
    return "        return;"


def gen_proxy_success_return(ret: dict[str, Any]) -> list[str]:
    kind = ret.get("kind")
    if kind == "void":
        return ["    be_value_release(&ret);", "    return;"]
    if kind == "free_str":
        return ["    return be_adapter_take_free_str(&ret);"]
    if kind == "value":
        t = ret.get("type")
        if t == "string":
            return ["    return be_adapter_string(&ret);"]
        if t == "bool":
            return ["    {",
                    "        bool rv = be_value_as_bool(&ret) != 0;",
                    "        be_value_release(&ret);",
                    "        return rv;",
                    "    }"]
        return ["    {",
                f"        {VALUE_CTYPE[t]} rv = {VALUE_AS[t]}(&ret);",
                "        be_value_release(&ret);",
                "        return rv;",
                "    }"]
    return ["    be_value_release(&ret);"]


def gen_proxy_func(func: dict[str, Any], protos: dict[int, dict[str, Any]],
                   degraded: str | None) -> list[str]:
    name = func["name"]
    fid = int(func["fn_id"])
    args = func.get("args", [])
    ret = func.get("ret", {})

    if degraded:
        # Documented fallback: exact signature where possible, fail closed.
        params = ", ".join(arg_ctype_lenient(a, protos) + f" arg{i}"
                           for i, a in enumerate(args)) or "void"
        rtype = ret_ctype_lenient(ret)
        body = [
            f"/* DEGRADED (fn_id 0x{fid:08X}): {degraded}.",
            " * No clean mapping: returns a documented BROWSER_ERROR code instead",
            " * of guessing an ABI.  See docs/rpc-bridge/notes/T03.md. */",
            f"{rtype} {name}({params})",
            "{",
        ]
        for i in range(len(args)):
            body.append(f"    (void)arg{i};")
        if rtype == "void":
            body += ["    (void)0;", "}"]
        elif rtype in ("char *", "const char *"):
            body += ["    return NULL;", "}"]
        elif rtype == "uint32_t":
            body += ["    return BE_BROWSER_ERROR_UNSUPPORTED;", "}"]
        else:
            body += ["    return 0;", "}"]
        return [""] + body

    params = ", ".join(arg_ctype(a, protos) + f" arg{i}"
                       for i, a in enumerate(args)) or "void"
    rtype = ret_ctype(ret)
    lines = [
        "",
        f"/* {name} (fn_id 0x{fid:08X}) */",
        f"{rtype} {name}({params})",
        "{",
        f"    be_value args[{max(1, len(args))}];",
        "    be_value ret = be_value_void();",
        "    be_client *client = NULL;",
        "    uint64_t request_id = 0u;",
        "    int32_t st;",
    ]
    for i, arg in enumerate(args):
        lines.extend(gen_proxy_arg_encode(i, arg, protos).split("\n"))
    lines += [
        f"    st = be_special_try_call(BE_FN_{macro_suffix(name)}, \"{name}\",",
        f"                             args, {len(args)}u, &ret);",
        "    if (st == 0) {",
        "        client = be_client_default();",
        "        if (client) {",
        f"            st = be_client_call(client, BE_FN_{macro_suffix(name)},",
        f"                                args, {len(args)}u, &ret);",
        "            request_id = be_client_last_request_id(client);",
        "        } else {",
        "            st = BE_ERR_NO_SERVER; /* never dereference a NULL client */",
        "        }",
        "    }",
        "    BE_TRACE_CALL(BE_TRACE_LAYER_PROXY_C, "
        f"BE_FN_{macro_suffix(name)}, \"{name}\",",
        f"                  args, {len(args)}u, &ret, st, request_id);",
        "    (void)request_id; /* keep clean under BE_TRACE_DISABLED */",
        "    if (st < 0) {",
        "        be_value_release(&ret);",
        gen_proxy_error_return(ret),
        "    }",
    ]
    for i, arg in enumerate(args):
        if arg.get("kind") != "inout":
            continue
        t = arg["type"]
        lines.append(f"    if (arg{i}) (void){INOUT_ADAPTER[t]}(&args[{i}], arg{i});")
    lines.extend(gen_proxy_success_return(ret))
    lines.append("}")
    return lines


# ---------------------------------------------------------------------------
# server_dispatch.c
# ---------------------------------------------------------------------------

def gen_server_decl(i: int, arg: dict[str, Any], protos: dict[int, dict[str, Any]],
                    fn_name: str,
                    indent: str = "        ") -> tuple[list[str], str]:
    """Return declaration lines plus the C expression passed to the call."""
    kind = arg.get("kind")
    var = f"a{i}"
    if kind == "value":
        t = arg["type"]
        if t == "string":
            return ([f"{indent}const char *{var} = be_server_cstr(arena, &args[{i}]);"],
                    var)
        return ([f"{indent}{VALUE_CTYPE[t]} {var} = {VALUE_AS[t]}(&args[{i}]);"], var)
    if kind == "inout":
        t = arg["type"]
        return ([f"{indent}{VALUE_CTYPE[t]} {var} = "
                 f"({VALUE_CTYPE[t]}){VALUE_AS[t]}(&args[{i}]);"], "&" + var)
    if kind == "callback":
        proto = protos[int(arg["proto"])]
        tn = cb_typedef_name(proto)
        macro = macro_suffix(proto["name"])
        return ([
            f"{indent}void *raw{i} = NULL;",
            f"{indent}{tn} {var};",
            f"{indent}if (be_callbacks_token_to_fn(be_value_as_u64(&args[{i}]),",
            f"{indent}                             BE_PROTO_{macro}, &raw{i}) != 0",
            f"{indent}    || raw{i} == NULL) {{",
            f"{indent}    if (ret) *ret = be_value_void();",
            f"{indent}    be_server_call_info_set(\"{fn_name}\", \"{fn_name}\",",
            f"{indent}                             (int32_t)BE_ERR_CALLBACK, 0);",
            f"{indent}    return BE_ERR_CALLBACK;",
            f"{indent}}}",
            f"{indent}memcpy(&{var}, &raw{i}, sizeof({var}));",
        ], var)
    if kind == "string_array":
        return ([
            f"{indent}uint32_t n{i} = 0u;",
            f"{indent}char **{var} = (char **)(uintptr_t)be_server_string_array("
            f"arena, &args[{i}], &n{i});",
            f"{indent}(void)n{i};",
        ], var)
    if kind == "ptr":
        return ([f"{indent}void *{var} = be_server_void_ptr(&args[{i}]);"], var)
    raise Unsupported(f"arg kind {kind!r}")


def gen_server_case(func: dict[str, Any], protos: dict[int, dict[str, Any]],
                    degraded: str | None) -> tuple[str, str]:
    """Return (helper_name, helper_source)."""
    name = func["name"]
    fid = int(func["fn_id"])
    args = func.get("args", [])
    ret = func.get("ret", {})
    helper = f"be_gen_call_0x{fid:08x}"

    head = [
        f"/* {name} (fn_id 0x{fid:08X}) */",
        f"static int {helper}(be_arena *arena, be_value *args, uint32_t argc,",
        "                          be_value *ret)",
        "{",
    ]
    if degraded:
        head += [
            f"    (void)arena; (void)args; (void)argc;",
            "    if (ret) *ret = be_value_void();",
            f'    be_server_call_info_set("{name}", "{name}",',
            "                             (int32_t)BE_ERR_UNSUPPORTED, 0);",
            "    return BE_ERR_UNSUPPORTED;",
            "}",
        ]
        return helper, "\n".join(head)

    uses_arena = any(a.get("kind") == "value" and a.get("type") == "string"
                     or a.get("kind") == "string_array" for a in args)
    uses_args = bool(args)
    body = [
        f"    if (argc != {len(args)}u) {{",
        "        if (ret) *ret = be_value_void();",
        f'        be_server_call_info_set("{name}", "{name}",',
        "                                 (int32_t)BE_ERR_BAD_VALUE, 0);",
        "        return BE_ERR_BAD_VALUE;",
        "    }",
        f'    {{',
        f'        typedef {{RTYPE}} (*be_fn_t)({{PARAMS}});',
        "        be_fn_t fn;",
        "        int32_t lib_status = 0;",
        f'        fn = (be_fn_t)(uintptr_t)be_lib_symbol("{name}");',
        "        if (!fn) {",
        "            if (ret) *ret = be_value_void();",
        f'            be_server_call_info_set("{name}", "{name}",',
        "                                     (int32_t)BE_ERR_LIB_SYMBOL, 0);",
        "            return BE_ERR_LIB_SYMBOL;",
        "        }",
    ]

    decls: list[str] = []
    call_args: list[str] = []
    for i, arg in enumerate(args):
        d, expr = gen_server_decl(i, arg, protos, name)
        decls.extend(d)
        call_args.append(expr)

    ret_kind = ret.get("kind")
    call = "fn(" + ", ".join(call_args) + ")"

    body.extend(decls)
    if ret_kind == "void":
        body.append(f"        {call};")
        body.append("        if (ret) *ret = be_value_void();")
    elif ret_kind == "free_str":
        body.append(f"        {{ char *rv = {call};")
        body.append("          if (ret) *ret = be_gen_take_free_str_value(rv);")
        body.append("          else free(rv); }")
    elif ret_kind == "value":
        t = ret["type"]
        if t == "string":
            body.append(f"        {{ const char *rv = {call};")
            body.append("          if (ret) *ret = be_value_str(rv, "
                        "rv ? (uint32_t)strlen(rv) : 0u);")
            body.append("          lib_status = 0; }")
        elif t == "bool":
            body.append(f"        {{ bool rv = {call};")
            body.append("          if (ret) *ret = be_value_bool(rv ? 1 : 0);")
            body.append("          lib_status = rv ? 1 : 0; }")
        else:
            body.append(f"        {{ {VALUE_CTYPE[t]} rv = {call};")
            body.append(f"          if (ret) *ret = {VALUE_CTOR[t]}(rv);")
            body.append("          lib_status = (int32_t)rv; }")
    else:  # pragma: no cover
        raise Unsupported(f"server ret kind {ret_kind!r}")

    # inout values go back into the arg vector in argument order (protocol §3.2).
    for i, arg in enumerate(args):
        if arg.get("kind") != "inout":
            continue
        t = arg["type"]
        ctor = INOUT_CTOR[t]
        if t == "bool":
            body.append(f"        args[{i}] = {ctor}(a{i} ? 1 : 0);")
        else:
            body.append(f"        args[{i}] = {ctor}(a{i});")

    body.append(f'        be_server_call_info_set("{name}", "{name}", 0, lib_status);')
    body.append("        (void)lib_status;")
    body.append("    }")
    if not uses_arena:
        body.append("    (void)arena;")
    if not uses_args:
        body.append("    (void)args;")
    body.append("    return 0;")
    body.append("}")

    text = "\n".join(head + body)
    rtype = ret_ctype(ret)
    params = ", ".join(arg_ctype(a, protos) for a in args) or "void"
    text = text.replace("{RTYPE}", rtype).replace("{PARAMS}", params)
    return helper, text


# ---------------------------------------------------------------------------
# be_generated_callback_invoke (proxy side)
# ---------------------------------------------------------------------------

def gen_cb_arg_expr(i: int, arg: dict[str, Any]) -> str:
    kind = arg.get("kind")
    if kind == "value":
        t = arg["type"]
        if t == "string":
            return f"a[{i}].v.str"
        if t == "bool":
            return f"be_value_as_bool(&a[{i}]) != 0"
        return f"{VALUE_AS[t]}(&a[{i}])"
    if kind == "ptr":
        return (f"(void *)(uintptr_t)(a[{i}].kind == BE_VAL_PTR "
                f"? a[{i}].v.ptr : NULL)")
    raise Unsupported(f"callback arg kind {kind!r}")


def gen_cb_invoke(proto: dict[str, Any], protos: dict[int, dict[str, Any]]) -> list[str]:
    name = proto["name"]
    pid = int(proto["proto_id"])
    macro = macro_suffix(name)
    tn = cb_typedef_name(proto)
    args = proto.get("args", [])
    ret = proto.get("ret", {})
    fn = f"be_gen_cb_invoke_{pid:08x}"
    returns_string = ret.get("kind") == "inout" or (
        ret.get("kind") == "value" and ret.get("type") == "string")
    lines = [
        "",
        f"/* {name} (proto_id 0x{pid:08X}) */",
        f"static int {fn}(void *fn_raw, be_reader *r, be_writer *w, void *user)",
        "{",
        "    be_arena *arena;",
        f"    be_value a[{max(1, len(args))}];",
        f"    {tn} fn;",
        "    int rc;",
        "    (void)user;",
        "    if (!fn_raw || !r) return BE_ERR_CALLBACK;",
        "    arena = be_arena_create(1024u);",
        "    if (!arena) return BE_ERR_INTERNAL;",
        "    memcpy(&fn, &fn_raw, sizeof(fn));",
    ]
    if not args:
        lines.append("    (void)a;")
    for i in range(len(args)):
        lines += [
            f"    if (be_reader_value_ex(r, &a[{i}], arena) != 0) {{",
            "        be_arena_destroy(arena);",
            "        return BE_ERR_DECODE;",
            "    }",
        ]
    call = "fn(" + ", ".join(gen_cb_arg_expr(i, a) for i, a in enumerate(args)) + ")"
    if returns_string:
        lines += [
            f"    {{ const char *rv = {call};",
            "      if (w) {",
            "          be_value out = be_value_str(rv, rv ? (uint32_t)strlen(rv) : 0u);",
            "          if (be_writer_value(w, &out) != 0) rc = BE_ERR_ENCODE;",
            "          else rc = 1;",
            "      } else {",
            "          rc = 1;",
            "      } }",
        ]
    else:
        lines += [f"    {call};", "    (void)w;", "    rc = 0;"]
    lines += [
        "    be_arena_destroy(arena);",
        "    return rc;",
        "}",
    ]
    return lines


# ---------------------------------------------------------------------------
# full renderers
# ---------------------------------------------------------------------------

def analyze(api: dict[str, Any]) -> tuple[dict[int, str], dict[int, str]]:
    pd = proto_by_id(api)
    degraded_funcs: dict[int, str] = {}
    degraded_protos: dict[int, str] = {}
    for f in api["funcs"]:
        problem = func_problem(f, pd)
        if problem:
            degraded_funcs[int(f["fn_id"])] = problem
    for p in api["protos"]:
        problem = proto_problem(p, pd)
        if problem:
            degraded_protos[int(p["proto_id"])] = problem
    return degraded_funcs, degraded_protos


def render_proxy_exports(api: dict[str, Any], degraded: dict[int, str]) -> str:
    pd = proto_by_id(api)
    funcs = sorted(api["funcs"], key=lambda f: int(f["fn_id"]))
    protos = sorted(api["protos"], key=lambda p: int(p["proto_id"]))

    parts = [
        BANNER.format(file="generated/proxy_exports.c",
                      version=GENERATOR_VERSION,
                      counts=f"* {len(funcs)} exported browser_engine_* wrappers, "
                             f"{len(protos)} callback invokers."),
        '#include <stdbool.h>\n'
        '#include <stddef.h>\n'
        '#include <stdint.h>\n'
        '#include <stdlib.h>\n'
        '#include <string.h>\n'
        '\n'
        '#include "common/protocol.h"\n'
        '#include "common/values.h"\n'
        '#include "proxy/runtime.h"\n'
        '#include "proxy/callbacks.h"\n'
        '#include "proxy/special.h"\n'
        '#include "proxy/adapters.h"\n'
        '#include "generated/fn_ids.h"\n'
        '#include "generated/callbacks.h"\n'
        '\n'
        '#ifndef BE_BROWSER_ERROR_UNAVAILABLE\n'
        '#error "common/protocol.h is missing BE_BROWSER_ERROR_UNAVAILABLE"\n'
        '#endif\n',
        "\n/* ================================================================= */",
        "/* weak fallbacks for Wave-2 helpers (see docs/rpc-bridge/INTERFACES.md §6.1) */",
        "/* ================================================================= */",
    ]
    parts.extend(emit_proxy_helpers(api))

    # free_str helper on the server side is separate; proxy only needs adapters.

    parts.append("\n/* ================================================================= */")
    parts.append("/* callback invocation decoders (proto_id -> exact C prototype)       */")
    parts.append("/* ================================================================= */")
    cb_cases = []
    cb_impls = []
    for proto in protos:
        if int(proto["proto_id"]) in degraded:
            cb_cases.append((int(proto["proto_id"]), None))
            continue
        impl = gen_cb_invoke(proto, pd)
        fn = f"be_gen_cb_invoke_{int(proto['proto_id']):08x}"
        cb_impls.extend(impl)
        cb_cases.append((int(proto["proto_id"]), fn))

    parts.extend(cb_impls)
    parts += [
        "",
        "/* Entry point used by proxy/callbacks.c (T04) for every CALLBACK. */",
        "int be_generated_callback_invoke(uint32_t proto_id, void *fn,",
        "                                 be_reader *r, be_writer *w, void *user)",
        "{",
        "    switch (proto_id) {",
    ]
    for pid, fn in cb_cases:
        if fn is None:
            parts.append(f"    case BE_PROTO_{macro_suffix(_proto_name(api, pid))}:")
            parts.append("        return BE_ERR_UNSUPPORTED;")
        else:
            parts.append(f"    case BE_PROTO_{macro_suffix(_proto_name(api, pid))}:")
            parts.append(f"        return {fn}(fn, r, w, user);")
    parts += [
        "    default:",
        "        return BE_ERR_NOT_FOUND;",
        "    }",
        "}",
    ]

    parts.append("\n/* ================================================================= */")
    parts.append("/* exported wrappers (sorted by fn_id; names/ABI from api.json)       */")
    parts.append("/* ================================================================= */")
    for f in funcs:
        parts.extend(gen_proxy_func(f, pd, degraded.get(int(f["fn_id"]))))
    parts.append("")
    return "\n".join(parts)


def _proto_name(api: dict[str, Any], pid: int) -> str:
    for p in api["protos"]:
        if int(p["proto_id"]) == pid:
            return p["name"]
    raise KeyError(pid)


def render_server_dispatch(api: dict[str, Any], degraded: dict[int, str],
                           degraded_protos: dict[int, str]) -> str:
    pd = proto_by_id(api)
    funcs = sorted(api["funcs"], key=lambda f: int(f["fn_id"]))
    protos = sorted(api["protos"], key=lambda p: int(p["proto_id"]))
    used_helpers = set()
    if any(f["ret"].get("kind") == "free_str" for f in funcs):
        used_helpers.add("take_free_str")

    parts = [
        BANNER.format(file="generated/server_dispatch.c",
                      version=GENERATOR_VERSION,
                      counts=f"* {len(funcs)} exact-signature call sites, "
                             f"{len(protos)} callback protos."),
        '#include <stdbool.h>\n'
        '#include <stddef.h>\n'
        '#include <stdint.h>\n'
        '#include <stdlib.h>\n'
        '#include <string.h>\n'
        '\n'
        '#include "common/protocol.h"\n'
        '#include "common/values.h"\n'
        '#include "server/runtime.h"\n'
        '#include "server/callbacks.h"\n'
        '#include "server/special.h"\n'
        '#include "server/adapters.h"\n'
        '#include "generated/fn_ids.h"\n'
        '#include "generated/callbacks.h"\n',
        "\n/* ================================================================= */",
        "/* weak fallbacks (T02 registry, T04 closures, T06 adapters)          */",
        "/* ================================================================= */",
    ]
    parts.extend(emit_server_helpers(api, used_helpers))

    parts.append("\n/* ================================================================= */")
    parts.append("/* name tables (used by trace and by the special registry)           */")
    parts.append("/* ================================================================= */")
    parts += [
        "const char *be_generated_fn_name(uint32_t fn_id)",
        "{",
        "    switch (fn_id) {",
    ]
    for f in funcs:
        parts.append(f'    case BE_FN_{macro_suffix(f["name"])}: return "{f["name"]}";')
    parts += ["    default: return NULL;", "    }", "}", ""]
    parts += [
        "const char *be_generated_proto_name(uint32_t proto_id)",
        "{",
        "    switch (proto_id) {",
    ]
    for p in protos:
        parts.append(f'    case BE_PROTO_{macro_suffix(p["name"])}: return "{p["name"]}";')
    parts += ["    default: return NULL;", "    }", "}", ""]

    parts.append("/* ================================================================= */")
    parts.append("/* per-function exact-signature call sites                            */")
    parts.append("/* ================================================================= */")
    helpers: list[tuple[int, str]] = []
    for f in funcs:
        helper, text = gen_server_case(f, pd, degraded.get(int(f["fn_id"])))
        helpers.append((int(f["fn_id"]), helper))
        parts.append("")
        parts.append(text)

    parts.append("")
    parts.append("/* ================================================================= */")
    parts.append("/* dispatcher                                                          */")
    parts.append("/* ================================================================= */")
    parts += [
        "int be_dispatch_generated(uint32_t fn_id, be_value *args, uint32_t argc,",
        "                          be_value *ret)",
        "{",
        "    be_arena *arena;",
        "    const char *fn_name;",
        "    int rc;",
        "    if (argc != 0u && !args) return BE_ERR_BAD_VALUE;",
        "    arena = be_arena_create(4096u);",
        "    if (!arena) return BE_ERR_INTERNAL;",
        "    /* Direct callers (tests, T02 fallback) still get special handlers;",
        "     * the frozen lookup order keeps them before dispatch.  Unknown ids",
        "     * skip the registry so a NULL name never reaches T02. */",
        "    fn_name = be_generated_fn_name(fn_id);",
        "    if (fn_name) {",
        "        rc = be_special_try_call(fn_id, fn_name, args, argc, ret);",
        "        if (rc == 1) {",
        "            be_server_call_info_set(fn_name, fn_name, 0, 0);",
        "            be_arena_destroy(arena);",
        "            return 0;",
        "        }",
        "        if (rc < 0) {",
        "            be_server_call_info_set(fn_name, fn_name, rc, 0);",
        "            be_arena_destroy(arena);",
        "            return rc;",
        "        }",
        "    }",
        "    switch (fn_id) {",
    ]
    for fid, helper in helpers:
        parts.append(f"    case 0x{fid:08X}u: rc = {helper}(arena, args, argc, ret); break;")
    parts += [
        "    default:",
        "        be_server_call_info_set(fn_name, NULL, (int32_t)BE_ERR_UNKNOWN_FN, 0);",
        "        rc = BE_ERR_UNKNOWN_FN;",
        "        break;",
        "    }",
        "    be_arena_destroy(arena);",
        "    return rc;",
        "}",
        "",
    ]
    return "\n".join(parts)


def build_outputs(api: dict[str, Any]) -> tuple[dict[str, str], dict[int, str], dict[int, str]]:
    degraded, degraded_protos = analyze(api)
    outputs = {
        "fn_ids.h": render_fn_ids(api),
        "callbacks.h": render_callbacks_h(api),
        "proxy_exports.c": render_proxy_exports(api, degraded),
        "server_dispatch.c": render_server_dispatch(api, degraded, degraded_protos),
    }
    return outputs, degraded, degraded_protos


# ---------------------------------------------------------------------------
# atomic write under flock
# ---------------------------------------------------------------------------

def write_outputs(out_dir: pathlib.Path, outputs: dict[str, str]) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    # flock the output directory itself: no lock artifact is left in the tree,
    # and every writer for this directory serialises on the same inode.
    lock_fd = os.open(out_dir, os.O_RDONLY | getattr(os, "O_DIRECTORY", 0))
    try:
        fcntl.flock(lock_fd, fcntl.LOCK_EX)
        for name in sorted(outputs):
            target = out_dir / name
            fd, tmp_name = tempfile.mkstemp(prefix=name + ".tmp.", dir=out_dir)
            try:
                with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as fh:
                    fh.write(outputs[name])
                    fh.flush()
                    os.fsync(fh.fileno())
                os.chmod(tmp_name, 0o644)
                os.replace(tmp_name, target)
            except BaseException:
                try:
                    os.unlink(tmp_name)
                except OSError:
                    pass
                raise
        fcntl.flock(lock_fd, fcntl.LOCK_UN)
    finally:
        os.close(lock_fd)


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def print_degraded(api: dict[str, Any], degraded: dict[int, str],
                   degraded_protos: dict[int, str]) -> None:
    names = {int(f["fn_id"]): f["name"] for f in api["funcs"]}
    pnames = {int(p["proto_id"]): p["name"] for p in api["protos"]}
    if not degraded and not degraded_protos:
        print("gen_api: no degraded mappings "
              f"({len(api['funcs'])} funcs / {len(api['protos'])} protos)")
        return
    for fid in sorted(degraded):
        print(f"degraded func  {names.get(fid, '?')} (0x{fid:08X}): {degraded[fid]}")
    for pid in sorted(degraded_protos):
        print(f"degraded proto {pnames.get(pid, '?')} (0x{pid:08X}): {degraded_protos[pid]}")


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(
        description="Generate the libbrowserengine RPC bridge glue from api.json")
    ap.add_argument("--api", default=str(DEFAULT_API),
                    help="api.json path (default: common/api.json)")
    ap.add_argument("--out", default=str(DEFAULT_OUT),
                    help="output directory containing the generated/ files "
                         "(default: generated)")
    ap.add_argument("--check", action="store_true",
                    help="verify the output directory is up to date; write nothing")
    ap.add_argument("--list-degraded", action="store_true",
                    help="print functions/protos that fall back to an error stub")
    args = ap.parse_args(argv)

    api_path = pathlib.Path(args.api).resolve()
    out_dir = pathlib.Path(args.out).resolve()

    api = load_and_validate(api_path)
    outputs, degraded, degraded_protos = build_outputs(api)

    if args.list_degraded:
        print_degraded(api, degraded, degraded_protos)
        # --list-degraded alone only reports; combine with --check to verify.
        if not args.check:
            return 0

    if args.check:
        rc = 0
        missing = []
        for name in sorted(outputs):
            target = out_dir / name
            try:
                actual = target.read_text(encoding="utf-8")
            except FileNotFoundError:
                missing.append(name)
                print(f"gen_api: MISSING {target}", file=sys.stderr)
                rc = 1
                continue
            if actual != outputs[name]:
                print(f"gen_api: STALE {target} (regenerate with "
                      f"python3 tools/gen_api.py)", file=sys.stderr)
                rc = 1
            else:
                print(f"gen_api: {target.name}: ok "
                      f"({len(outputs[name].encode('utf-8'))} bytes)")
        if missing and not rc:
            rc = 1
        if rc == 0:
            print(f"gen_api: check ok: {len(outputs)} files, "
                  f"{len(api['funcs'])} funcs, {len(api['protos'])} protos, "
                  f"{len(degraded)} degraded funcs, "
                  f"{len(degraded_protos)} degraded protos")
        return rc

    write_outputs(out_dir, outputs)
    print(f"gen_api: wrote {len(outputs)} files to {out_dir} "
          f"({len(api['funcs'])} funcs, {len(api['protos'])} protos, "
          f"{len(degraded)} degraded)")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except BrokenPipeError:  # pragma: no cover
        sys.exit(2)
