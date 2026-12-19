#!/bin/sh
set -eu

out=${1:-fastboot-test}
mkdir -p "$out"

cc=${CC:-cc}
common="-std=gnu11 -Iinclude -Iuser -I."

$cc $common tests/fastboot/protocol.c \
	kernel/drivers/usb/gadget/fastboot/protocol.c \
	kernel/drivers/usb/gadget/fastboot/secure.c \
	-o "$out/protocol"
"$out/protocol"

# The sparse parser is independent of the target block layer. Supply the
# small emit adapter here so the same parser can be checked on a host.
$cc $common tests/fastboot/image.c user/fastboot/sparse.c libc/crypt/crc32.c \
	-x c -o "$out/sparse" - <<'EOF'
#include <errno.h>
#include <string.h>
#include "user/fastboot/image.h"
int image_emit(struct image_output *o, const uint8_t *data, size_t length)
{
	if (length > o->capacity - o->offset)
		return EFBIG;
	if (data)
		memcpy(o->buffer, data, length);
	int error = o->emit(o->ctx, o->offset, data, length);
	if (!error)
		o->offset += length;
	return error;
}
EOF
"$out/sparse"
python3 utils/test-fastboot-image.py --selftest-log-probe
