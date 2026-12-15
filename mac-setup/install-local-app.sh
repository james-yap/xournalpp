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

# Create launcher wrapper so GTK finds Homebrew's Adwaita icons and shared libs
cat > "${TMP_APP}/Contents/MacOS/xournalpp-launcher" <<EOF
#!/bin/sh
MACOS_DIR="\$(cd "\$(dirname "\$0")" && pwd)"
RESOURCES_DIR="\$(cd "\${MACOS_DIR}/../Resources" && pwd)"
export XDG_DATA_DIRS="${BREW_PREFIX}/share:\${RESOURCES_DIR}/share:\${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
export DYLD_FALLBACK_LIBRARY_PATH="${BREW_PREFIX}/lib\${DYLD_FALLBACK_LIBRARY_PATH:+:\$DYLD_FALLBACK_LIBRARY_PATH}"
exec "\${MACOS_DIR}/xournalpp" "\$@"
EOF
chmod +x "${TMP_APP}/Contents/MacOS/xournalpp-launcher"

# Ad-hoc sign the bundle for macOS LaunchServices
codesign --force --deep --sign - "${TMP_APP}"

# Replace destination app bundle cleanly
rm -rf "${APP_DIR}"
mv "${TMP_APP}" "${APP_DIR}"
rmdir "$(dirname "${TMP_APP}")" 2>/dev/null || true

# Register with LaunchServices so Finder recognizes .pdf / .xopp associations
/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "${APP_DIR}"

echo "Installed ${APP_DIR} successfully."
