# Baidu Netdisk 8.11.2 — in-process Weft bridge (loong64)

Replaces the RPC process bridge and the NBL-based bridge with **Weft**
(<https://github.com/forgequanta/weft>): the loong64 Electron process loads the x86_64
`libbrowserengine.so` engine into its own address space through Weft and calls
it with generated wrapper stubs.  No NBL binaries are loaded, linked or shipped.

## Layout

- `tools/gen_shim.py` — deterministic generator from
  `../rpc-bridge/common/api.json` → `generated/weft_shim.c`
  (385 `browser_engine_*` exports + 143 callback proto signatures)
- `runtime/weft_runtime.{h,c}` — lazy `weft_load`/`weft_dlopen`, `dladdr`-based
  app dir discovery, guest path defaults, callback registration through
  `weft_register_hostfunc`
- `build.sh` — builds `build/weft/libbrowserengine.so` plus stripped copies of
  `libweft.so` / `libweft-engine.so` / `weft-exec` in `build/weft/weft/`
- `packaging/repack-weft.sh` — assembles the app stage / `.deb` (`+weft1`) and
  verifies the package (386 export check, stripped libs, no NBL/be-server)
- `tests/smoke.sh` — launches the staged app under Xvfb and verifies the window,
  engine version (`1.3.7.42`), in-process `libweft-engine.so` mapping, callback
  side effects and absence of `be-server`/sockets

## Build

```sh
# requires a built Weft tree (https://github.com/forgequanta/weft);
# default is the sibling ../../../../weft directory, override with WEFT_DIR
cd scripts/baidunetdisk-8.11.2/weft-bridge
./build.sh

# stage + deb
bash packaging/repack-weft.sh --stage build/stage --out build/deb --version +weft1
bash tests/smoke.sh build/stage/opt/baidunetdisk
```

## Runtime architecture

```text
Electron main/renderer (loong64)
  koffi.load("<APP_DIR>/libbrowserengine.so")   ← generated Weft shim
    ├── links libweft.so via RPATH $ORIGIN/weft
    ├── weft_load(cfg) → libweft-engine.so from same $ORIGIN
    ├── guest fork/exec of x86 helpers → $ORIGIN/weft-exec
    ├── weft_dlopen("<APP_DIR>/libbrowserengine-x86_64.so")
    ├── wrapper → weft_dlsym_with_signature(...) wrapper stub
    └── host pointers / callbacks / inout / FreeStr passed directly
```

No `be-server`, socket, framing, token table or `uv_async` pump. Callback
pointers are registered with `weft_register_hostfunc` using the signature from
the frozen `api.json` proto; `browser_engine_free` is forwarded to the x86
library so Koffi's `disposable("FreeStr", ..., browser_engine_free)` frees in
the same guest allocator.

`libweft.so`, `libweft-engine.so`, and `weft-exec` are copied from the Weft
build and stripped before packaging (about 260 KiB + 30 MiB + 66 KiB, down
from the unstripped build).

## Environment overrides

- `BE_LIB_PATH` — x86 engine path (default:
  `<shim dir>/libbrowserengine-x86_64.so`)
- `BE_WEFT_LIBRARY_PATH` — guest x86 path; default built from app dir +
  `/usr/gnemul/lat-x86_64`
- `BE_WEFT_DYNAREC=0|1` — interpreter/dynarec override (default: 1; use 0
  only for interpreter debugging)
- `BE_WEFT_EXIT_POLICY=park|linux|return-error` — Weft guest exit policy
  (default: `park`; the Baidu engine's background `ExitManager` thread calls
  x86 `exit(0)`, and parking it keeps Electron alive)
- `BE_WEFT_HOST_SIGNAL=1` — set `host_dispatch_signal=1`
- `BE_WEFT_TRACE=1` — enable Weft trace
- `BE_WEFT_LOG=1` / `BE_DEBUG=1` — stderr diagnostics
