#!/usr/bin/env bash
#
# 将百度网盘 amd64 deb 重新打包为可在 Loongnix 25（loong64 + LATX）上
# 安装并运行的 deb。
#
# 用法:
#   ./repack.sh [原始 deb 路径] [-o 输出目录]
#
# 示例:
#   ./repack.sh ~/下载/baidunetdisk_8.11.2_amd64.deb
#   ./repack.sh -o /tmp ~/下载/baidunetdisk_8.11.2_amd64.deb
#
# 脚本会做这些事:
#   1. 把 Architecture 从 amd64 改成 loong64；
#   2. 把依赖改成 LATX 运行所需的本机包；
#   3. 把 LATX 的 x86_64 运行环境里缺少的 gtkmm 库打包进 /opt/baidunetdisk；
#   4. 重新生成 md5sums，并用 xz 重新压缩。
#
# 不需要 root。生成的 deb 最后用 apt 安装即可。
#
# 依赖: dpkg-deb, curl, tar, xz-utils, lat, i386-runtime-extra
# 目标系统: Loongnix GNU/Linux 25 / loong64

set -euo pipefail

readonly SCRIPT_NAME=${0##*/}
readonly APP_PKG="baidunetdisk"
readonly APP_DIRNAME="baidunetdisk"
readonly TARGET_ARCH="loong64"
readonly VER_SUFFIX="+latx1"
readonly REPACK_DEPS="lat, i386-runtime-extra, desktop-file-utils, xdg-utils"
readonly TARGET_DESC="百度网盘"
readonly TARGET_LONG_DESC="百度网盘 Linux 客户端（x86_64 版本，通过 LATX 在 loong64 上运行）。"

# LATX 环境缺失的 x86_64 gtkmm 运行库。
# 版本来自 Debian 10（buster），和 Loongnix 自带 /usr/gnemul/lat-x86_64
# 的 glibc 2.28 / glib 2.58 兼容。
readonly GTKMM_LIBS=(
  "libgtkmm-2.4.so.1"
  "libgdkmm-2.4.so.1"
  "libglibmm-2.4.so.1"
  "libgiomm-2.4.so.1"
  "libglibmm_generate_extra_defs-2.4.so.1"
  "libatkmm-1.6.so.1"
  "libpangomm-1.4.so.1"
  "libcairomm-1.0.so.1"
)

declare -rA GTKMM_DEBS=(
  ["libgtkmm-2.4-1v5_2.24.5-4_amd64.deb"]="https://archive.debian.org/debian/pool/main/g/gtkmm2.4/libgtkmm-2.4-1v5_2.24.5-4_amd64.deb"
  ["libglibmm-2.4-1v5_2.58.0-2_amd64.deb"]="https://archive.debian.org/debian/pool/main/g/glibmm2.4/libglibmm-2.4-1v5_2.58.0-2_amd64.deb"
  ["libatkmm-1.6-1v5_2.28.0-2_amd64.deb"]="https://archive.debian.org/debian/pool/main/a/atkmm1.6/libatkmm-1.6-1v5_2.28.0-2_amd64.deb"
  ["libpangomm-1.4-1v5_2.42.0-2_amd64.deb"]="https://archive.debian.org/debian/pool/main/p/pangomm/libpangomm-1.4-1v5_2.42.0-2_amd64.deb"
  ["libcairomm-1.0-1v5_1.12.0-1+b1_amd64.deb"]="https://archive.debian.org/debian/pool/main/c/cairomm/libcairomm-1.0-1v5_1.12.0-1+b1_amd64.deb"
)

declare -rA GTKMM_SHA256=(
  ["libgtkmm-2.4-1v5_2.24.5-4_amd64.deb"]="206d7b26cfc37a4dd4031cf107f8c3c4d7269d6140a09593374c7ebcf9f4bfe6"
  ["libglibmm-2.4-1v5_2.58.0-2_amd64.deb"]="48f9f7006d10a9c9402e4b643ed1731ac90283fbf477bce094c1e9009e333741"
  ["libatkmm-1.6-1v5_2.28.0-2_amd64.deb"]="f308606d9018320a8a46dea5cac1a8496a207fd3eae93669a7e3f148f1a05c91"
  ["libpangomm-1.4-1v5_2.42.0-2_amd64.deb"]="b26902543db9b686d1dde3c9c3cd30faf189b5d82eba7657b8eb48ba4da90b5e"
  ["libcairomm-1.0-1v5_1.12.0-1+b1_amd64.deb"]="239e327a92c44a47cf9b3f3f029ab5982b5f1d925296d48c94cb49dbd95e1da4"
)

WORK_DIR=""
cleanup() {
  if [[ -n "$WORK_DIR" ]]; then
    rm -rf "$WORK_DIR"
  fi
}
trap cleanup EXIT

info() { printf '[repack] %s\n' "$*"; }
warn() { printf '[repack] 警告: %s\n' "$*" >&2; }
die()  { printf '[repack] 错误: %s\n' "$*" >&2; exit 1; }

usage() {
  cat <<EOF
用法: $SCRIPT_NAME [原始 deb 路径] [-o 输出目录]

参数:
  原始 deb 路径   百度网盘 amd64 安装包；省略时自动在 ~/下载、~/Downloads
                  中查找最新的 baidunetdisk_*_amd64.deb
  -o, --out-dir   输出目录；默认与原始 deb 相同
  -h, --help      显示帮助

示例:
  $SCRIPT_NAME ~/下载/baidunetdisk_8.11.2_amd64.deb
  $SCRIPT_NAME -o /tmp ~/下载/baidunetdisk_8.11.2_amd64.deb
EOF
}

find_default_src() {
  local d f
  local -a files=()
  for d in "$HOME/下载" "$HOME/Downloads"; do
    [[ -d "$d" ]] || continue
    while IFS= read -r -d '' f; do
      files+=("$f")
    done < <(find "$d" -maxdepth 1 -type f -name 'baidunetdisk_*_amd64.deb' -print0)
  done
  ((${#files[@]} > 0)) || return 1
  printf '%s\0' "${files[@]}" | xargs -0 ls -1t | awk 'NR == 1'
}

check_space() {
  local dir=$1
  local need_kb=${2:-2000000}
  local avail_kb
  avail_kb=$(df -Pk "$dir" | awk 'NR == 2 { print $4 }')
  [[ -n "$avail_kb" ]] || die "无法读取 $dir 的磁盘空间"
  if ((avail_kb < need_kb)); then
    die "临时目录 $dir 空间不足：需要约 $((need_kb / 1024)) MiB，当前可用 $((avail_kb / 1024)) MiB"
  fi
}

has_all_gtkmm_libs() {
  local dir=$1
  local latx_root=$2
  local lib
  for lib in "${GTKMM_LIBS[@]}"; do
    if [[ -e "$dir/$lib" ]]; then
      continue
    fi
    if [[ -e "$latx_root/lib/x86_64-linux-gnu/$lib" ]] ||
       [[ -e "$latx_root/usr/lib/x86_64-linux-gnu/$lib" ]]; then
      continue
    fi
    return 1
  done
  return 0
}

download_gtkmm_debs() {
  local cache_dir=$1
  local file url expected actual
  mkdir -p "$cache_dir"

  for file in "${!GTKMM_DEBS[@]}"; do
    url=${GTKMM_DEBS[$file]}
    expected=${GTKMM_SHA256[$file]}

    if [[ ! -f "$cache_dir/$file" ]]; then
      info "下载 x86_64 兼容库: $file"
      curl -fsSL --retry 3 --connect-timeout 15 -o "$cache_dir/$file.part" "$url"
      mv -f "$cache_dir/$file.part" "$cache_dir/$file"
    fi

    actual=$(sha256sum "$cache_dir/$file" | awk '{ print $1 }')
    if [[ "$actual" != "$expected" ]]; then
      rm -f "$cache_dir/$file"
      die "校验失败: $cache_dir/$file（期望 $expected，实际 $actual）"
    fi
  done
}

rewrite_description() {
  local control=$1
  awk -v desc="$TARGET_DESC" -v long_desc="$TARGET_LONG_DESC" '
    /^Description:/ {
      print "Description: " desc
      print " " long_desc
      in_desc = 1
      next
    }
    in_desc && /^[[:space:]]/ { next }
    { in_desc = 0; print }
  ' "$control" > "$control.new"
  mv -f "$control.new" "$control"
}

main() {
  local src=""
  local out_dir=""

  while (($# > 0)); do
    case "$1" in
      -h|--help)
        usage
        exit 0
        ;;
      -o|--out-dir)
        [[ $# -ge 2 ]] || die "$1 需要一个目录参数"
        out_dir=$2
        shift 2
        ;;
      -*)
        die "未知参数: $1"
        ;;
      *)
        [[ -z "$src" ]] || die "只能指定一个原始 deb"
        src=$1
        shift
        ;;
    esac
  done

  # ---------- 环境检查 ----------
  [[ $EUID -ne 0 ]] || warn "建议以普通用户运行，安装时再用 sudo"

  for cmd in dpkg-deb curl tar sha256sum xz; do
    command -v "$cmd" >/dev/null 2>&1 || die "缺少命令: $cmd"
  done

  if [[ "$(dpkg --print-architecture 2>/dev/null || true)" != "$TARGET_ARCH" ]]; then
    warn "当前 dpkg 架构不是 $TARGET_ARCH，生成的包可能不适用于本机"
  fi

  command -v latx-x86_64 >/dev/null 2>&1 ||
    die "缺少 /usr/bin/latx-x86_64，请先安装 lat 包"

  if [[ -r /proc/sys/fs/binfmt_misc/x86_64 ]] &&
     ! grep -q '^interpreter /usr/bin/latx-x86_64' /proc/sys/fs/binfmt_misc/x86_64; then
    warn "x86_64 binfmt 未指向 latx-x86_64，请执行: sudo systemctl restart systemd-binfmt"
  fi

  if [[ -z "$src" ]]; then
    src=$(find_default_src) || die "未找到 baidunetdisk_*_amd64.deb，请显式传入原始 deb 路径"
  fi
  [[ -f "$src" ]] || die "原始 deb 不存在: $src"

  local pkg ver orig_arch
  pkg=$(dpkg-deb -f "$src" Package)
  ver=$(dpkg-deb -f "$src" Version)
  orig_arch=$(dpkg-deb -f "$src" Architecture)

  [[ "$pkg" == "$APP_PKG" ]] || die "这个脚本只适用于 $APP_PKG，输入包是 $pkg"
  [[ "$orig_arch" == "amd64" ]] || die "输入包架构是 $orig_arch，不是 amd64"

  local new_ver
  if [[ "$ver" == *"$VER_SUFFIX"* ]]; then
    new_ver=$ver
  else
    new_ver="${ver}${VER_SUFFIX}"
  fi

  local tmp_dir=${TMPDIR:-/tmp}
  check_space "$tmp_dir" 2000000

  local work
  work=$(mktemp -d "$tmp_dir/${APP_PKG}-repack.XXXXXX")
  WORK_DIR=$work

  local pkgroot="$work/pkg"
  info "原始包: $src"
  info "包名/版本: $pkg $ver"
  info "解包到: $pkgroot"
  dpkg-deb -R "$src" "$pkgroot"

  local app_dir="$pkgroot/opt/$APP_DIRNAME"
  local main_bin="$app_dir/$APP_PKG"
  [[ -d "$app_dir" ]] || die "包内未找到 /opt/$APP_DIRNAME"
  [[ -x "$main_bin" ]] || die "包内未找到可执行文件 /opt/$APP_DIRNAME/$APP_PKG"

  # ---------- 补齐 x86_64 gtkmm 运行库 ----------
  local latx_root=${LATX_ROOT:-/usr/gnemul/lat-x86_64}
  if has_all_gtkmm_libs "$app_dir" "$latx_root"; then
    info "LATX 环境已包含 gtkmm 运行库，跳过下载"
  else
    local cache_dir="${XDG_CACHE_HOME:-$HOME/.cache}/loong-apps/baidunetdisk-gtkmm"
    download_gtkmm_debs "$cache_dir"

    local gtkmm_root="$work/gtkmm"
    mkdir -p "$gtkmm_root"
    local deb
    for deb in "${!GTKMM_DEBS[@]}"; do
      dpkg-deb -x "$cache_dir/$deb" "$gtkmm_root"
    done
    cp -a "$gtkmm_root/usr/lib/x86_64-linux-gnu/." "$app_dir/"

    local doc_dir="$pkgroot/usr/share/doc/$pkg/x86_64-compat"
    mkdir -p "$doc_dir"
    local copyright
    for copyright in "$gtkmm_root"/usr/share/doc/*/copyright; do
      [[ -f "$copyright" ]] || continue
      cp -f "$copyright" "$doc_dir/$(basename "$(dirname "$copyright")").copyright"
    done
    info "已打包 x86_64 gtkmm 运行库"
  fi

  # ---------- 修改 control ----------
  local control="$pkgroot/DEBIAN/control"
  [[ -f "$control" ]] || die "缺少 DEBIAN/control"

  local installed_kb
  installed_kb=$(find "$pkgroot" -path "$pkgroot/DEBIAN" -prune -o -type f -printf '%s\n' |
    awk '{ total += $1 } END { printf "%d", int(total / 1024) }')

  sed -i -E \
    -e "s/^Architecture:.*/Architecture: ${TARGET_ARCH}/" \
    -e "s/^Version:.*/Version: ${new_ver}/" \
    -e "s/^Installed-Size:.*/Installed-Size: ${installed_kb}/" \
    -e "s/^Depends:.*/Depends: ${REPACK_DEPS}/" \
    -e "/^Recommends:/d" \
    "$control"

  grep -q '^Depends:' "$control" ||
    printf 'Depends: %s\n' "$REPACK_DEPS" >> "$control"
  grep -q '^Installed-Size:' "$control" ||
    printf 'Installed-Size: %s\n' "$installed_kb" >> "$control"

  rewrite_description "$control"

  # ---------- 重新生成 md5sums ----------
  (
    cd "$pkgroot"
    find . -path ./DEBIAN -prune -o -type f -printf '%P\0' |
      LC_ALL=C sort -z |
      xargs -0 md5sum > DEBIAN/md5sums
  )

  info "control:"
  grep -E '^(Package|Version|Architecture|Installed-Size|Depends|Description):' "$control" | sed 's/^/  /'

  # ---------- 打包 ----------
  if [[ -z "$out_dir" ]]; then
    out_dir=$(dirname "$src")
  fi
  mkdir -p "$out_dir"
  local out="$out_dir/${pkg}_${new_ver}_${TARGET_ARCH}.deb"

  info "重新压缩并打包，可能需要 1~3 分钟 ..."
  rm -f "$out"
  dpkg-deb --build --root-owner-group -Zxz -z3 "$pkgroot" "$out"

  # ---------- 校验 ----------
  info "生成结果: $out"
  dpkg-deb -f "$out" Package Version Architecture Depends | sed 's/^/  /'
  sha256sum "$out" | sed 's/^/  /'

  local lib missing=0
  local file_list="$work/filelist.txt"
  dpkg-deb -c "$out" | awk '{ print $6 }' > "$file_list"
  for lib in "${GTKMM_LIBS[@]}"; do
    if ! grep -qxF "./opt/$APP_DIRNAME/$lib" "$file_list"; then
      warn "包内缺少 $lib"
      missing=1
    fi
  done
  ((missing == 0)) || warn "有兼容库未打包，运行时可能仍会报错"

  if apt-get -s install "$out" >"$work/apt-sim.log" 2>&1; then
    info "apt 模拟安装通过:"
    grep -E '^(Inst|Conf) ' "$work/apt-sim.log" | sed 's/^/  /' || true
    grep -E '升级了|要卸载' "$work/apt-sim.log" | sed 's/^/  /' || true
  else
    warn "apt 模拟安装未通过，请手动检查:"
    tail -n 20 "$work/apt-sim.log" | sed 's/^/  /' >&2
  fi

  cat <<EOF

完成。安装命令:
  sudo apt-get install -y '$out'

卸载:
  sudo apt-get purge $pkg
EOF
}

main "$@"
