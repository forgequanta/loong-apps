# groups/ — 功能组（G1..G7）

每个文件同时编进 proxy 和 server，用 `-DBE_PROXY` / `-DBE_SERVER`
区分。只放“注册特殊处理”，不直接依赖两侧私有结构：

```c
#include "proxy/special.h"   /* 或 server/special.h；宏相同 */
static int g1_global_init(be_value *args, uint32_t argc, be_value *ret, void *user) {
#ifdef BE_PROXY
    ...
#else
    ...
#endif
    return 0;
}
BE_REGISTER_SPECIAL("browser_engine_global_init", g1_global_init);
```

构建：`./build.sh --group g1 --out build/G1`。
测试：`./tests/run_all.sh --suite g1_auth`。
