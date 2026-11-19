#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Populate an empty directory with raw images suitable for virtio-blk.
set -eu
cd "$1"
lpmake --metadata-size 65536 --metadata-slots 2 --device-size 16777216 \
	--partition system_a:readonly:1048576 --force-full-image --output super.img
openssl genrsa -out fixture.pem 2048 2>/dev/null
truncate -s 4096 payload.img
avbtool add_hash_footer --image payload.img --partition_name data \
	--partition_size 131072 --algorithm NONE
avbtool make_vbmeta_image --key fixture.pem --algorithm SHA256_RSA2048 \
	--rollback_index 37 --padding_size 4096 --include_descriptors_from_image payload.img \
	--output signed.img
avbtool make_vbmeta_image --algorithm NONE --rollback_index 37 \
	--padding_size 4096 --output unsigned.img
avbtool extract_public_key --key fixture.pem --output key.avbpubkey
rm fixture.pem
