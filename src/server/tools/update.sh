#!/usr/bin/env bash
# Promod's own update, for [update] auto = on (Linux). The server runs it when
# a master announced a newer release, the release is old enough and nobody is
# playing; it can also be run by hand:
#   bash tools/update.sh --master http://master.navalpromod.org:27950 --version 0.2.0 --root /opt/navalpromod \
#       [--current 0.1.0] [--delay-days 3]
# It fetches the release's signed manifest from the master, checks the
# signature against release-key.pub.pem (shipped with the server) with
# openssl, downloads this system's server archive (from the signed
# "downloads" address first, a GitHub release, when the manifest has one;
# from the master if that fails or does not match), checks its sha256 against
# the manifest and puts it in place under --root as the hosting guide's
# Updating steps do: server.cfg, state/ and rulesets outside the folder are
# kept. Nothing the master says is trusted beyond the signed manifest: the
# release must be newer than --current, and with --delay-days its signed
# "published" time must be at least that many days old. The archive may hold
# only plain files and folders (no links, devices or paths outside its
# folder); it is unpacked into a folder beside the install first, checked,
# then each file is renamed into place (a running binary keeps its old copy).
# Exit 0 only when the new files are in place. Needs curl, openssl, tar.
set -euo pipefail
master= version= root= current= delay_days=
usage="usage: update.sh --master URL --version X.Y.Z --root DIR [--current X.Y.Z] [--delay-days N]"
while (( $# )); do
    case $1 in
        --master) master=${2%/}; shift 2 ;;
        --version) version=$2; shift 2 ;;
        --root) root=$2; shift 2 ;;
        --current) current=$2; shift 2 ;;
        --delay-days) delay_days=$2; shift 2 ;;
        *) echo "$usage" >&2; exit 2 ;;
    esac
