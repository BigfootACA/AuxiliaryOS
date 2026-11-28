#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu

# Requires a 3 GiB virt guest.
tree=$1
fdtput "$tree" / auxiliaryos,reserved-memory-test
fdtput -p -c "$tree" /reserved-memory
fdtput -t x "$tree" /reserved-memory '#address-cells' 2
fdtput -t x "$tree" /reserved-memory '#size-cells' 2
fdtput "$tree" /reserved-memory ranges
fdtput -p -c "$tree" /iommu-provider
fdtput -t x "$tree" /iommu-provider phandle 1
fdtput -t x "$tree" /iommu-provider '#address-cells' 2
fdtput -t x "$tree" /iommu-provider '#size-cells' 2
fdtput -p -c "$tree" /reserved-memory/iommu-only
fdtput -t x "$tree" /reserved-memory/iommu-only iommu-addresses 1 0 0 0 1000
fdtput -p -c "$tree" /reserved-memory/nomap@70000001
fdtput -t x "$tree" /reserved-memory/nomap@70000001 reg 0 70000001 0 1000
fdtput "$tree" /reserved-memory/nomap@70000001 no-map
fdtput -p -c "$tree" /reserved-memory/mapped@70004000
fdtput -t x "$tree" /reserved-memory/mapped@70004000 reg 0 70004000 0 1000
fdtput -p -c "$tree" /reserved-memory/mapped-splash@70030000
fdtput -t x "$tree" /reserved-memory/mapped-splash@70030000 reg 0 70030000 0 1000
fdtput -t s "$tree" /reserved-memory/mapped-splash@70030000 label cont_splash_region
fdtput -p -c "$tree" /reserved-memory/dynamic
fdtput -t x "$tree" /reserved-memory/dynamic size 0 3000
fdtput -t x "$tree" /reserved-memory/dynamic alloc-ranges 0 71000000 0 10000
fdtput "$tree" /reserved-memory/dynamic no-map
fdtput -t s "$tree" /reserved-memory/dynamic label cont_splash_region
fdtput -p -c "$tree" /reserved-memory/anywhere
fdtput -t x "$tree" /reserved-memory/anywhere size 0 2000
fdtput "$tree" /reserved-memory/anywhere no-map
fdtput -p -c "$tree" /reserved-memory/alias-three
fdtput -t x "$tree" /reserved-memory/alias-three size 0 2000
fdtput -t x "$tree" /reserved-memory/alias-three alloc-ranges 0 50000000 0 3000
fdtput "$tree" /reserved-memory/alias-three no-map
fdtput -p -c "$tree" /reserved-memory/alias-disjoint
fdtput -t x "$tree" /reserved-memory/alias-disjoint size 0 1000
fdtput -t x "$tree" /reserved-memory/alias-disjoint alloc-ranges 0 50010000 0 5000
fdtput "$tree" /reserved-memory/alias-disjoint no-map
fdtput -p -c "$tree" /reserved-memory/alias-large
fdtput -t x "$tree" /reserved-memory/alias-large size 0 1000
fdtput -t x "$tree" /reserved-memory/alias-large alloc-ranges 0 50100000 0 100000
fdtput "$tree" /reserved-memory/alias-large no-map
fdtput -p -c "$tree" /reserved-memory/full
fdtput -t x "$tree" /reserved-memory/full size 0 2000
fdtput -t x "$tree" /reserved-memory/full alloc-ranges 0 0 ffffffff ffffffff
fdtput "$tree" /reserved-memory/full no-map
fdtput -p -c "$tree" /reserved-memory/exact@74000000
fdtput -t x "$tree" /reserved-memory/exact@74000000 size 0 400000
fdtput -t x "$tree" /reserved-memory/exact@74000000 alloc-ranges 0 74000000 0 400000
fdtput "$tree" /reserved-memory/exact@74000000 no-map
fdtput -p -c "$tree" /reserved-memory/exact@c2000000
fdtput -t x "$tree" /reserved-memory/exact@c2000000 size 0 400000
fdtput -t x "$tree" /reserved-memory/exact@c2000000 alloc-ranges 0 c2000000 0 400000
fdtput "$tree" /reserved-memory/exact@c2000000 no-map
fdtput -p -c "$tree" /reserved-memory/reusable@70010000
fdtput -t x "$tree" /reserved-memory/reusable@70010000 reg 0 70010000 0 2000
fdtput "$tree" /reserved-memory/reusable@70010000 reusable
fdtput -p -c "$tree" /reserved-memory/claimed@70020000
fdtput -t x "$tree" /reserved-memory/claimed@70020000 reg 0 70020000 0 2000
fdtput "$tree" /reserved-memory/claimed@70020000 reusable
# Room for a kexec-sized hotplug list: released at run time, then imported as
# more parts than the physical map has entries.
fdtput -p -c "$tree" /reserved-memory/fragmented@72000000
fdtput -t x "$tree" /reserved-memory/fragmented@72000000 reg 0 72000000 0 1000000
