#!/usr/bin/env bash
# The check of the master's public certificate (loader/PublicCertificate.cs)
# on the crypto inside the game's own files.
#   NA_GAME_DIR=/path/to/Naval\ Action bash client/tests/certificate.sh [--live]
# --live also fetches the real master's list through the game's TLS client.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
: "${NA_GAME_DIR:?set NA_GAME_DIR to your Naval Action folder (it holds Client_Data/)}"
export NA_GAME_DIR
dotnet build "$here/certificate/Promod.Client.Certificate.csproj" -c Release -o "$here/certificate/bin" -v quiet -nologo
dotnet "$here/certificate/bin/promod-client-certificate.dll" "$NA_GAME_DIR/Client_Data/Managed" "$here/certificate/master_2026-12.pem" "$@"
