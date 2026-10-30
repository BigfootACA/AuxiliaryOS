#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Regenerate the checked-in AML fixture with a host iasl or one built under O=.
set -eu
TOPDIR=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
IASL=${IASL:-$(command -v iasl || true)}
if [ -z "$IASL" ] || [ ! -x "$IASL" ]; then
	echo "iasl not found; install acpica-tools or set IASL=/path/to/iasl" >&2
	exit 1
fi
exec python3 "$TOPDIR/utils/gen-acpi-fixture.py" \
	--iasl "$IASL" \
	--source "$TOPDIR/kernel/tests/firmware/acpi/aml-fixture.asl" \
	--output "$TOPDIR/kernel/tests/firmware/acpi/aml-fixture.c" \
	--symbol acpi_aml_fixture
