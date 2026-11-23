#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Require the half-float regression script to exercise GCC output.

set -eu

[ "$#" -eq 1 ] || {
	echo "usage: $0 OUTPUT" >&2
	exit 2
}
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
output=$(CDPATH= cd -- "$1" && pwd)
mkdir -p "$output"
log="$output/runtime.log"
gcc_real=${GCC_X86_64_CC:-$(command -v gcc)}
gcc_log="$output/gcc-commands.log"
gcc_wrapper="$output/gcc-wrapper"
cat >"$gcc_wrapper" <<EOF
#!/bin/sh
printf '%s\\n' "\$*" >>"$gcc_log"
exec "$gcc_real" "\$@"
EOF
chmod +x "$gcc_wrapper"
status=0
GCC_X86_64_CC="$gcc_wrapper" sh "$root/utils/test-half-float-runtime.sh" \
	"$output/runtime" >"$log" 2>&1 || status=$?
grep -Fq 'gcc-x86_64/libc/libgcc.c.o' "$gcc_log" || {
	echo "half-float runtime test did not compile libc/libgcc.c with GCC x86_64" >&2
	cat "$log" >&2
	exit 1
}
grep -Fq 'gcc-x86_64/user/libc/math.c.o' "$gcc_log" || {
	echo "half-float runtime test did not compile libc with GCC x86_64" >&2
	cat "$log" >&2
	exit 1
}
if [ "$status" -ne 0 ];then
	cat "$log" >&2
	exit "$status"
fi
grep -Fq 'GCC x86_64 output is unchanged' "$log" || {
	echo "half-float runtime test did not verify GCC x86_64 output" >&2
	cat "$log" >&2
	exit 1
}
echo "half-float runtime test covers GCC x86_64 output"
