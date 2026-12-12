# tests/mock/ — 任务私有 mock

文件名必须带任务号，避免并行覆盖：

- `mock_<taskid>_*.c`（例如 `mock_t02_lib.c`）
- `mock_<taskid>_*.py`（例如 `mock_t05_server.py`）
- T18 的共享 `mock_abi.c` 由 T18 维护。

不要在这里放可写共享 fixture；每个测试用自己的唯一临时目录。
