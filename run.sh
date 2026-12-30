#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
export VDSTREAMER_BACKEND="$PWD/build/publish-native/vdstreamer"
export VDSTREAMER_VENDOR_DIR="$PWD/build/vendor"
export VDSTREAMER_VR_DRIVER_DIR="$PWD/build/openvr-driver"
export VDSTREAMER_VR_CAPTURE_HELPER="$PWD/build/vdvr-capture-helper"
export VDSTREAMER_NATIVE_GUI=1 QT_QPA_PLATFORM=xcb
if [[ ! -x "$VDSTREAMER_BACKEND" || ! -f "$VDSTREAMER_VENDOR_DIR/VirtualDesktop.Net.dll" ]]; then
    echo 'Build Astriq first. See README.md.' >&2
    exit 1
fi
exec "${PYTHON:-python3}" native-app/main.py
