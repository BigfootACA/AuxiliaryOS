/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_KEXEC_RUNTIME_MAP_H
#define KERNEL_TESTS_KEXEC_RUNTIME_MAP_H

#include"physical-probe.h"
#include<kernel/mm/pinned.h>

/* Independent post-handoff page tables: RX service body, RWX jump literals,
 * RW/XN state, and separate virtual displacements for all three resources. */
extern mm_pinned_region*kexec_probe_runtime_map(kexec_physical_probe*probe,bool el2);

#endif
