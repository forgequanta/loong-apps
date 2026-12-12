# tests/groups/ — 功能组测试

- `g1_auth/`、`g2_filelist/`、… 对应 G1..G7；
- 每个组只写自己的目录；
- 用 `tests/replay_server.py` 按 fn_id 返回 fixture，可发 CALLBACK；
- 运行：`./tests/run_all.sh --suite g1_auth`。
