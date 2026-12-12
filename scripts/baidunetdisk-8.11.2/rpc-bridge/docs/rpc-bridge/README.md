# 文档位置

RPC 桥接的共享接口说明、任务笔记和降级记录统一放在仓库根目录：

```text
docs/rpc-bridge/
  INTERFACES.md              # T00 冻结的接口说明
  notes/<task-id>.md         # 每个任务的笔记
  degradations/TEMPLATE.md   # 降级模板
  degradations/<task-id>.md  # 有降级才创建
  DEGRADATIONS.md            # T24 汇总
```

原因：任务书 §2.5 要求 subagent 只读“任务书 + docs/rpc-bridge/INTERFACES.md”，
从仓库根目录访问更直接；本目录保留为指向说明。
