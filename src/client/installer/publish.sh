#!/usr/bin/env bash
# Single-file installers for players: dist/promod-install-win-x64.exe and
# dist/promod-install-linux-x64. Builds the loader first (it is embedded),
# so NA_GAME_DIR must point at a Naval Action folder, as for client/build.sh.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
dist="${DIST:-$here/../../dist}"
bash "$here/build.sh" >/dev/null
mkdir -p "$dist"
bash "$here/installer/local-server.sh" "$here/installer/publish/local-server.zip"
for rid in win-x64 linux-x64; do
    out="$here/installer/publish/$rid"
    rm -rf "$out"
    dotnet publish "$here/installer/Promod.Installer.csproj" -c Release -r "$rid" --self-contained true \
        -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -p:EnableCompressionInSingleFile=true \
        -p:DebugType=none -o "$out" -v quiet -nologo
    if [[ "$rid" == win-x64 ]]; then cp "$out/promod-install.exe" "$dist/promod-install-win-x64.exe"
    else cp "$out/promod-install" "$dist/promod-install-linux-x64"; fi
done
for installer in "$dist/promod-install-win-x64.exe" "$dist/promod-install-linux-x64"; do
    if grep -aFq "$here" "$installer" || grep -aFq "$HOME" "$installer"; then
        echo "installer contains a local build path: $installer" >&2
        exit 1
    fi
done
ls -l "$dist"
