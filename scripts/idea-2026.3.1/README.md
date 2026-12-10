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
| `prepare-jdk25u.sh` | 下载 lsyes/jdk25u 的优化版 JDK 25 并转换成 IDE 构建所需的 tar.gz；`--install` 可升级系统 JDK 25 |

SHA256：

```text
7d763efb647ff6911eb1f63a1794369c6129b9a4d6f14e0f1fdbea3f6d962297  loongarch64-2026.3.1.patch
cadaceec3e0ec5f79abb3dc5c8c21e9d67498841c22bd9f44ee081f872b0c009  natives-linux-loongarch64.zip
3962f3d121d15ede19c7304508d2c841b85f916ef055c3923ef79dc59a317b6f  libwebp_java_wrap.c
7ba0a898ef3798eb176d9d0f1b5d93dace99c94fa2509e1ad04ed86ffb82231a  prepare-jdk25u.sh
```

基本使用：

```bash
cd ~/workspace/JetBrains-IDE-Multiarch
git checkout b71ca08f1cca08f4250028d16606b5bcf388f19e
git apply /path/to/loong-apps/scripts/idea-2026.3.1/loongarch64-2026.3.1.patch

mkdir -p resources
cp /path/to/loong-apps/scripts/idea-2026.3.1/natives-linux-loongarch64.zip resources/

# 生成 build/download/jdk/openjdk-25.0.5+7-ls-linux-loongarch64.tar.gz
/path/to/loong-apps/scripts/idea-2026.3.1/prepare-jdk25u.sh

export JAVA_HOME=/usr/lib/jvm/java-21-openjdk-loong64
./gradlew createDebIU-loong64
```

如果系统里的 JDK 25 是 Loongnix 自带的 Zero 版，可以一起升级：

```bash
sudo /path/to/loong-apps/scripts/idea-2026.3.1/prepare-jdk25u.sh --install
```
