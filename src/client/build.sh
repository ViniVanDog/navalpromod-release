#!/usr/bin/env bash
# Build the loader (net35, against your game's assemblies) and the patcher.
#   NA_GAME_DIR=/path/to/Naval\ Action client/build.sh
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
: "${NA_GAME_DIR:?set NA_GAME_DIR to your Naval Action folder (it holds Client_Data/)}"
export NA_GAME_DIR
dotnet build "$here/loader/Promod.Client.csproj" -c Release -o "$here/loader/bin" -v quiet -nologo
dotnet build "$here/patcher/Promod.Patcher.csproj" -c Release -o "$here/patcher/bin" -v quiet -nologo
# The Windows handler for navalpromod:// server links (net48, no game needed).
dotnet build "$here/joinlink/Promod.JoinLink.csproj" -c Release -o "$here/joinlink/bin" -v quiet -nologo
# Unity's class database for the interface exporter (MIT, from UABEA), pinned.
tpk="$here/uiexport/.deps/classdata.tpk"
tpk_url="https://raw.githubusercontent.com/nesrak1/UABEA/5adb448deeefa1b88881f1fa44243009b352db3a/ReleaseFiles/classdata.tpk"
tpk_sha=129e1f80f930415db6779fe6089afa75280cb51462bcee812beab6cd81a764c6
if [[ ! -f "$tpk" ]] || ! echo "$tpk_sha  $tpk" | sha256sum -c --status; then
    mkdir -p "$(dirname "$tpk")"
    curl -fsSL "$tpk_url" -o "$tpk.tmp"
    echo "$tpk_sha  $tpk.tmp" | sha256sum -c --status || { echo "classdata.tpk: unexpected hash" >&2; rm -f "$tpk.tmp"; exit 1; }
    mv "$tpk.tmp" "$tpk"
fi
dotnet build "$here/uiexport/Promod.UiExport.csproj" -c Release -o "$here/uiexport/bin" -v quiet -nologo
echo "loader:  $here/loader/bin/Promod.Client.dll"
echo "links:   $here/joinlink/bin/promod-join.exe"
echo "patcher: dotnet $here/patcher/bin/promod-patcher.dll --game <copy of the game> --loader $here/loader/bin/Promod.Client.dll"
echo "ui:      dotnet $here/uiexport/bin/promod-uiexport.dll --game <copy of the game>"
