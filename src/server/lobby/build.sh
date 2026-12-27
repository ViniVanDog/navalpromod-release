#!/usr/bin/env bash
# Build the C++ lobby (promod-server) and its tests from this repository alone
# (cpp-httplib, nlohmann/json, SQLite, zlib and doctest are vendored in
# server/third_party/, see its README):
#   lobby/build.sh                -> lobby/bin/promod-lobby-tests       (this machine)
#   TARGET=linux lobby/build.sh   -> same, static libstdc++/libgcc       (release)
#   TARGET=linux-arm64 lobby/build.sh -> lobby/bin/arm64/promod-lobby-tests (aarch64 cross g++, as linux)
#   TARGET=windows lobby/build.sh -> lobby/bin/promod-lobby-tests.exe   (mingw-w64, fully static)
# Also links lobby/bin/promod-server[.exe], the server itself (main.cpp).
# Objects are cached in lobby/.build/<target>/ and rebuilt when a source or
# a header changes.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
third="$here/../third_party"
target="${TARGET:-host}"
exe="" bin="$here/bin"
case "$target" in
    host)    cc=gcc; cxx=g++; link=(-pthread) ;;
    linux)   cc=gcc; cxx=g++; link=(-pthread -static-libstdc++ -static-libgcc) ;;
    linux-arm64) cc=aarch64-linux-gnu-gcc; cxx=aarch64-linux-gnu-g++; bin="$here/bin/arm64"
             link=(-pthread -static-libstdc++ -static-libgcc) ;;
    windows) cc=x86_64-w64-mingw32-gcc; cxx=x86_64-w64-mingw32-g++-posix; exe=.exe
             link=(-static -lws2_32 -lcrypt32 -lbcrypt) ;;
    *) echo "TARGET: host, linux, linux-arm64 or windows" >&2; exit 2 ;;
esac
build="$here/.build/$target"
mkdir -p "$build" "$bin"
# SQLite: no extension loading (no libdl), threads on; Windows 10+ APIs (cpp-httplib needs them).
defines=(-DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_THREADSAFE=1 -DSQLITE_DEFAULT_WAL_SYNCHRONOUS=1)
[[ "$target" == windows ]] && defines+=(-D_WIN32_WINNT=0x0A00 -D__USE_MINGW_ANSI_STDIO=1)
# char is unsigned on Arm and signed on x86: keep x86's, so both builds behave alike.
[[ "$target" == linux-arm64 ]] && defines+=(-fsigned-char)
# TLS for https:// masters. Windows: WinHTTP, the system's own HTTPS
# (its certificate store, patched by Windows Update; no DLL or CA file to
# ship). Elsewhere: OpenSSL when the compiler finds it, unless TLS=off;
# linux and linux-arm64 release builds link it statically when its static
# libraries are there, so the binary needs no libssl.
tls="${TLS:-auto}"
if [[ "$target" == windows ]]; then
    link+=(-lwinhttp)
    echo "TLS: WinHTTP (https:// masters)"
elif [[ "$tls" != off ]] && echo '#include <openssl/ssl.h>' | "$cxx" -x c++ -E - >/dev/null 2>&1; then
    defines+=(-DCPPHTTPLIB_OPENSSL_SUPPORT)
    if [[ "$target" != host ]] && "$cxx" -print-file-name=libssl.a | grep -q /; then
        link=(-Wl,-Bstatic -lssl -lcrypto -Wl,-Bdynamic "${link[@]}")
    else
        link=(-lssl -lcrypto "${link[@]}")
    fi
    build="$build-tls"  # objects built with and without TLS differ
    mkdir -p "$build"
    echo "TLS: OpenSSL (https:// masters)"
elif [[ "$tls" == on ]]; then
    echo "TLS=on but $cxx finds no openssl/ssl.h" >&2; exit 2
else
    echo "TLS: none (this build lists on http:// masters only)"
fi
export cc cxx build here third
export defines_s="${defines[*]}"

compile() {
    local source_path="$1" name object
    local includes=(-I"$third/json" -I"$third/httplib" -I"$third/sqlite" -I"$third/zlib" -I"$third/doctest")
    local path_flags=(-ffile-prefix-map="$here"=server/lobby)
    # Tests use __FILE__ to find fixtures under Wine; the test binary is not shipped.
    [[ "$source_path" == "$here/tests/"* ]] && path_flags=()
    name="$(basename "$(dirname "$source_path")")_$(basename "${source_path%.*}")"
    object="$build/$name.o"
    if [[ -f "$object" && ! "$source_path" -nt "$object" ]] &&
       [[ -z "$(find "$here" "$third" "$here/../native/common" \( -name '*.h' -o -name '*.hpp' \) -newer "$object" -print -quit 2>/dev/null)" ]]; then
        return 0
    fi
    # shellcheck disable=SC2086
    case "$source_path" in
        *.c)   "$cc" -O2 -w "${path_flags[@]}" $defines_s -c "$source_path" -o "$object" ;;
        *.cpp) "$cxx" -std=c++17 -O2 "${path_flags[@]}" -Wall -Wextra -Wno-unused-parameter -Wno-maybe-uninitialized $defines_s "${includes[@]}" \
                   -c "$source_path" -o "$object" ;;
    esac
}
export -f compile
zlib=(adler32 crc32 inffast inflate inftrees zutil)
{
    for name in "${zlib[@]}"; do printf '%s\0' "$third/zlib/$name.c"; done
    printf '%s\0' "$third/sqlite/sqlite3.c"
    find "$here" "$here/tests" -maxdepth 1 -name '*.cpp' -print0
} | xargs -0 -P "$(nproc)" -I '{}' bash -c 'set -euo pipefail; compile "$1"' _ '{}'
lib=("$build"/zlib_*.o "$build"/sqlite_*.o)
lobby=()
for object in "$build"/lobby_*.o; do [[ "$object" == */lobby_main.o ]] || lobby+=("$object"); done
tests=("$build"/tests_*.o)
"$cxx" "${tests[@]}" "${lobby[@]}" "${lib[@]}" "${link[@]}" -o "$bin/promod-lobby-tests$exe"
echo "Built $bin/promod-lobby-tests$exe"
if [[ -f "$build/lobby_main.o" ]]; then
    "$cxx" "$build/lobby_main.o" "${lobby[@]}" "${lib[@]}" "${link[@]}" -o "$bin/promod-server$exe"
    echo "Built $bin/promod-server$exe"
fi
