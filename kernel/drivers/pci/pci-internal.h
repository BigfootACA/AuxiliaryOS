/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_PCI_INTERNAL_H
#define _KERNEL_DRIVERS_PCI_INTERNAL_H

#include<kernel/pci/pci.h>

#define PCI_VENDOR_RETRY_MAX_MS 60000U

struct pci_vendor_retry {
	unsigned int attempts;
	unsigned int waited_ms;
};

int pci_enable_rrs_sv(pci_dev *dev);
int pci_bridge_wait_ready(pci_dev *dev);
int pci_wait_reset_vendor(pci_bus *bus, uint8_t devfn, uint32_t *id,
			  struct pci_vendor_retry *retry);
int pci_wait_vendor_id(pci_bus *bus, uint8_t devfn, uint32_t *id,
			unsigned int timeout_ms, struct pci_vendor_retry *retry);

int pci_scan_late_endpoints(pci_host_bridge *host);
int pci_host_begin_endpoint_scan(pci_host_bridge *host);
void pci_host_end_endpoint_scan(pci_host_bridge *host);
int pci_host_scan_enter(pci_host_bridge *host);
void pci_host_scan_exit(pci_host_bridge *host);

int pci_route_test(pci_host_bridge *host);
bool pci_host_registration_pending(pci_host_bridge *host);
bool pci_scan_observation_complete(void);
int pci_numa_path_format(
	const pci_dev*dev,char*path,size_t size
);

extern int pci_scan_host(pci_host_bridge*host);
extern int pci_scan_cleanup(pci_host_bridge*host);
extern int pci_probe_bars(pci_dev*dev);
extern int pci_assign_resources(pci_host_bridge*host);
extern void pci_program_bridges(pci_host_bridge*host);
extern int pci_of_map_irq(pci_dev*dev);
extern int pci_iommu_attach_device(pci_dev*dev);
void pci_of_associate_function(pci_dev *dev);
bool pci_of_skip_config_read(pci_bus *bus, uint8_t devfn);
/* Called by unpublish with pci_lock held. */
void pci_of_clear_function(pci_dev *dev);
extern void pci_publish_device(pci_dev*dev);
extern void pci_unpublish_device(pci_dev*dev);
extern int pci_ipcbus_device_add(pci_dev*dev);
extern void pci_ipcbus_device_remove(pci_dev*dev);
extern void pci_ipcbus_device_changed(pci_dev*dev);
extern void pci_bind_device(pci_dev*dev);
extern void pci_bind_all(pci_driver*driver);
extern int pci_quiesce_bound_device(pci_dev*dev);
extern void pci_release_bound_device(pci_dev*dev);
extern int pci_handoff_snapshot(pci_dev**out,size_t capacity,size_t*count);
#endif