done
[[ -n $master && -n $version && -d $root ]] || { echo "$usage" >&2; exit 2; }
version_re='^[0-9]{1,6}\.[0-9]{1,6}\.[0-9]{1,6}$'
[[ $version =~ $version_re ]] || { echo "not a version: $version" >&2; exit 2; }
[[ -z $current || $current =~ $version_re ]] || { echo "not a version: $current" >&2; exit 2; }
[[ -z $delay_days || $delay_days =~ ^[0-9]{1,4}$ ]] || { echo "not a number of days: $delay_days" >&2; exit 2; }
# 0 when $1 is a newer X.Y.Z than $2.
newer() {
    local -a a b
    IFS=. read -r -a a <<< "$1"; IFS=. read -r -a b <<< "$2"
    for i in 0 1 2; do
        (( 10#${a[i]} > 10#${b[i]} )) && return 0
        (( 10#${a[i]} < 10#${b[i]} )) && return 1
    done
    return 1
}
here=$(cd "$(dirname "$0")/.." && pwd)
key=$here/release-key.pub.pem
for tool in curl openssl tar sha256sum base64; do
    command -v $tool >/dev/null || { echo "update needs $tool; install it or update by hand" >&2; exit 1; }
done
[[ -f $key ]] || { echo "no release key at $key" >&2; exit 1; }
case $(uname -m) in
    x86_64) system=linux-x64 ;;
    aarch64|arm64) system=linux-arm64 ;;
    *) echo "no Promod release for $(uname -m)" >&2; exit 1 ;;
esac
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
# fetch URL NAME SECONDS MAX_BYTES REDIRECTS: redirects are followed to
# https:// only; each file is size-capped and still checked against the
# signed manifest. Returns 1 (and says why) when the download fails.
fetch() {
    local blocks=$(( ($4 + 1023) / 1024 )) proto=()
    [[ $1 == https://* ]] && proto=(--proto "=https")
    rm -f "$work/$2"
    if ! ( ulimit -f "$blocks"; exec curl -fsS -L --connect-timeout 30 --max-redirs "$5" "${proto[@]}" --proto-redir =https --max-time "$3" --retry 2 \
            --max-filesize "$4" "$1" -o "$work/$2" ) 2>"$work/curl.err"; then
        if [[ -f $work/$2 ]] && (( $(stat -c %s "$work/$2") >= blocks * 1024 )); then
            echo "$2: ${1%%/v1/download/*} sent more than $4 bytes" >&2
        else
            cat "$work/curl.err" >&2
        fi
        return 1
    fi
    (( $(stat -c %s "$work/$2") <= $4 )) || { echo "$2: ${1%%/v1/download/*} sent more than $4 bytes" >&2; return 1; }
}
from_master() { fetch "$master/v1/download/$1" "$1" "$2" "$3" 1 || { echo "nothing changed" >&2; exit 1; }; }

echo "release manifest from $master"
from_master release.json 60 1048576
from_master release.json.sig 60 16384
base64 -d "$work/release.json.sig" > "$work/signature"
openssl dgst -sha256 -verify "$key" -signature "$work/signature" "$work/release.json" >/dev/null \
    || { echo "release.json: the signature does not match the project's key; nothing changed" >&2; exit 1; }
# Signed, so its layout is sign_release.py's (indent 1, one value per line).
got=$(sed -n 's/^ "version": "\(.*\)",$/\1/p' "$work/release.json")
[[ $got == "$version" ]] || { echo "the signed release is $got, not $version; nothing changed" >&2; exit 1; }
if [[ -n $current ]] && ! newer "$got" "$current"; then
    echo "the signed release $got is not newer than $current; nothing changed" >&2; exit 1
fi
if [[ -n $delay_days ]]; then
    # The signed time, not the master's word for it.
    published=$(sed -n 's/^ "published": "\([0-9TZ:-]*\)",$/\1/p' "$work/release.json")
    when=$(date -u -d "$published" +%s 2>/dev/null) || when=
    [[ $published =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ && -n $when ]] \
        || { echo "the signed release has no publication time; nothing changed" >&2; exit 1; }
    if (( $(date -u +%s) < when + delay_days * 86400 )); then
        echo "the signed release was published $published, less than $delay_days day(s) ago; nothing changed" >&2; exit 1
    fi
fi
name=promod-server-$version-$system.tar.gz
expected=$(awk -v name="  \"$name\": {" '$0 == name { getline; if (match($0, /[0-9a-f]{64}/)) print substr($0, RSTART, 64) }' "$work/release.json")
[[ -n $expected ]] || { echo "the release has no $name; nothing changed" >&2; exit 1; }
# Its signed size caps the download (sign_release.py writes sha256, then size).
size=$(awk -v name="  \"$name\": {" '$0 == name { getline; getline; if (match($0, /"size": [0-9]{1,12}$/)) print substr($0, RSTART + 8) }' "$work/release.json")
[[ $size =~ ^[0-9]+$ ]] || { echo "the release gives no size for $name; nothing changed" >&2; exit 1; }

# Where the release also publishes it (sign_release.py's "downloads", one
# "  \"<name>\": \"<address>\"" line each): https only, plain characters.
published=$(awk -v line="  \"$name\": \"" '$0 == " \"downloads\": {" { inside = 1; next }
    inside && /^ }/ { inside = 0 }
    inside && index($0, line) == 1 { rest = substr($0, length(line) + 1); sub(/",?$/, "", rest); print rest; exit }' "$work/release.json")
if [[ -n $published && ! $published =~ ^https://[A-Za-z0-9.-]+(:[0-9]{1,5})?/[A-Za-z0-9._~/%+-]*$ ]]; then
    echo "the signed download address for $name is not a plain https:// address; using the master" >&2
    published=
fi
matches() { echo "$expected  $work/$name" | sha256sum -c --quiet - >/dev/null 2>&1; }
got_it=
if [[ -n $published ]]; then
    echo "downloading $name from $published"
    if fetch "$published" "$name" 900 "$size" 3 && matches; then
        got_it=1
    else
        [[ -f $work/$name ]] && ! matches && echo "$name from $published does not match the signed manifest" >&2
        echo "falling back to the master" >&2
    fi
fi
if [[ -z $got_it ]]; then
    echo "downloading $name from $master"
    from_master "$name" 900 "$size"
    matches || { echo "$name does not match the signed manifest; nothing changed" >&2; exit 1; }
fi
listing=$(tar tzf "$work/$name")
if grep -qv "^promod-server-$version-$system/" <<< "$listing" || grep -qE '(^|/)\.\.(/|$)' <<< "$listing"; then
    echo "$name holds files outside its folder; nothing changed" >&2; exit 1
fi
# Plain files and folders only: no link (symbolic or hard), device or fifo.
if tar tvzf "$work/$name" | grep -qv '^[-d]'; then
    echo "$name holds links or special files; nothing changed" >&2; exit 1
fi

# Unpacked beside the install (same file system, so renames are atomic),
# checked, then moved into place file by file.
staging=$(mktemp -d "$root/.promod-update.XXXXXX")
trap 'rm -rf "$work" "$staging"' EXIT
tar xzf "$work/$name" -C "$staging" --strip-components=1 --no-same-owner
if [[ -n $(find "$staging" ! -type f ! -type d -print -quit) ]]; then
    echo "$name unpacked to something other than files and folders; nothing changed" >&2; exit 1
fi
# Every target is checked before anything moves: a link found halfway
# would otherwise stop the update with some files new and some old.
while IFS= read -r -d '' entry; do
    target="$root/${entry#./}"
    [[ -L $target ]] && { echo "$target is a link; nothing changed" >&2; exit 1; }
    [[ -e $target && -d "$staging/${entry#./}" && ! -d $target ]] && { echo "$target is a file where a folder goes; nothing changed" >&2; exit 1; }
    [[ -d $target && -f "$staging/${entry#./}" ]] && { echo "$target is a folder where a file goes; nothing changed" >&2; exit 1; }
done < <(cd "$staging" && find . -mindepth 1 \( -type d -o -type f \) -print0)
while IFS= read -r -d '' dir; do
    mkdir -p "$root/${dir#./}"
done < <(cd "$staging" && find . -mindepth 1 -type d -print0)
while IFS= read -r -d '' file; do
    mv -f "$staging/${file#./}" "$root/${file#./}"
done < <(cd "$staging" && find . -type f -print0)
echo "updated $root to Promod $version"
