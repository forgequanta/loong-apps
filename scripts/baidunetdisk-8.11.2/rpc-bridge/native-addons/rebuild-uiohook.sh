#!/usr/bin/env bash
#
# Rebuild only uiohook-napi for loong64 Electron 22.3.27.
#
# This is a thin wrapper around build.sh so the compile command lives in one
# place.  Results land at:
#
#   native-addons/build/addons/uiohook-napi/build/Release/uiohook_napi.node
#
# and are staged into the app.asar tree by `build.sh`.
#
# The historical node-gyp invocation is equivalent to what this does:
#
#   npm_config_runtime=electron npm_config_target=22.3.27 \
#   npm_config_disturl=https://electronjs.org/headers \
#   npm_config_arch=loong64 node-gyp rebuild
#
# uiohook-napi 1.5.4 is a plain N-API addon (napi_register_module_v1), so the
# Electron headers are used for the include path only; no V8 ABI is involved.

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

BE_T07_ONLY=uiohook exec bash "${HERE}/build.sh" "$@"
