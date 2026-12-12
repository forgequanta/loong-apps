# Reference binding.gyp for @baidu/electron-panel-window 1.0.6 on Linux.
#
# build.sh does not run node-gyp (that would require downloading Electron
# headers on every run); it invokes the compiler directly with the same
# inputs.  This file documents the equivalent gyp target and can be used with
# node-gyp for comparison:
#
#   npm_config_runtime=electron npm_config_target=22.3.27 \
#   npm_config_disturl=https://electronjs.org/headers \
#   npm_config_arch=loong64 node-gyp rebuild
{
    "targets": [
        {
            "target_name": "NativeExtension",
            "sources": [
                "NativeExtension.cc",
                "functions_linux.cc"
            ],
            "include_dirs": [
                "<!(node -e \"require('nan')\")"
            ],
            "link_settings": {
                "libraries": [
                    "-lX11"
                ]
            },
            "cflags_cc": [
                "-std=c++17"
            ]
        }
    ]
}
