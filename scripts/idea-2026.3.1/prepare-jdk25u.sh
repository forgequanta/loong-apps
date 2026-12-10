#!/usr/bin/env bash
#
# Prepare an optimized LoongArch64 JDK 25 for IntelliJ IDEA 2026.3.1.
#
# The JDK 25 shipped on the Loongnix FTP is a Zero (interpreter-only) build and
# makes IntelliJ IDEA painfully slow. This script downloads the optimized
# OpenJDK 25 build from https://github.com/lsyes/jdk25u and converts the Debian
# packages into the single top-level tar.gz that JetBrains-IDE-Multiarch expects.
#
# Usage (run from the JetBrains-IDE-Multiarch directory):
#
#   /path/to/loong-apps/scripts/idea-2026.3.1/prepare-jdk25u.sh
#   /path/to/loong-apps/scripts/idea-2026.3.1/prepare-jdk25u.sh --force
#   sudo /path/to/loong-apps/scripts/idea-2026.3.1/prepare-jdk25u.sh --install
#
# The archive is written to build/download/jdk/openjdk-25.0.5+7-ls-linux-loongarch64.tar.gz,
# which is the path configured in config/jdk.properties.
#
# Environment variables:
#   JDK25U_CACHE_DIR  directory used to cache the .deb files
#                     (default: build/download/jdk25u-deb)
#
set -euo pipefail

TAG='25.0.5+7-ls'
DEB_VERSION='25.0.5+7-3'
ARCH='loong64'
RELEASE_URL="https://github.com/lsyes/jdk25u/releases/download/25.0.5%2B7-ls"

OUTPUT_NAME="openjdk-25.0.5+7-ls-linux-loongarch64.tar.gz"

# sha256 of the files published in the release
declare -A SHA256=(
    ["openjdk-25-jdk-headless_25.0.5+7-3_loong64.deb"]="4db1d347c51fb1073e82d6956e9e6592baa3354ba5dda789c9c938d5ed203a84"
    ["openjdk-25-jre-headless_25.0.5+7-3_loong64.deb"]="40e368f493a40204edefb967c8c4f1b67e45cd10f958e97189fa87fee4828def"
    ["openjdk-25-jre_25.0.5+7-3_loong64.deb"]="18d071eb2f14be4ab04bc0bef8e0d50a4a065159a58755635c80eb3a5e38370e"
    ["openjdk-25-jdk_25.0.5+7-3_loong64.deb"]="71577681b4210d81d5e43f479a361dd4b25893dc2ae5237bc447a2d05ad6cfa4"
)

DEB_NAMES=(
    "openjdk-25-jre-headless_${DEB_VERSION}_${ARCH}.deb"
    "openjdk-25-jre_${DEB_VERSION}_${ARCH}.deb"
    "openjdk-25-jdk-headless_${DEB_VERSION}_${ARCH}.deb"
    "openjdk-25-jdk_${DEB_VERSION}_${ARCH}.deb"
)

FORCE=0
INSTALL=0
for arg in "$@"; do
    case "$arg" in
        --force) FORCE=1 ;;
        --install) INSTALL=1 ;;
        -h|--help)
            sed -n '2,/^set -euo pipefail$/p' "$0" |
                sed -e 's/^# \{0,1\}//' -e '/^set -euo pipefail$/d'
            exit 0
            ;;
        *)
            echo "Unknown argument: $arg" >&2
            exit 2
            ;;
    esac
done

if [[ "$(uname -m)" != "loongarch64" ]]; then
    echo "This script must run on loongarch64 (current: $(uname -m))" >&2
    exit 1
fi

for cmd in curl sha256sum dpkg-deb tar gzip; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
        echo "Missing required command: $cmd" >&2
        exit 1
    fi
done

CACHE_DIR="${JDK25U_CACHE_DIR:-build/download/jdk25u-deb}"
OUTPUT_DIR="${JDK25U_OUTPUT_DIR:-build/download/jdk}"
OUTPUT="$OUTPUT_DIR/$OUTPUT_NAME"

