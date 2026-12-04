# IntelliJ IDEA 2026.3.1 LoongArch64 构建附件

配套文档：

```text
../../docs/intellij-idea-2026.3.1-loong64-build.md
```

文件：

| 文件 | 用途 |
| --- | --- |
| `loongarch64-2026.3.1.patch` | 应用到 `Glavo/JetBrains-IDE-Multiarch` 的全部修改 |
| `natives-linux-loongarch64.zip` | 已构建好的 LoongArch64 原生库，放到 `resources/` 即可 |
| `libwebp_java_wrap.c` | WebP JNI 包装源码，供从源码重建时使用 |

SHA256：

```text
edcd8da73ab1c9af19432624192e1de9e7b533b3b67f6b4a5f5bb3306860ff60  loongarch64-2026.3.1.patch
cadaceec3e0ec5f79abb3dc5c8c21e9d67498841c22bd9f44ee081f872b0c009  natives-linux-loongarch64.zip
3962f3d121d15ede19c7304508d2c841b85f916ef055c3923ef79dc59a317b6f  libwebp_java_wrap.c
```

基本使用：

```bash
cd ~/workspace/JetBrains-IDE-Multiarch
git checkout b71ca08f1cca08f4250028d16606b5bcf388f19e
git apply /path/to/loong-apps/scripts/idea-2026.3.1/loongarch64-2026.3.1.patch

mkdir -p resources
cp /path/to/loong-apps/scripts/idea-2026.3.1/natives-linux-loongarch64.zip resources/

export JAVA_HOME=/usr/lib/jvm/java-21-openjdk-loong64
./gradlew createDebIU-loong64
```
