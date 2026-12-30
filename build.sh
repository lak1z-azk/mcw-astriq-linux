#!/usr/bin/env bash
# Build the personal-use backend from a local Virtual Desktop installer.
set -euo pipefail
cd "$(dirname "$0")"
if [[ $# != 1 || ! -f "$1" ]]; then
    echo "Usage: ./build.sh /path/to/VirtualDesktop.Streamer.Setup.pkg" >&2
    exit 2
fi
pkg="$(realpath "$1")"
dotnet="${DOTNET:-dotnet}"
sdk="$("$dotnet" --version)"
[[ "$sdk" == 8.* ]] || { echo "Select a .NET 8 SDK (found $sdk)." >&2; exit 1; }
sdk_root="$(dirname "$(realpath "$(command -v "$dotnet")")")"
refpack="$(find "$sdk_root/packs/Microsoft.NETCore.App.Ref" -type d -path '*/8.*/ref/net8.0' | sort -V | tail -1)"
[[ -d "$refpack" ]] || { echo "Missing .NET 8 reference pack." >&2; exit 1; }

mkdir -p build
"$dotnet" build src/VendorTool -c Release -o "$PWD/build/vendortool"
tool=("$dotnet" "$PWD/build/vendortool/vdstreamer-vendor.dll")
"${tool[@]}" --pkg "$pkg" --target "$PWD/build/vendor"
"${tool[@]}" --facade --vendor "$PWD/build/vendor" --refpack "$refpack" \
    --out "$PWD/build/vendor-ref/System.Private.CoreLib.dll"
"$dotnet" publish src/VDStreamer -c Release -r linux-x64 --self-contained \
    "-p:MediaReaderApi=$(cat build/vendor-ref/media-reader.txt)" \
    "-p:VendorDir=$PWD/build/vendor" -p:DebugType=none -o "$PWD/build/publish-native"
echo "Backend ready. For PC VR, also run python3 native-app/vr-driver/build.py."
