# syntax=docker/dockerfile:1.7
# Release build environment for the native server binaries.
# Debian 11 (glibc 2.31): Linux binaries built here run on that and anything
# newer (Ubuntu 20.04+, Debian 11+, RHEL/Rocky 9). mingw-w64 cross-compiles
# the Windows ones, and the aarch64 cross g++ the Arm ones (Oracle's Ampere
# machines, Raspberry Pi 4/5); qemu-user runs the Arm builds' tests here.
# Debian 11 is past its LTS and its security archive is
# gone, so packages come from the snapshot the image itself was made from
# (pinned: the same packages on every build).
# OpenSSL (https:// masters) is built here from its release tarball, pinned
# by checksum, as static libraries for x86_64 and aarch64: Debian 11's own is
# 1.1.1, out of support since 2023, and a static link would freeze it into
# every server. 3.5 is OpenSSL's LTS line (to 2030); bump OPENSSL_VERSION and
# its sha256 (from the release's .sha256 file) for its security releases.
# --openssldir is Debian's and Ubuntu's; the lobby finds the CA bundle itself
# on other distributions (lobby/web.cpp).
FROM debian:bullseye-slim@sha256:e5b6442dd2e9684cf5e87d8338b5968f3b348636fc0be6d7850a381e3731a2bd
RUN printf '%s\n' \
      'deb http://snapshot.debian.org/archive/debian/20260824T000000Z bullseye main' \
      'deb http://snapshot.debian.org/archive/debian-security/20260824T000000Z bullseye-security main' \
      'deb http://snapshot.debian.org/archive/debian/20260824T000000Z bullseye-updates main' \
      > /etc/apt/sources.list \
 && apt-get -o Acquire::Check-Valid-Until=false update \
 && apt-get install -y --no-install-recommends g++ gcc make g++-mingw-w64-x86-64 gcc-mingw-w64-x86-64 \
      g++-aarch64-linux-gnu gcc-aarch64-linux-gnu qemu-user-static perl \
 && rm -rf /var/lib/apt/lists/*
ARG OPENSSL_VERSION=3.5.10
ADD --checksum=sha256:809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03 \
    https://github.com/openssl/openssl/releases/download/openssl-${OPENSSL_VERSION}/openssl-${OPENSSL_VERSION}.tar.gz /tmp/openssl.tar.gz
RUN set -e; \
    for spec in "linux-x86_64 /usr/local -" "linux-aarch64 /usr/aarch64-linux-gnu aarch64-linux-gnu-"; do \
        set -- $spec; rm -rf /tmp/openssl && mkdir /tmp/openssl && tar -xzf /tmp/openssl.tar.gz -C /tmp/openssl --strip-components=1; \
        cd /tmp/openssl; cross=""; [ "$3" = - ] || cross="--cross-compile-prefix=$3"; \
        ./Configure "$1" $cross --prefix="$2" --libdir=lib --openssldir=/usr/lib/ssl \
            no-shared no-module no-engine no-dso no-tests no-docs no-apps >/dev/null; \
        make -j"$(nproc)" >/dev/null; make install_dev >/dev/null; cd /; \
    done; \
    ln -s /usr/local/lib/libssl.a /usr/local/lib/libcrypto.a /usr/lib/x86_64-linux-gnu/; \
    rm -rf /tmp/openssl /tmp/openssl.tar.gz