BUILD_ARCHIVE=1
if [[ -f "$OUTPUT" && "$FORCE" != 1 ]]; then
    BUILD_ARCHIVE=0
    if [[ "$INSTALL" != 1 ]]; then
        echo "JDK archive already exists: $OUTPUT"
        echo "Use --force to rebuild it."
        exit 0
    fi
fi

mkdir -p "$CACHE_DIR" "$OUTPUT_DIR"

download() {
    local name="$1"
    local file="$CACHE_DIR/$name"
    local url="$RELEASE_URL/$name"

    if [[ -f "$file" ]] && echo "${SHA256[$name]}  $file" | sha256sum -c - >/dev/null 2>&1; then
        echo "Using cached $name"
        return
    fi

    echo "Downloading $name ..."
    rm -f "$file"
    curl -fL --retry 3 --retry-delay 2 -o "$file" "$url"

    echo "Verifying $name ..."
    if ! echo "${SHA256[$name]}  $file" | sha256sum -c -; then
        echo "Checksum mismatch for $name" >&2
        rm -f "$file"
        exit 1
    fi
}

for name in "${DEB_NAMES[@]}"; do
    download "$name"
done

if [[ "$INSTALL" == 1 ]]; then
    if [[ "$(id -u)" != 0 ]]; then
        echo "--install requires root (use sudo)" >&2
        exit 1
    fi
    echo "Installing OpenJDK 25 $TAG system-wide ..."
    dpkg -i "${DEB_NAMES[@]/#/$CACHE_DIR/}"
fi

if [[ "$BUILD_ARCHIVE" == 0 ]]; then
    echo "JDK archive already exists: $OUTPUT"
    echo "Use --force to rebuild it."
    exit 0
fi

STAGE="$(mktemp -d "${TMPDIR:-/tmp}/jdk25u-XXXXXX")"
cleanup() { rm -rf "$STAGE"; }
trap cleanup EXIT

echo "Extracting Debian packages ..."
for name in "${DEB_NAMES[@]}"; do
    dpkg-deb -x "$CACHE_DIR/$name" "$STAGE"
done

JDK_HOME="$(
    find "$STAGE/usr/lib/jvm" -mindepth 1 -maxdepth 1 -type d -name 'java-25*' -print -quit
)"
if [[ -z "$JDK_HOME" || ! -x "$JDK_HOME/bin/java" ]]; then
    echo "Unable to locate the extracted JDK under $STAGE/usr/lib/jvm" >&2
    exit 1
fi

echo "Detected JDK home: $(basename "$JDK_HOME")"

# Debian's JDK links configuration and certificates to /etc. Replace those
# links with real files so that the archive is self-contained.
echo "Resolving symlinks ..."
while IFS= read -r -d '' link; do
    target="$(readlink "$link")"
    case "$target" in
        /etc/java-25-openjdk/*) resolved="$STAGE$target" ;;
        /etc/ssl/certs/java/cacerts) resolved="$target" ;;
        /*) resolved="" ;;
        *) resolved="$(dirname "$link")/$target" ;;
    esac

    if [[ -n "$resolved" && -f "$resolved" ]]; then
        cp -f --remove-destination "$resolved" "$link"
    else
        # Dangling or host-specific link (for example lib/src.zip)
        rm -f "$link"
    fi
done < <(find "$JDK_HOME" -type l -print0)

"$JDK_HOME/bin/java" -version

echo "Creating $OUTPUT ..."
rm -f "$OUTPUT"
tar -C "$(dirname "$JDK_HOME")" \
    --exclude='jmods' \
    --exclude='include' \
    --exclude='man' \
    --exclude='demo' \
    --exclude='lib/src.zip' \
    -czf "$OUTPUT" "$(basename "$JDK_HOME")"

echo
echo "Done:"
ls -lh "$OUTPUT"
sha256sum "$OUTPUT"
