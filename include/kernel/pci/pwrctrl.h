/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_PCI_PWRCTRL_H
#define KERNEL_PCI_PWRCTRL_H

#include <kernel/core/driver.h>
#include <kernel/pci/pci.h>

typedef struct pci_pwrctrl_provider pci_pwrctrl_provider;
typedef struct pci_pwrctrl_group pci_pwrctrl_group;
typedef struct pci_pwrctrl_driver pci_pwrctrl_driver;

enum pci_pwrctrl_state {
	PCI_PWRCTRL_UNKNOWN,
	PCI_PWRCTRL_OFF,
	PCI_PWRCTRL_ENABLING,
	PCI_PWRCTRL_ACTIVE,
	PCI_PWRCTRL_ROLLBACK_PENDING,
};

struct pci_pwrctrl_ops {
	int (*power_on)(pci_pwrctrl_provider *provider);
	int (*power_off)(pci_pwrctrl_provider *provider);
};

/* Descriptors, ops and firmware trees retain static lifetime.
 * Resolve returns ENOENT for an unrelated target.
 * Controls consume external suppliers, never host configuration resources.
 */
struct pci_pwrctrl_driver {
	const driver *control_driver;
	/* Pure firmware parser, also called after factory unregister. */
	int (*host_requirement)(pci_host_bridge *host, bool *required);
	int (*resolve)(pci_host_bridge *host, const of_node *requirement,
		       of_node *control, device **parent);
};

int pci_pwrctrl_driver_register(const pci_pwrctrl_driver *driver);
int pci_pwrctrl_driver_unregister(const pci_pwrctrl_driver *driver);
/* Available only in the actual explicit control probe/remove callback. */
int pci_pwrctrl_control_target(device *control, of_node *target);
bool pci_pwrctrl_is_control(const device *dev);

/* Register resources in a real generic probe; hardware state starts UNKNOWN.
 * A group reference prevents unregister and backend resource release.
 */
int pci_pwrctrl_register(device *control, const of_node *target,
			 const struct pci_pwrctrl_ops *ops, void *private,
			 pci_pwrctrl_provider **out);
int pci_pwrctrl_unregister(pci_pwrctrl_provider *provider);
void *pci_pwrctrl_get_data(const pci_pwrctrl_provider *provider);

/* An error can retain *group; retry or checked destroy that same pointer. */
int pci_pwrctrl_prepare(pci_host_bridge *host, pci_pwrctrl_group **group);
int pci_pwrctrl_power_on(pci_pwrctrl_group *group);
int pci_pwrctrl_power_off(pci_pwrctrl_group *group);
/* Call after PCI cleanup. Failed removal retains all unfinished records. */
int pci_pwrctrl_destroy(pci_pwrctrl_group *group);
enum pci_pwrctrl_state pci_pwrctrl_get_state(const pci_pwrctrl_group *group);
bool pci_pwrctrl_has_requirements(const pci_pwrctrl_group *group);
/* Pure required-declaration/ACTIVE check; never powers hardware or rescans. */
int pci_pwrctrl_check_ready(pci_host_bridge *host);

#endif
