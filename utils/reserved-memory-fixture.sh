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
# as real trees have it: this makes the pool a device, without a driver
fdtput -t s "$tree" /reserved-memory/reusable@70010000 compatible shared-dma-pool
fdtput -p -c "$tree" /reserved-memory/claimed@70020000
fdtput -t x "$tree" /reserved-memory/claimed@70020000 reg 0 70020000 0 2000
fdtput "$tree" /reserved-memory/claimed@70020000 reusable
# A reserved-memory child may consume its own pool through a dedicated driver.
fdtput -p -c "$tree" /reserved-memory/driver-owned@700b0000
fdtput -t x "$tree" /reserved-memory/driver-owned@700b0000 reg 0 700b0000 0 2000
fdtput "$tree" /reserved-memory/driver-owned@700b0000 reusable
fdtput -t s "$tree" /reserved-memory/driver-owned@700b0000 compatible "auxiliaryos,reserved-memory-driver-test"
# Room for a kexec-sized hotplug list: released at run time, then imported as
# more parts than the physical map has entries.
fdtput -p -c "$tree" /reserved-memory/fragmented@72000000
fdtput -t x "$tree" /reserved-memory/fragmented@72000000 reg 0 72000000 0 2000000
# Reusable pool whose consumer is disabled, plus an unrelated integer property
# colliding with its phandle value on an active node.
fdtput -p -c "$tree" /reserved-memory/reusable-disabled@700a0000
fdtput -t x "$tree" /reserved-memory/reusable-disabled@700a0000 reg 0 700a0000 0 2000
fdtput -t x "$tree" /reserved-memory/reusable-disabled@700a0000 phandle 101
fdtput "$tree" /reserved-memory/reusable-disabled@700a0000 reusable
fdtput -p -c "$tree" /disabled-reusable-consumer
fdtput -t s "$tree" /disabled-reusable-consumer compatible "auxiliaryos,no-such-driver"
fdtput -t s "$tree" /disabled-reusable-consumer status "disabled"
fdtput -t x "$tree" /disabled-reusable-consumer memory-region 101
fdtput -p -c "$tree" /active-unrelated-prop
fdtput -t x "$tree" /active-unrelated-prop vendor,level 101
# Reusable pool whose consumer sits inside a disabled parent container.
fdtput -p -c "$tree" /reserved-memory/reusable-ancestor-disabled@70040000
fdtput -t x "$tree" /reserved-memory/reusable-ancestor-disabled@70040000 reg 0 70040000 0 2000
fdtput -t x "$tree" /reserved-memory/reusable-ancestor-disabled@70040000 phandle 103
fdtput "$tree" /reserved-memory/reusable-ancestor-disabled@70040000 reusable
fdtput -p -c "$tree" /disabled-bus
fdtput -t s "$tree" /disabled-bus status "disabled"
fdtput -p -c "$tree" /disabled-bus/child-consumer
fdtput -t s "$tree" /disabled-bus/child-consumer compatible "auxiliaryos,no-such-driver"
fdtput -t x "$tree" /disabled-bus/child-consumer memory-region 103
# Flexible dynamic non-no-map pool referenced only by an unmatched placeholder.
fdtput -p -c "$tree" /reserved-memory/dynamic-unused
fdtput -t x "$tree" /reserved-memory/dynamic-unused size 0 4000
fdtput -t x "$tree" /reserved-memory/dynamic-unused alloc-ranges 0 71020000 0 20000
fdtput -t x "$tree" /reserved-memory/dynamic-unused phandle 102
fdtput -p -c "$tree" /unmatched-dynamic-consumer
fdtput -t s "$tree" /unmatched-dynamic-consumer compatible "auxiliaryos,no-such-driver"
fdtput -t x "$tree" /unmatched-dynamic-consumer memory-region 102
# Claimed flexible dynamic pool stays reserved.
fdtput -p -c "$tree" /reserved-memory/dynamic-claimed
fdtput -t x "$tree" /reserved-memory/dynamic-claimed size 0 2000
fdtput -t x "$tree" /reserved-memory/dynamic-claimed alloc-ranges 0 71040000 0 20000
# Fixed-address alloc-ranges (length == size) without reusable stays reserved.
fdtput -p -c "$tree" /reserved-memory/fixed-alloc
fdtput -t x "$tree" /reserved-memory/fixed-alloc size 0 2000
fdtput -t x "$tree" /reserved-memory/fixed-alloc alloc-ranges 0 71060000 0 2000
# Positive walk test: fixed reusable pool kept solely by active node reference.
fdtput -p -c "$tree" /reserved-memory/reusable-walk-kept@70050000
fdtput -t x "$tree" /reserved-memory/reusable-walk-kept@70050000 reg 0 70050000 0 2000
fdtput -t x "$tree" /reserved-memory/reusable-walk-kept@70050000 phandle 105
fdtput "$tree" /reserved-memory/reusable-walk-kept@70050000 reusable
fdtput -p -c "$tree" /walk-kept-consumer
fdtput -t s "$tree" /walk-kept-consumer compatible "auxiliaryos,no-such-driver"
fdtput -t x "$tree" /walk-kept-consumer memory-region 105
# Positive walk test: /chosen framebuffer consumer referencing a reusable pool.
fdtput -p -c "$tree" /reserved-memory/reusable-chosen-fb@70060000
fdtput -t x "$tree" /reserved-memory/reusable-chosen-fb@70060000 reg 0 70060000 0 2000
fdtput -t x "$tree" /reserved-memory/reusable-chosen-fb@70060000 phandle 106
fdtput "$tree" /reserved-memory/reusable-chosen-fb@70060000 reusable
fdtput -p -c "$tree" /chosen/framebuffer@70060000
fdtput -t s "$tree" /chosen/framebuffer@70060000 compatible "auxiliaryos,no-such-fb"
fdtput -t x "$tree" /chosen/framebuffer@70060000 memory-region 106
# Multi-region consumer with empty/zero entry (<0 &A &B>) and phandle-less control.
fdtput -p -c "$tree" /reserved-memory/reusable-multi-a@70070000
fdtput -t x "$tree" /reserved-memory/reusable-multi-a@70070000 reg 0 70070000 0 2000
fdtput -t x "$tree" /reserved-memory/reusable-multi-a@70070000 phandle 107
fdtput "$tree" /reserved-memory/reusable-multi-a@70070000 reusable
fdtput -p -c "$tree" /reserved-memory/reusable-multi-b@70080000
fdtput -t x "$tree" /reserved-memory/reusable-multi-b@70080000 reg 0 70080000 0 2000
fdtput -t x "$tree" /reserved-memory/reusable-multi-b@70080000 phandle 108
fdtput "$tree" /reserved-memory/reusable-multi-b@70080000 reusable
fdtput -p -c "$tree" /reserved-memory/reusable-nophandle@70090000
fdtput -t x "$tree" /reserved-memory/reusable-nophandle@70090000 reg 0 70090000 0 2000
fdtput "$tree" /reserved-memory/reusable-nophandle@70090000 reusable
fdtput -p -c "$tree" /multi-region-consumer
fdtput -t s "$tree" /multi-region-consumer compatible "auxiliaryos,no-such-driver"
fdtput -t x "$tree" /multi-region-consumer memory-region 0 107 108
# Pending matched driver referencing a flexible dynamic pool (placeholder fallback cannot save it).
fdtput -p -c "$tree" /reserved-memory/dynamic-pending
fdtput -t x "$tree" /reserved-memory/dynamic-pending size 0 2000
fdtput -t x "$tree" /reserved-memory/dynamic-pending alloc-ranges 0 71080000 0 20000
fdtput -t x "$tree" /reserved-memory/dynamic-pending phandle 109
fdtput -p -c "$tree" /pending-driver-consumer
fdtput -t s "$tree" /pending-driver-consumer compatible "auxiliaryos,reserved-memory-pending-test"
fdtput -t x "$tree" /pending-driver-consumer memory-region 109
# Exceed the 64-entry claim table with 65 unused flexible dynamic pools to verify
# exact released-set tracking does not refuse retained pools on late claim.
i=0
while [ "$i" -lt 65 ]; do
	name=$(printf 'dynamic-bulk-%02u' "$i")
	fdtput -p -c "$tree" "/reserved-memory/$name"
	fdtput -t x "$tree" "/reserved-memory/$name" size 0 1000
	fdtput -t x "$tree" "/reserved-memory/$name" alloc-ranges 0 71100000 0 100000
	i=$((i + 1))
done
fdtput -p -c "$tree" /reserved-memory/efi-exact@ffffd000
fdtput -t x "$tree" /reserved-memory/efi-exact@ffffd000 size 0 1000
fdtput -t x "$tree" /reserved-memory/efi-exact@ffffd000 alloc-ranges 0 ffffd000 0 1000
fdtput "$tree" /reserved-memory/efi-exact@ffffd000 no-map
fdtput -p -c "$tree" /reserved-memory/efi-anywhere
fdtput -t x "$tree" /reserved-memory/efi-anywhere size 0 1000
fdtput "$tree" /reserved-memory/efi-anywhere no-map
