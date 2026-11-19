#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
: "${O:?set O to the session build directory}"
mkdir -p "$O/wimlib-fixture"
cd "$O/wimlib-fixture"
fixture=$PWD
host=${WIMLIB_HOST:-aarch64-linux-gnu}
jobs=${BUILD_JOBS:-8}
ntfs='ntfs-3g-2022.10.3'
wim=wimlib-1.14.4

fetch() {
	url=$1 sum=$2
	archive=${url##*/}
	if [ ! -f "$archive" ]; then
		curl -fLsS -o "$archive.part" "$url"
		mv "$archive.part" "$archive"
	fi
	printf '%s  %s\n' "$sum" "$archive" | sha256sum -c
	printf '%s  %s\n' "$sum" "$archive" >>sources.sha256
	printf '%s\n' "$url" >>sources.urls
}

: >sources.sha256
: >sources.urls
fetch https://deb.debian.org/debian/pool/main/n/ntfs-3g/ntfs-3g_2022.10.3.orig.tar.gz \
	8bd7749ea9d8534c9f0664d48b576e90b96d45ec8803c9427f6ffaa2f0dde299
tar xf "$archive"
fetch https://deb.debian.org/debian/pool/main/w/wimlib/wimlib_1.14.4.orig.tar.gz \
	3633db2b6c8b255eb86d3bf3df3059796bd1f08e50b8c9728c7eb66662e51300
tar xf "$archive"

export CC="${WIMLIB_CC:-$host-gcc}"
export AR="${WIMLIB_AR:-$host-ar}"
export RANLIB="${WIMLIB_RANLIB:-$host-ranlib}"
(
	cd "$ntfs"
	autoreconf -fi
	./configure --build="$(./config.guess)" --host="$host" --prefix="$fixture/ntfs" \
		--disable-shared --enable-static --disable-ntfs-3g --disable-ntfsprogs \
		--disable-plugins --disable-ldconfig --without-uuid
	make -j"$jobs"
	make install rootlibdir="$fixture/ntfs/lib"
)
(
	cd "$wim"
	PKG_CONFIG_LIBDIR="$fixture/ntfs/lib/pkgconfig" \
		./configure --build="$(./build-aux/config.guess)" --host="$host" \
		--disable-shared --enable-static --with-ntfs-3g --without-fuse
	rm -f wimlib-imagex
	make -j"$jobs" LDFLAGS=-all-static wimlib-imagex
)
binary=$wim/wimlib-imagex
readelf -h "$binary" | grep -q 'Machine:.*AArch64'
if readelf -l -d "$binary" | grep -Eq 'INTERP|NEEDED'; then
	echo 'wimlib-imagex is not statically linked' >&2
	exit 1
fi
install -m 755 "$binary" "$fixture/wimlib-imagex"

# Installation images ship the full corresponding upstream sources alongside
# the separate executable. Preserve the actual upstream license notices.
install -m 644 "$wim/COPYING" wimlib-notice
install -m 644 "$wim/COPYING.GPLv3" wimlib-GPLv3
install -m 644 "$wim/COPYING.LGPLv3" wimlib-LGPLv3
install -m 644 "$ntfs/COPYING" ntfs-3g-GPLv2
install -m 644 "$ntfs/COPYING.LIB" ntfs-3g-COPYING.LIB
cat >SOURCE-OFFER <<'EOF'
The installation image contains wimlib-imagex 1.14.4 linked with libntfs-3g
2022.10.3. AuxiliaryOS calls this separate executable through exec.

This executable is distributed under GPL version 3 or later. The original
notices and complete license texts are in this directory.

Corresponding source is supplied alongside the executable. This directory
contains the original source archives and the script used to configure and
build them. The same pinned archives are available at the URLs in
sources.urls. Verify them using sources.sha256. Redistributors must preserve
access to corresponding source or use an applicable GPL source offer option.
EOF
