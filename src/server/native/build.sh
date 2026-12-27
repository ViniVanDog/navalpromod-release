#!/usr/bin/env bash
# Build the battle listener from this repository alone (RakNet and zlib are
# vendored in server/third_party/, see its README):
#   native/build.sh                -> native/bin/promod-battle      (this machine, g++ C++17)
#   TARGET=linux native/build.sh   -> native/bin/promod-battle      (release: static libstdc++/libgcc)
#   TARGET=linux-arm64 native/build.sh -> native/bin/promod-battle-arm64 (aarch64 cross g++, as linux)
#   TARGET=windows native/build.sh -> native/bin/promod-battle.exe  (mingw-w64, fully static)
# OUT=<path> names the output file instead.
# Release binaries are built in Docker by tools/build_native.sh, so they run on
# older systems. Objects are cached in native/.build/<target>/ and rebuilt when
# a source or a header changes.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
third="$here/../third_party"
target="${TARGET:-host}"
case "$target" in
    host)    cc=gcc; cxx=g++; out="${OUT:-$here/bin/promod-battle}"; link=(-pthread) ;;
    linux)   cc=gcc; cxx=g++; out="${OUT:-$here/bin/promod-battle}"; link=(-pthread -static-libstdc++ -static-libgcc) ;;
    linux-arm64) cc=aarch64-linux-gnu-gcc; cxx=aarch64-linux-gnu-g++; out="${OUT:-$here/bin/promod-battle-arm64}"
             link=(-pthread -static-libstdc++ -static-libgcc) ;;
    windows) cc=x86_64-w64-mingw32-gcc; cxx=x86_64-w64-mingw32-g++-posix; out="${OUT:-$here/bin/promod-battle.exe}"
             link=(-static -lws2_32 -liphlpapi -lwinmm) ;;
    *) echo "TARGET: host, linux, linux-arm64 or windows" >&2; exit 2 ;;
esac
build="$here/.build/$target"
mkdir -p "$build" "$here/bin"
# native/windows/: case-forwarding headers (WinSock2.h -> winsock2.h) for mingw
# and compat.h, included first in every Windows C++ file. RakNet plugins we do
# not use are switched off (TwoWayAuthentication also breaks the Windows build).
# char is unsigned on Arm and signed on x86: keep x86's, so both builds behave alike.
arch=(); [[ "$target" == linux-arm64 ]] && arch=(-fsigned-char)
export cc cxx build here third target arch_s="${arch[*]}"

# Warnings on for this repository's own files (-Wall -Wextra; RakNet's
# RakNetGUID trips -Wdeprecated-copy in every struct that holds one), off for
# the vendored RakNet and zlib. WERROR=1 makes them errors (CI, test_all.sh).
warnings() {
    if [[ $(dirname "$1") == "$here" ]]; then
        printf '%s ' -Wall -Wextra -Wno-deprecated-copy
        [[ ${WERROR:-} == 1 ]] && printf '%s ' -Werror
    else
        printf '%s ' -w
    fi
    return 0
}
export -f warnings

compile() {
    local source_path="$1" object
    object="$build/$(basename "${1%.*}").o"
    local shims=(); [[ "$target" == windows ]] && shims=(-I"$here/windows" -include "$here/windows/compat.h")
    [[ "$target" == linux-arm64 ]] && shims=(-I"$here/arm64")  # arm64/sys/io.h, see there
    if [[ -f "$object" && ! "$source_path" -nt "$object" ]] &&
       [[ -z "$(find "$here" "$third" \( -name '*.h' -o -name '*.hpp' \) -newer "$object" -print -quit 2>/dev/null)" ]]; then
        return 0
    fi
    # shellcheck disable=SC2086,SC2046
    case "$source_path" in
        *.c)   "$cc" -O2 -w -ffile-prefix-map="$here"=server/native $arch_s -c "$source_path" -o "$object" ;;
        *.cpp) "$cxx" -std=c++17 -fpermissive -O2 -ffile-prefix-map="$here"=server/native $(warnings "$source_path") $arch_s -D_RAKNET_SUPPORT_TwoWayAuthentication=0 "${shims[@]}" -I"$third/RakNet/Source" -I"$third/zlib" -c "$source_path" -o "$object" ;;
    esac
}
export -f compile
zlib=(adler32 crc32 deflate inffast inflate inftrees trees zutil)
# shellcheck disable=SC2016  # "$1" is the inner bash's own argument
{
    for name in "${zlib[@]}"; do printf '%s\0' "$third/zlib/$name.c"; done
    find "$here" "$third/RakNet/Source" -maxdepth 1 -name '*.cpp' -print0
} | xargs -0 -P "$(nproc)" -I '{}' bash -c 'set -euo pipefail; compile "$1"' _ '{}'
"$cxx" "$build"/*.o "${link[@]}" -o "$out"
echo "Built $out"
