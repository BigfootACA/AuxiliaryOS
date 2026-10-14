/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_PCI_FUNCTION_H
#define KERNEL_PCI_FUNCTION_H

#include <kernel/core/driver.h>
#include <kernel/pci/pci.h>

typedef struct pci_function_owner pci_function_owner;
typedef struct pci_function_driver pci_function_driver;

enum pci_function_role {
	PCI_FUNCTION_OWNER,
};

/* Descriptors, ID tables and firmware trees must have static lifetime. */
struct pci_function_driver {
	const driver *owner_driver;
	const struct pci_device_id *id_table;
};

int pci_function_driver_register(const pci_function_driver *driver);
int pci_function_driver_unregister(const pci_function_driver *driver);
int pci_function_probe_pending(const pci_function_driver *driver);

/* Borrowed only for the duration of the owner's probe/remove callback. */
int pci_function_for_callback(device *dev, const pci_function_driver *driver,
			      enum pci_function_role role, pci_function_owner **out);
/* External lookup and use retain a device_snapshot as well as this reference. */
int pci_function_get_ready(device *dev, const pci_function_driver *driver,
			   enum pci_function_role role, pci_function_owner **out);
void pci_function_put(pci_function_owner *owner);
device *pci_function_dma_device(const pci_function_owner *owner);
pci_dev *pci_function_pci_device(const pci_function_owner *owner);

#endif
