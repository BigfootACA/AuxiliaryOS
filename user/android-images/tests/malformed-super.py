#!/usr/bin/env python3
"""Create small patch scripts for malformed logical-partition metadata."""

import hashlib
import pathlib
import struct
import sys

LP_BASE = 12288
LP_LIMIT = 1024 * 1024
GEOMETRY_OFFSETS = (4096, 8192)
METADATA_OFFSETS = (LP_BASE, LP_BASE + 2 * 65536)
PREFIX_SIZE = 262144



def get32(data, offset):
	return struct.unpack_from("<I", data, offset)[0]


def put16(data, offset, value):
	struct.pack_into("<H", data, offset, value)


def put32(data, offset, value):
	struct.pack_into("<I", data, offset, value)


def put64(data, offset, value):
	struct.pack_into("<Q", data, offset, value)


def refresh_geometry(data, offset):
	data[offset + 8:offset + 40] = b"\0" * 32
	data[offset + 8:offset + 40] = hashlib.sha256(
		data[offset:offset + 52]).digest()


def refresh_header(data, offset, table=True):
	size = get32(data, offset + 8)
	bytes_ = get32(data, offset + 44)
	if table:
		data[offset + 48:offset + 80] = hashlib.sha256(
			data[offset + size:offset + size + bytes_]).digest()
	data[offset + 12:offset + 44] = b"\0" * 32
	data[offset + 12:offset + 44] = hashlib.sha256(
		data[offset:offset + size]).digest()


def all_headers(data, mutate):
	for offset in METADATA_OFFSETS:
		mutate(data, offset)


def make_variants(original):
	variants = {}

	def bad_magic(data, offset):
		put32(data, offset, 0xdeadbeef)
		refresh_header(data, offset)

	variants["bad-magic"] = lambda data: all_headers(data, bad_magic)

	def bad_version(data, offset):
		put16(data, offset + 4, 11)
		refresh_header(data, offset)

	variants["bad-version"] = lambda data: all_headers(data, bad_version)

	def bad_geometry(data):
		for offset in GEOMETRY_OFFSETS:
			put32(data, offset + 40, LP_LIMIT + 1)
			refresh_geometry(data, offset)

	variants["bad-geometry"] = bad_geometry

	def bad_header_hash(data, offset):
		data[offset + 12] ^= 1

	variants["bad-header-hash"] = lambda data: all_headers(data, bad_header_hash)

	def bad_table_hash(data, offset):
		size = get32(data, offset + 8)
		data[offset + size] ^= 1
		refresh_header(data, offset, table=False)

	variants["bad-table-hash"] = lambda data: all_headers(data, bad_table_hash)

	def bad_stride(data, offset):
		put32(data, offset + 80 + 8, 1)
		refresh_header(data, offset)

	variants["bad-stride"] = lambda data: all_headers(data, bad_stride)

	def bad_offset(data, offset):
		put32(data, offset + 80, get32(data, offset + 44) + 1)
		refresh_header(data, offset)

	variants["bad-offset"] = lambda data: all_headers(data, bad_offset)

	def bad_extent(data, offset):
		size = get32(data, offset + 8)
		row = offset + size + get32(data, offset + 80 + 12)
		put32(data, row + 8, 2)
		refresh_header(data, offset)

	variants["bad-extent"] = lambda data: all_headers(data, bad_extent)

	def bad_device_size(data, offset):
		size = get32(data, offset + 8)
		row = offset + size + get32(data, offset + 80 + 3 * 12)
		put64(data, row + 16, 0xffffffffffffffff)
		refresh_header(data, offset)

	variants["bad-device-size"] = lambda data: all_headers(data, bad_device_size)

	return variants


def octal_bytes(data):
	return "".join("\\0%03o" % value for value in data)


def changed_runs(original, mutated):
	pos = 0
	while pos < len(original):
		if original[pos] == mutated[pos]:
			pos += 1
			continue
		start = pos
		while pos < len(original) and original[pos] != mutated[pos]:
			pos += 1
		yield start, mutated[start:pos]


def write_script(path, original, variants):
	lines = [
		"#!/bin/sh",
		"sup=$1",
		"tool=$2",
		"tmp=/tmp/android-super-malformed",
	]
	for name, mutate in variants.items():
		mutated = bytearray(original)
		mutate(mutated)
		lines.extend([
			"truncate -s 16777216 \"$tmp\" || exit 1",
			"dd if=\"$sup\" of=\"$tmp\" bs=65536 count=4 conv=notrunc 2>/dev/null || exit 1",
		])
		for offset, data in changed_runs(original, mutated):
			lines.append(
				"printf '%%b' '%s' | dd of=\"$tmp\" bs=1 "
				"seek=%d conv=notrunc 2>/dev/null || exit 1" %
				(octal_bytes(data), offset))
		lines.append("echo 'malformed case %s expects parser rejection'" % name)
		lines.extend([
			"if \"$tool\" super \"$tmp\" _a list; then exit 1; fi",
			"rm \"$tmp\" || exit 1",
		])
	mutated = bytearray(original)
	variants["bad-header-hash"](mutated)
	lines.extend([
		"truncate -s 16777216 \"$tmp\" || exit 1",
		"dd if=\"$sup\" of=\"$tmp\" bs=65536 count=4 conv=notrunc 2>/dev/null || exit 1",
	])
	for offset, data in changed_runs(original, mutated):
		lines.append(
			"printf '%%b' '%s' | dd of=\"$tmp\" bs=1 "
			"seek=%d conv=notrunc 2>/dev/null || exit 1" %
			(octal_bytes(data), offset))
	lines.append("if [ \"$3\" = negative ]; then")
	lines.extend([
		"echo 'malformed negative control disables metadata header checksum'",
		"LP_TEST_DISABLE_CHECK='metadata header checksum'",
		"export LP_TEST_DISABLE_CHECK",
		"if \"$tool\" super \"$tmp\" _a list; then exit 1; fi",
		"unset LP_TEST_DISABLE_CHECK",
		"fi",
		"rm \"$tmp\" || exit 1",
	])
	lines.append("exit 0")
	path.write_text("\n".join(lines) + "\n")


def main():
	if len(sys.argv) != 3:
		return 2
	source = pathlib.Path(sys.argv[1])
	root = pathlib.Path(sys.argv[2])
	original = bytearray(source.read_bytes()[:PREFIX_SIZE])
	if len(original) != PREFIX_SIZE:
		return 1
	variants = make_variants(original)
	write_script(root / "malformed-super.sh", original, variants)
	return 0


if __name__ == "__main__":
	sys.exit(main())
