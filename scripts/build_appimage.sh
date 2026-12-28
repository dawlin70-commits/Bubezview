#!/usr/bin/env bash
# ==============================================================================
# BubezView Portable AppImage Builder (Debian 12 Container / GLIBC 2.36)
#
# Builds a self-contained, portable BubezView-x86_64.AppImage with all 5 Studio
# plugins, internal Office (librevenge), Poppler Qt6, libmpv, libarchive, and
# native Wayland + X11 Qt6 platform plugins.
#
# All packaging tools (linuxdeploy, linuxdeploy-plugin-qt) are cached strictly
# outside the git repository (/tmp/appimage_tools inside the container) so no
# build/packaging binaries are ever committed or pushed to GitHub.
#
# Usage:
#   ./scripts/build_appimage.sh [--output <path>] [--upload-gh <release-tag>]
# ==============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
OUTPUT_FILE="${PROJECT_DIR}/BubezView-x86_64.AppImage"
GH_TAG=""
CONTAINER_NAME="${BUBEZ_DOCKER_CONTAINER:-debian}"

while [ "$#" -gt 0 ]; do
    case "$1" in
        --output|-o)
            OUTPUT_FILE="$2"
            shift 2
            ;;
        --upload-gh)
            GH_TAG="$2"
            shift 2
            ;;
        --help|-h)
            sed -n '2,18p' "$0"
            exit 0
            ;;
        *)
            echo "[Error] Unknown argument: $1" >&2
            exit 1
            ;;
    esac
done

echo "[1/4] Starting Debian 12 build container (${CONTAINER_NAME})..."
docker start "${CONTAINER_NAME}" >/dev/null 2>&1 || true

echo "[2/4] Ensuring linuxdeploy tools exist outside repository (/tmp/appimage_tools)..."
docker exec "${CONTAINER_NAME}" bash -c '
set -e
mkdir -p /tmp/appimage_tools
cd /tmp/appimage_tools
if [ ! -x linuxdeploy-x86_64.AppImage ]; then
    curl -fL -o linuxdeploy-x86_64.AppImage \
        "https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage"
    chmod +x linuxdeploy-x86_64.AppImage
fi
if [ ! -x linuxdeploy-plugin-qt-x86_64.AppImage ]; then
    curl -fL -o linuxdeploy-plugin-qt-x86_64.AppImage \
        "https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-x86_64.AppImage"
    chmod +x linuxdeploy-plugin-qt-x86_64.AppImage
fi
'

echo "[3/4] Compiling portable BubezView + all 5 Studio plugins..."
docker exec -w "${PROJECT_DIR}" "${CONTAINER_NAME}" bash -c '
set -e
cmake -G Ninja -B build_appimage -S . \
    -DCMAKE_BUILD_TYPE=Release \
    -DOPTIMIZATION_LEVEL=O2 \
    -DOPTIMIZE_FOR_NATIVE_CPU=OFF \
    -DBUILD_ALL_PLUGINS=ON \
    -DENABLE_INTERNAL_OFFICE=ON \
    -DBUILD_TESTS=OFF
cmake --build build_appimage -j"$(nproc)"
'

echo "[4/4] Assembling AppDir and packaging ${OUTPUT_FILE}..."
OUT_BASENAME="$(basename "${OUTPUT_FILE}")"
OUT_DIR="$(dirname "${OUTPUT_FILE}")"
mkdir -p "${OUT_DIR}"

HOST_UID="$(id -u)"
HOST_GID="$(id -g)"

docker exec -w "${PROJECT_DIR}" "${CONTAINER_NAME}" bash -c "
set -e
rm -rf build_appimage/AppDir
mkdir -p build_appimage/AppDir/usr/bin/plugins
mkdir -p build_appimage/AppDir/usr/share/applications
mkdir -p build_appimage/AppDir/usr/share/icons/hicolor/256x256/apps

cp build_appimage/bubezview build_appimage/AppDir/usr/bin/bubezview
cp build_appimage/plugins/*.so build_appimage/AppDir/usr/bin/plugins/
cp resources/bubezview.desktop build_appimage/AppDir/usr/share/applications/bubezview.desktop
cp resources/icons/bubezview.png build_appimage/AppDir/usr/share/icons/hicolor/256x256/apps/bubezview.png

export APPIMAGE_EXTRACT_AND_RUN=1
export QMAKE=/usr/bin/qmake6
export EXTRA_PLATFORM_PLUGINS='libqwayland-egl.so;libqwayland-generic.so;libqoffscreen.so'
export EXTRA_QT_PLUGINS='svg;iconengines;imageformats;multimedia;wayland-shell-integration;wayland-decoration-client;wayland-graphics-integration-client'
export LDAI_OUTPUT='${OUTPUT_FILE}'
export PATH=\"/tmp/appimage_tools:\$PATH\"

/tmp/appimage_tools/linuxdeploy-x86_64.AppImage \
    --appdir build_appimage/AppDir \
    --executable build_appimage/AppDir/usr/bin/bubezview \
    --desktop-file build_appimage/AppDir/usr/share/applications/bubezview.desktop \
    --icon-file build_appimage/AppDir/usr/share/icons/hicolor/256x256/apps/bubezview.png \
    --deploy-deps-only build_appimage/AppDir/usr/bin/plugins \
    --plugin qt \
    --output appimage

chown ${HOST_UID}:${HOST_GID} '${OUTPUT_FILE}' 2>/dev/null || true
"

SHA256="$(sha256sum "${OUTPUT_FILE}" | awk '{print $1}')"
SIZE_HR="$(du -h "${OUTPUT_FILE}" | awk '{print $1}')"

echo ""
echo "=============================================================================="
echo "AppImage built successfully!"
echo "  File:   ${OUTPUT_FILE} (${SIZE_HR})"
echo "  SHA256: ${SHA256}"
echo ""
echo "Ready-to-paste fields for versioni.json:"
echo "  \"link_appimage\": \"https://github.com/davidebubez/BubezView/releases/latest/download/${OUT_BASENAME}\","
echo "  \"appimage_sha256\": \"${SHA256}\""
echo "=============================================================================="

if [ -n "${GH_TAG}" ]; then
    if ! command -v gh >/dev/null 2>&1; then
        echo "[Error] GitHub CLI (gh) not found; cannot upload release asset." >&2
        exit 1
    fi
    echo "[Release] Uploading ${OUT_BASENAME} to GitHub Release ${GH_TAG}..."
    gh release upload "${GH_TAG}" "${OUTPUT_FILE}" --clobber
    echo "[Release] Upload completed."
fi
