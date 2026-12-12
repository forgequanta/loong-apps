# packaging/ — T22

原生 Electron + RPC 桥的打包目录。本目录由 T22 维护；T00 只创建了占位。

## 一键打包

```bash
cd scripts/baidunetdisk-8.11.2/rpc-bridge
export BE_TASK=T22
./build.sh --full --out build/T22
bash packaging/repack-native.sh --stage build/T22/stage --out packaging/build
```

产物：

```text
packaging/build/baidunetdisk_8.11.2+rpc1_loong64.deb
packaging/build/baidunetdisk_8.11.2+rpc1_loong64.deb.sha256
packaging/build/T22-manifest.txt
```

`build/` 已被 gitignore；stage 和 deb 都不入库。

## 约定

- 安装目录用 `APP_DIR=${APP_DIR:-/opt/baidunetdisk}`，运行时 C 代码不硬编码；
  打包脚本通过 `--app-dir DIR` 决定包内前缀并重写 desktop/context-menu 的
  `Exec=`。
- 保留百度 x86 helper（`netdisk_service`、`baidunetdiskhost`、`libplayer`、
  `libkernel`、`libminosagent` 等）。
- 替换后的 `libbrowserengine.so` 是 loong64 代理，原始库改名为
  `libbrowserengine-x86_64.so`；`be-server` 是 x86_64 RPC 服务。
- x86 的 Electron 媒体库放在 `<APP_DIR>/x86_64/`，供 be-server 使用。
- 详细依赖核对、检查项和人工验收见 `docs/rpc-bridge/notes/T22.md`。
