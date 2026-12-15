#!/usr/bin/env bash
set -euo pipefail

# Build and install a local macOS /Applications/Xournal++.app bundle
# backed by Homebrew libraries (for local use on this machine).

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${REPO_ROOT}/build"
INST_DIR="${BUILD_DIR}/inst"
APP_DIR="${1:-/Applications/Xournal++.app}"
BREW_PREFIX="$(brew --prefix)"
ARCH="$(uname -m)"

if [[ ! -f "${BUILD_DIR}/build.ninja" ]]; then
    mkdir -p "${BUILD_DIR}"
    cmake -S "${REPO_ROOT}" -B "${BUILD_DIR}" -GNinja \
        -DCMAKE_INSTALL_PREFIX="${INST_DIR}" \
        -DENABLE_FLOAT_FROM_CHARS=OFF \
        -DENABLE_QPDF=ON \
        -DENABLE_GTEST=ON \
        -DDOWNLOAD_GTEST=ON \
        -DCMAKE_CXX_STANDARD=20
fi

ninja -C "${BUILD_DIR}" install

TMP_APP="$(mktemp -d)/Xournal++.app"
mkdir -p "${TMP_APP}/Contents/MacOS" "${TMP_APP}/Contents/Resources/share"

# Copy binaries
cp "${INST_DIR}/bin/xournalpp" "${TMP_APP}/Contents/MacOS/xournalpp"
if [[ -f "${INST_DIR}/bin/xournalpp-thumbnailer" ]]; then
    cp "${INST_DIR}/bin/xournalpp-thumbnailer" "${TMP_APP}/Contents/MacOS/xournalpp-thumbnailer"
fi

# Copy app data into Contents/Resources (matches Util::getDataPath() on macOS)
cp -R "${INST_DIR}/share/xournalpp/"* "${TMP_APP}/Contents/Resources/"
if [[ -d "${INST_DIR}/share/locale" ]]; then
    cp -R "${INST_DIR}/share/locale" "${TMP_APP}/Contents/Resources/share/"
fi
cp "${REPO_ROOT}/mac-setup/icon/xournalpp.icns" "${TMP_APP}/Contents/Resources/xournalpp.icns"

# Prepare Info.plist with native arch and local launcher executable
cp "${REPO_ROOT}/mac-setup/Info.plist" "${TMP_APP}/Contents/Info.plist"
/usr/libexec/PlistBuddy -c "Set :CFBundleExecutable xournalpp-launcher" "${TMP_APP}/Contents/Info.plist"
/usr/libexec/PlistBuddy -c "Set :LSArchitecturePriority:0 ${ARCH}" "${TMP_APP}/Contents/Info.plist"

# Compile a native Mach-O launcher (macOS Finder refuses to launch shell-script CFBundleExecutables)
LAUNCHER_SRC="$(mktemp /tmp/xournalpp-launcher.XXXXXX.c)"
cat > "${LAUNCHER_SRC}" <<EOF
#include <libgen.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char** argv) {
    char exe_buf[PATH_MAX];
    uint32_t size = sizeof(exe_buf);
    if (_NSGetExecutablePath(exe_buf, &size) != 0) {
        fprintf(stderr, "Failed to locate launcher executable\\n");
        return 1;
    }

    char resolved[PATH_MAX];
    const char* exe_path = realpath(exe_buf, resolved) ? resolved : exe_buf;
    char dir_buf[PATH_MAX];
    strncpy(dir_buf, exe_path, sizeof(dir_buf) - 1);
    dir_buf[sizeof(dir_buf) - 1] = '\\0';
    char* macos_dir = dirname(dir_buf);

    const char* old_xdg = getenv("XDG_DATA_DIRS");
    char xdg[PATH_MAX * 3];
    snprintf(xdg, sizeof(xdg), "${BREW_PREFIX}/share:%s/../Resources/share:%s",
             macos_dir, (old_xdg && *old_xdg) ? old_xdg : "/usr/local/share:/usr/share");
    setenv("XDG_DATA_DIRS", xdg, 1);

    const char* old_dyld = getenv("DYLD_FALLBACK_LIBRARY_PATH");
    char dyld[PATH_MAX * 2];
    if (old_dyld && *old_dyld) {
        snprintf(dyld, sizeof(dyld), "${BREW_PREFIX}/lib:%s", old_dyld);
    } else {
        snprintf(dyld, sizeof(dyld), "${BREW_PREFIX}/lib");
    }
    setenv("DYLD_FALLBACK_LIBRARY_PATH", dyld, 1);

    setenv("GDK_PIXBUF_MODULE_FILE", "${BREW_PREFIX}/lib/gdk-pixbuf-2.0/2.10.0/loaders.cache", 1);

    char target[PATH_MAX];
    snprintf(target, sizeof(target), "%s/xournalpp", macos_dir);
    argv[0] = target;
    execv(target, argv);
    perror("execv xournalpp failed");
    return 1;
}
EOF
clang -O2 -arch "${ARCH}" -o "${TMP_APP}/Contents/MacOS/xournalpp-launcher" "${LAUNCHER_SRC}"
rm -f "${LAUNCHER_SRC}"

# Strip any extended attributes and ad-hoc sign the bundle for macOS LaunchServices
xattr -cr "${TMP_APP}"
codesign --force --deep --sign - "${TMP_APP}"

# Replace destination app bundle cleanly
rm -rf "${APP_DIR}"
mv "${TMP_APP}" "${APP_DIR}"
rmdir "$(dirname "${TMP_APP}")" 2>/dev/null || true

# Register with LaunchServices so Finder recognizes .pdf / .xopp associations
/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "${APP_DIR}"

echo "Installed ${APP_DIR} successfully."
