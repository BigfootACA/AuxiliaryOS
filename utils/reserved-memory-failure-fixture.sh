#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu

tree=$1

# The generic reserved-memory fixture already owns this exact page. Select
# whether the unavailable dynamic request must fail closed.
fdtput -p -c "$tree" /reserved-memory/no-free-range
fdtput -t x "$tree" /reserved-memory/no-free-range size 0 1000
fdtput -t x "$tree" /reserved-memory/no-free-range alloc-ranges 0 70004000 0 1000
if [ "${2:-}" = no-map ];then
	fdtput "$tree" /reserved-memory/no-free-range no-map
fi
