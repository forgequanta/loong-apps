# tests/integration/ — T20

需要真实 Electron/X11 的集成测试。不会进入 `--all`；必须显式
`--suite integration`，设置 `DISPLAY`（或 `BE_ALLOW_NO_DISPLAY=1`），
并通过 `flock` GUI 锁串行执行。staging 使用 `build/T20/stage`。
