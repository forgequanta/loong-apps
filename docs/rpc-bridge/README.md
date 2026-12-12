# RPC 桥接文档索引

| 文件 | 作用 |
| --- | --- |
| `INTERFACES.md` | **T00 冻结的共享接口**：协议、值编码、回调 token、特殊注册、构建/测试规则、所有权矩阵 |
| `notes/<task-id>.md` | 每个任务的笔记（做了什么、命令、结果、降级、人工验收） |
| `notes/T00.md` | T00 的完成记录与验收输出 |
| `degradations/TEMPLATE.md` | 降级记录模板（字段见任务书 §0.4） |
| `degradations/<task-id>.md` | 有降级的任务各自一份 |
| `DEGRADATIONS.md` | T24 汇总（只有 T24 写） |

代码与测试骨架在：

```text
scripts/baidunetdisk-8.11.2/rpc-bridge/
```

快速验收（T00）：

```bash
cd scripts/baidunetdisk-8.11.2/rpc-bridge
python3 tools/check_spec.py
bash -n build.sh && bash -n tests/run_all.sh
./build.sh --check
./tests/run_all.sh --suite interface
```
