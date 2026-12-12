/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-style PCI core interfaces
 *
 */

#ifndef _KERNEL_PCI_H
#define _KERNEL_PCI_H
#ifdef __cplusplus
extern "C"{
#endif
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/sysfs.h>
#ifdef CONFIG_MODULES
#include<kernel/core/module.h>
#endif

typedef struct pci_host_bridge pci_host_bridge;
typedef struct pci_domain pci_domain;
typedef struct pci_bus pci_bus;
typedef struct pci_dev pci_dev;
typedef struct pci_driver pci_driver;
#ifdef CONFIG_MODULES
extern int pci_modalias_snapshot(char*buffer,size_t stride,size_t capacity,size_t*count);
#endif
struct device;
struct pci_resource;
union of_node;

#define PCI_ANY_ID                 0xffff
#define PCI_NUM_BARS               6
#define PCI_ROM_RESOURCE           6
#define PCI_NUM_RESOURCES          7
#define PCI_MAX_WINDOWS            8
#define PCI_CFG_SPACE_SIZE         256
#define PCI_CFG_SPACE_EXP_SIZE     4096
#define PCI_NUMA_PATH_MAX          256U

#define PCI_DEVFN(slot,func)       ((((slot)&0x1f)<<3)|((func)&0x07))
#define PCI_SLOT(devfn)            (((devfn)>>3)&0x1f)
#define PCI_FUNC(devfn)            ((devfn)&0x07)

#define PCI_VENDOR_ID              0x00
#define PCI_DEVICE_ID              0x02
#define PCI_COMMAND                0x04
#define PCI_STATUS                 0x06
#define PCI_CLASS_REVISION         0x08
#define PCI_HEADER_TYPE            0x0e
#define PCI_BASE_ADDRESS_0         0x10
#define PCI_PRIMARY_BUS            0x18
#define PCI_CAPABILITY_LIST        0x34
#define PCI_INTERRUPT_LINE         0x3c
#define PCI_INTERRUPT_PIN          0x3d

#define PCI_COMMAND_IO             0x0001
#define PCI_COMMAND_MEMORY         0x0002
#define PCI_COMMAND_MASTER         0x0004
#define PCI_COMMAND_INTX_DISABLE   0x0400
#define PCI_STATUS_CAP_LIST        0x0010
#define PCI_BRIDGE_CONTROL         0x3e
#define PCI_BRIDGE_CTL_BUS_RESET   0x0040
#define PCI_HEADER_TYPE_MASK       0x7f
#define PCI_HEADER_TYPE_MULTI      0x80
#define PCI_HEADER_TYPE_NORMAL     0x00
#define PCI_HEADER_TYPE_BRIDGE     0x01

#define PCI_CLASS_BRIDGE_PCI       0x0604
#define PCI_CAP_ID_MSI             0x05
#define PCI_CAP_ID_EXP             0x10
#define PCI_CAP_ID_MSIX            0x11

#define PCI_EXP_DEVSTA             0x0a
#define PCI_EXP_DEVSTA_TRPND        0x0020

#define PCI_EXP_FLAGS               0x02
#define PCI_EXP_FLAGS_TYPE          0x00f0
#define PCI_EXP_TYPE_ROOT_PORT      0x4
#define PCI_EXP_TYPE_DOWNSTREAM     0x6
#define PCI_EXP_LNKCAP              0x0c
#define PCI_EXP_LNKCAP_DLLLARC       0x00100000U
#define PCI_EXP_LNKSTA              0x12
#define PCI_EXP_LNKSTA_DLLLA         0x2000
#define PCI_EXP_RTCTL               0x1c
#define PCI_EXP_RTCTL_RRS_SVE        0x0010
#define PCI_EXP_RTCAP               0x1e
#define PCI_EXP_RTCAP_RRS_SV         0x0001

#define PCI_RESOURCE_IO            (1U<<0)
#define PCI_RESOURCE_MEM           (1U<<1)
#define PCI_RESOURCE_PREFETCH      (1U<<2)
#define PCI_RESOURCE_MEM64         (1U<<3)
#define PCI_RESOURCE_ROM           (1U<<4)

#define PCI_IRQ_LEGACY             (1U<<0)
#define PCI_IRQ_MSI                (1U<<1)
#define PCI_IRQ_MSIX               (1U<<2)

typedef int(*pci_cfg_read)(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t*value
);
typedef int(*pci_cfg_write)(
	pci_host_bridge*host,uint8_t bus,uint8_t devfn,
	unsigned where,unsigned size,uint32_t value
);

struct pci_ops{
	pci_cfg_read read;
	pci_cfg_write write;
	int(*map_resource)(pci_host_bridge*host,struct pci_resource*resource);
	int(*map_irq)(pci_dev*dev);
};

struct pci_resource{
	uint64_t bus_addr;
	uint64_t cpu_addr;
	uint64_t size;
	uint32_t flags;
	void*virt;
	bool assigned;
};

struct pci_window{
	uint64_t bus_start;
	uint64_t cpu_start;
	uint64_t size;
	uint64_t next;
	uint32_t flags;
};

struct pci_device_id{
	uint16_t vendor;
	uint16_t device;
	uint16_t subvendor;
	uint16_t subdevice;
	uint32_t class;
	uint32_t class_mask;
	uintptr_t driver_data;
};

struct pci_driver{
#ifdef CONFIG_MODULES
	module*module;
#endif
	const char*name;
	const struct pci_device_id*id_table;
	int(*probe)(pci_dev*dev,const struct pci_device_id*id);
	/* Stop DMA and make remove infallible. A failed quiesce keeps the
	 * endpoint, driver binding and DMA/IOMMU ownership intact. */
	int(*quiesce)(pci_dev*dev);
	void(*remove)(pci_dev*dev);
	/* Independent reversible/irreversible whole-machine handoff methods. */
	const struct pci_handoff_ops*handoff;
	pci_driver*next;
};

typedef struct pci_handoff_ops{
	int(*prepare)(pci_dev*dev,void**prepared);
	int(*drain)(pci_dev*dev,void*prepared);
	void(*rollback)(pci_dev*dev,void*prepared);
	void(*release)(pci_dev*dev,void*prepared);
	int(*stop)(pci_dev*dev,void*prepared);
}pci_handoff_ops;

enum pci_function_of_state {
	PCI_FUNCTION_OF_ABSENT,
	PCI_FUNCTION_OF_AVAILABLE,
	PCI_FUNCTION_OF_UNAVAILABLE,
	PCI_FUNCTION_OF_INVALID,
};

struct pci_dev{
	pci_bus*bus;
	/* Synthetic endpoint device used for all DMA and IOMMU operations. */
	struct device*dev;
	/* Function identity is separate from the DMA device's host OF context. */
	void *function_of_fdt;
	int function_of_node;
	enum pci_function_of_state function_of_state;
	int function_of_error;
	pci_dev*next;
	pci_dev*global_next;
	const struct pci_device_id*id;
	pci_driver*driver;
	struct pci_resource resource[PCI_NUM_RESOURCES];
	uint16_t vendor;
	uint16_t device;
	uint16_t subsystem_vendor;
	uint16_t subsystem_device;
	uint32_t class;
	/* Canonical NUMA locality inherited from the function or root bridge. */
	int numa_nid;
	sysfs_attribute numa_attribute;
	char numa_path[PCI_NUMA_PATH_MAX];
	bool numa_sysfs;
	uint8_t revision;
	uint8_t devfn;
	uint8_t header_type;
	uint16_t pcie_cap;
	uint16_t cfg_size;
	int irq;
	int legacy_irq;
	unsigned irq_mode;
	unsigned msi_irq;
	unsigned*msi_irqs;
	unsigned msi_vectors;
	unsigned int msi_cap;
	bool msi_checked;
	bool msi_pending;
	void*msi_controller;
	void*driver_data;
	void*ipcbus;
	char name[20];
	bool removed;
	bool cleanup_iommu_attached;
};

struct pci_domain{
	uint16_t number;
	pci_host_bridge*host;
	pci_bus*buses;
	pci_domain*next;
};

struct pci_bus{
	pci_domain*domain;
	pci_bus*parent;
	pci_bus*next;
	pci_bus*retired_next;
	pci_dev*self;
	pci_dev*devices;
	/* Root buses retain a host-free domain after hot removal because the
	 * current enumeration API exposes uncounted pci_dev pointers. */
	pci_domain retired_domain;
	uint8_t number;
	uint8_t primary;
	uint8_t subordinate;
};

struct pci_host_bridge{
	struct device*dev;
	struct pci_ops ops;
	void*sysdata;
	pci_domain domain;
	pci_bus*root_bus;
	struct pci_window windows[PCI_MAX_WINDOWS];
	unsigned window_count;
	unsigned device_count;
	uint8_t bus_start;
	uint8_t bus_end;
	uint8_t next_bus;
	uint16_t cfg_size;
	bool preserve_config;
	/* Physical standard ECAM base for bus_start, or 0 when configuration
	 * space is reached some other way. */
	uint64_t ecam;
	/* Host performed a conventional reset before the next scan attempt. */
	bool scan_after_reset;
	/* Initial devices must not bind before host setup completes. */
	bool registering;
	bool endpoint_scan_done;
	bool endpoint_scan_active;
	unsigned int scan_users;
	uint8_t bus_used[32];
	void*of_fdt;
	int of_node;
};

struct pci_msi_ops{
	int(*alloc)(
		void*data,uint32_t devid,unsigned*irq,
		uint64_t*address,uint32_t*message
	);
	int(*alloc_event)(
		void*data,uint32_t devid,uint32_t event,unsigned*irq,
		uint64_t*address,uint32_t*message
	);
	void(*free)(void*data,unsigned irq);
	/* A retained error owns valid outputs and must use free_checked(). */
	int (*alloc_checked)(void *data, uint32_t devid, unsigned int *irq,
			     uint64_t *address, uint32_t *message, bool *retained);
	int (*alloc_aligned_checked)(void *data, uint32_t devid, unsigned int alignment,
				     unsigned int *irq, uint64_t *address,
				     uint32_t *message, bool *retained);
	int (*free_checked)(void *data, unsigned int irq);
};

/* A registered root bridge as its driver configured the controller. */
typedef struct pci_root_description{
	uint16_t segment;
	uint8_t bus_start;
	uint8_t bus_end;
	uint64_t ecam;
	struct pci_window windows[PCI_MAX_WINDOWS];
	unsigned window_count;
	const void*of_fdt;
	int of_node;
}pci_root_description;

extern int pci_register_host_bridge(pci_host_bridge*host);
extern int pci_unregister_host_bridge(pci_host_bridge*host);
/* Up to @capacity registered root bridges; ENOSPC if more exist. */
extern int pci_describe_roots(pci_root_description*roots,size_t capacity,size_t*count);
extern int pci_register_driver(pci_driver*driver);
extern int pci_try_unregister_driver(pci_driver*driver);
extern void pci_unregister_driver(pci_driver*driver);
extern void pci_retry_deferred_devices(void);
extern const struct pci_device_id*pci_match_id(
	const struct pci_device_id*ids,const pci_dev*dev
);
extern pci_dev*pci_get_device(uint16_t vendor,uint16_t device,pci_dev*from);

extern int pci_bus_read_config(
	pci_bus*bus,uint8_t devfn,unsigned where,unsigned size,uint32_t*value
);
extern int pci_bus_write_config(
	pci_bus*bus,uint8_t devfn,unsigned where,unsigned size,uint32_t value
);
extern int pci_read_config_byte(pci_dev*dev,unsigned where,uint8_t*value);
extern int pci_read_config_word(pci_dev*dev,unsigned where,uint16_t*value);
extern int pci_read_config_dword(pci_dev*dev,unsigned where,uint32_t*value);
extern int pci_write_config_byte(pci_dev*dev,unsigned where,uint8_t value);
extern int pci_write_config_word(pci_dev*dev,unsigned where,uint16_t value);
extern int pci_write_config_dword(pci_dev*dev,unsigned where,uint32_t value);
/* Handoff stop only: resets the endpoints below bridge and gives them back
 * this host's BARs with memory decoding on and bus mastering off. */
extern int pci_handoff_reset_bus(pci_dev*bridge);
extern int pci_find_capability(pci_dev*dev,uint8_t capability);
extern int pci_find_next_capability(
	pci_dev*dev,uint8_t capability,unsigned start
);
extern int pci_find_ext_capability(pci_dev*dev,uint16_t capability);

extern int pci_enable_device(pci_dev*dev);
int pci_disable_device_checked(pci_dev *dev);
int pci_set_master_checked(pci_dev *dev);
int pci_clear_master_checked(pci_dev *dev);
extern void pci_disable_device(pci_dev*dev);
extern void pci_set_master(pci_dev*dev);
extern void pci_clear_master(pci_dev*dev);
extern void*pci_iomap(pci_dev*dev,unsigned bar);
extern uint64_t pci_resource_start(const pci_dev*dev,unsigned bar);
extern uint64_t pci_resource_len(const pci_dev*dev,unsigned bar);
extern int pci_user_config_read(
	pci_dev*dev,size_t off,void*buffer,size_t count,size_t*done
);
extern int pci_user_config_write(
	pci_dev*dev,size_t off,const void*buffer,size_t count,size_t*done
);
extern void pci_set_drvdata(pci_dev*dev,void*data);
extern void*pci_get_drvdata(const pci_dev*dev);
/* Borrowed metadata; external readers retain a device_snapshot through use. */
extern int pci_of_function_node(pci_dev *dev, union of_node *out, bool *available);
extern struct device*pci_dma_device(const pci_dev*dev);

extern int pci_msi_controller_register(
	void*fdt,int node,const struct pci_msi_ops*ops,void*data
);
extern int pci_msi_controller_register_acpi(
	const struct pci_msi_ops*ops,void*data
);
extern int pci_msi_controller_unregister(void*fdt,int node);
extern int pci_msi_host_register(pci_host_bridge*host,const struct pci_msi_ops*ops,void*data);
extern int pci_msi_controller_alloc(
	void*fdt,int node,uint32_t devid,uint32_t event,unsigned*irq,
	uint64_t*address,uint32_t*message
);
extern void pci_msi_controller_free(void*fdt,int node,unsigned irq);
extern int pci_alloc_irq_vectors(pci_dev*dev,unsigned min,unsigned max,unsigned flags);
/* Returns a non-negative IRQ number, or a negative errno on failure. */
/* Single MSI: zero success, positive errno; pending leases need checked free. */
extern int pci_alloc_msi_checked(pci_dev *dev);
/* One vector with power-of-two message-data alignment, not a vector block. */
extern int pci_alloc_msi_aligned_checked(pci_dev *dev, unsigned int alignment);
extern int pci_free_irq_vectors_checked(pci_dev *dev);
extern int pci_irq_vector(pci_dev*dev,unsigned vector);
extern void pci_free_irq_vectors(pci_dev*dev);

#ifdef MODULE
#define REGISTER_PCI_DRIVER(_driver) \
	static int pci_module_init(void){ \
		_driver.module=THIS_MODULE; \
		return pci_register_driver(&_driver); \
	} \
	static int pci_module_exit(void){return pci_try_unregister_driver(&_driver);} \
	module_init(pci_module_init); \
	module_exit(pci_module_exit); \
	MODULE_LICENSE("LGPL")
#else
#define REGISTER_PCI_DRIVER(_driver) \
	static void pci_register_##_driver(void){ \
		pci_register_driver(&_driver); \
	} \
	KERNEL_CONSTRUCTOR(pci_register_##_driver)
#endif

#ifdef __cplusplus
}
#endif
#endif
