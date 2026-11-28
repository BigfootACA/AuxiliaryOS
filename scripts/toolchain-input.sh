#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Print identities that invalidate measured toolchain capabilities.

set -eu

[ "$#" -eq 8 ] || {
	echo "usage: $0 CC CXX CCLD AS AR RANLIB NM LD" >&2
	exit 2
}

tool_identity()
{
	name=$1
	command=$2
	set -- $command
	[ "$#" -gt 0 ] || {
		echo "toolchain-input: empty $name command" >&2
		exit 1
	}
	executable=$1
	path=$(command -v "$executable" 2>/dev/null || true)
	[ -n "$path" ] || {
		echo "toolchain-input: $name tool is not found: $executable" >&2
		exit 1
	}
	resolved=$(readlink -f -- "$path" 2>/dev/null || true)
	[ -n "$resolved" ] && [ -f "$resolved" ] || {
		echo "toolchain-input: cannot resolve $name tool: $path" >&2
		exit 1
	}
	digest=$(sha256sum -- "$resolved" | awk '{print $1}')
	version=$($executable --version 2>&1 | sed -n '1p' | tr '\n' ' ')
	[ -n "$version" ] || {
		echo "toolchain-input: $name tool has no --version output: $executable" >&2
		exit 1
	}
	printf '%s_PATH=%s\n' "$name" "$path"
	printf '%s_RESOLVED=%s\n' "$name" "$resolved"
	printf '%s_SHA256=%s\n' "$name" "$digest"
	printf '%s_VERSION=%s\n' "$name" "$version"
}

tool_identity CC "$1"
tool_identity CXX "$2"
tool_identity CCLD "$3"
tool_identity AS "$4"
tool_identity AR "$5"
tool_identity RANLIB "$6"
tool_identity NM "$7"
tool_identity LD "$8"
