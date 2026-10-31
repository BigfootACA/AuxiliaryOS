#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Build reference frames and run the decoder/reassembly test.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${OUT:-"$here/out"}
python=${PYTHON:-python3}
rm -rf "$out"
mkdir -p "$out"
"$python" "$here/make_fixture.py" "$out/log.txt" "${SIZE:-120000}"
"$python" "$here/encode.py" "$out/log.txt" "$out/frames" \
	--session 0x8750c0de --block-size "${BLOCK_SIZE:-700}" --animate
node "$here/decode_test.js" "$out/frames" "$out/log.txt"
echo "frames and animation: $out/frames"
