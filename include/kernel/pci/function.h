/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_PCI_FUNCTION_H
#define KERNEL_PCI_FUNCTION_H

#include <kernel/core/driver.h>
#include <kernel/pci/pci.h>

typedef struct pci_function_owner pci_function_owner;
typedef struct pci_function_driver pci_function_driver;
typedef struct pci_function_child pci_function_child;
typedef struct pci_function_child_driver pci_function_child_driver;

enum pci_function_role {
	PCI_FUNCTION_OWNER,
	PCI_FUNCTION_GPIO,
	PCI_FUNCTION_MAC,
};

/* Descriptors, ID tables and firmware trees must have static lifetime. */
struct pci_function_driver {
	const driver *owner_driver;
	const struct pci_device_id *id_table;
	/* Returns the function to the state the next OS expects; optional. */
	const pci_handoff_ops *handoff;
};

struct pci_function_child_driver {
	const driver *child_driver;
	enum pci_function_role role;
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

/* One live child per role, published only from the owner probe callback.
 * Activation waits for STARTED; resources come from the parent's private map.
 * Runtime init must match data_size exactly and cannot accompany data_init.
 * A child has no firmware node; provider aliases belong to its own framework.
 */
int pci_function_child_publish(pci_function_owner *owner,
			       const pci_function_child_driver *driver,
			       const void *init, size_t init_size,
			       pci_function_child **out);
/* Borrowed only for the duration of the child's probe/remove callback. */
int pci_function_child_for_callback(device *dev,
				    const pci_function_child_driver *driver,
				    enum pci_function_role role,
				    pci_function_child **out);
/* These getters borrow from a callback, counted handle or publishing owner. */
pci_function_owner *pci_function_child_parent(const pci_function_child *child);
device *pci_function_child_device(const pci_function_child *child);
/* External lookup and use also retain a device_snapshot. */
int pci_function_child_get_ready(device *parent,
				 const pci_function_driver *parent_driver,
				 const pci_function_child_driver *child_driver,
				 enum pci_function_role role,
				 pci_function_child **out);
void pci_function_child_put(pci_function_child *child);
/* Failed cleanup retains the same handle and its internal parent lease. */
int pci_function_child_unregister(pci_function_child *child);

#endif
