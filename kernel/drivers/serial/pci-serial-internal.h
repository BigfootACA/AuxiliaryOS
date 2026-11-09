/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_DRIVERS_SERIAL_PCI_SERIAL_INTERNAL_H
#define KERNEL_DRIVERS_SERIAL_PCI_SERIAL_INTERNAL_H

#include<errno.h>
#include<kernel/core/driver.h>

typedef int(*pci_serial_unregister_fn)(device*backend);
typedef void(*pci_serial_release_fn)(device*backend);

static inline int pci_serial_release_unregistered(
	device*backend,pci_serial_unregister_fn unregister,
	pci_serial_release_fn release
){
	int r;
	if(!backend||!unregister||!release)return EINVAL;
	if((r=unregister(backend))!=0)return r;
	release(backend);
	return 0;
}

#endif
