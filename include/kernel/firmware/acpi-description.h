/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_DESCRIPTION_H
#define KERNEL_FIRMWARE_ACPI_DESCRIPTION_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

struct device;
typedef struct acpi_description_builder acpi_description_builder;
typedef uint32_t acpi_object_token;
#define ACPI_OBJECT_TOKEN_NONE ((acpi_object_token)0)

typedef enum acpi_resource_view{
	ACPI_RESOURCE_VIEW_PHYSICAL,
	ACPI_RESOURCE_VIEW_GUEST,
}acpi_resource_view;

typedef struct acpi_description_context{
	acpi_resource_view view;
	uint64_t generation;
	uint16_t major;
	uint16_t minor;
	bool(*device_allowed)(const struct device*device,void*context);
	void*policy;
}acpi_description_context;

typedef enum acpi_object_kind{
	ACPI_OBJECT_CPU,
	ACPI_OBJECT_GIC,
	ACPI_OBJECT_TIMER,
	ACPI_OBJECT_UART,
	ACPI_OBJECT_PCI_ROOT,
	ACPI_OBJECT_PCI_WINDOW,
	ACPI_OBJECT_PCI_ROUTE,
	ACPI_OBJECT_FIRMWARE,
	ACPI_OBJECT_GIC_MSI,
	/* One GICv3 redistributor frame; the UID is its CPU's UID. */
	ACPI_OBJECT_GIC_REDIST,
	/* The PMU interrupt of one CPU; the UID is its CPU's UID. */
	ACPI_OBJECT_PMU,
	/* Identity of the machine for table headers. */
	ACPI_OBJECT_MACHINE,
	/* Encoded AML terms placed in \_SB; the builder owns a copy. */
	ACPI_OBJECT_AML,
	/* A whole table body after its header; the builder owns a copy. */
	ACPI_OBJECT_TABLE,
	/* A memory-mapped generic timer block; the UID is its index. */
	ACPI_OBJECT_TIMER_BLOCK,
	ACPI_OBJECT_KIND_COUNT,
}acpi_object_kind;

typedef enum acpi_gic_version{ACPI_GIC_V2=2,ACPI_GIC_V3=3,ACPI_GIC_V4=4}acpi_gic_version;
typedef enum acpi_psci_method{ACPI_PSCI_SMC,ACPI_PSCI_HVC}acpi_psci_method;
/* GENI ports are described in the DSDT by their own provider. */
typedef enum acpi_serial_type{ACPI_SERIAL_PL011,ACPI_SERIAL_SBSA,ACPI_SERIAL_GENI}acpi_serial_type;
typedef enum acpi_serial_width{ACPI_SERIAL_8BIT=8,ACPI_SERIAL_32BIT=32}acpi_serial_width;
typedef enum acpi_pci_window_type{ACPI_PCI_IO,ACPI_PCI_MEMORY,ACPI_PCI_PREFETCH}acpi_pci_window_type;
typedef enum acpi_timer_index{
	ACPI_TIMER_SECURE,
	ACPI_TIMER_NONSECURE,
	ACPI_TIMER_VIRTUAL,
	ACPI_TIMER_HYPERVISOR,
	ACPI_TIMER_INDEX_COUNT,
}acpi_timer_index;

typedef enum acpi_timer_flags{
	ACPI_TIMER_INTERRUPT_EDGE=1U<<0,
	ACPI_TIMER_INTERRUPT_LOW=1U<<1,
	ACPI_TIMER_ALWAYS_ON=1U<<2,
}acpi_timer_flags;

#define ACPI_TIMER_BLOCK_FRAMES 8

typedef struct acpi_timer_frame{
	uint8_t number;
	uint64_t base;
	/* UINT64_MAX when the frame has no EL0 view. */
	uint64_t el0_base;
	uint32_t gsi;
	uint32_t flags;
	uint32_t virtual_gsi;
	uint32_t virtual_flags;
	bool always_on;
}acpi_timer_frame;

typedef struct acpi_object_description{
	acpi_object_kind kind;
	uint32_t uid;
	/* One stable segment below _SB_; CPU/UART/PCI_ROOT introduce names. */
	char name[5];
	union{
		/* Lower efficiency classes are more efficient. */
		struct{uint64_t mpidr;bool enabled;uint8_t efficiency;}cpu;
		struct{
			acpi_gic_version version;
			uint64_t distributor;
			uint64_t distributor_size;
			uint64_t cpu_interface;
			uint64_t cpu_interface_size;
			uint64_t redistributor;
			uint64_t redistributor_size;
			/* Virtual GIC maintenance PPI, zero when absent. */
			uint32_t maintenance_gsi;
			bool maintenance_edge;
		}gic;
		struct{uint32_t gsi[ACPI_TIMER_INDEX_COUNT];uint32_t flags[ACPI_TIMER_INDEX_COUNT];}timer;
		struct{
			acpi_serial_type type;
			acpi_serial_width width;
			uint64_t base;
			uint64_t size;
			uint32_t gsi;
			uint32_t baud;
			uint32_t clock;
			bool console;
		}uart;
		/* described: a provider's AML holds the device; this root only feeds MCFG. */
		struct{uint64_t ecam;uint64_t size;uint16_t segment;uint8_t first_bus;uint8_t last_bus;bool coherent;bool described;}pci_root;
		struct{acpi_object_token parent;acpi_pci_window_type type;uint64_t bus;uint64_t cpu;uint64_t size;}pci_window;
		struct{acpi_object_token parent;uint8_t slot;uint8_t pin;uint32_t gsi;}pci_route;
		struct{acpi_psci_method psci;}firmware;
		struct{uint64_t base;uint64_t size;uint16_t first;uint16_t count;}gic_msi;
		struct{uint64_t base;}gic_redist;
		struct{uint32_t gsi;bool edge;}pmu;
		struct{
			char oem_id[6];
			char oem_table_id[8];
			uint32_t oem_revision;
			uint8_t pm_profile;
			/* Modern standby: S0 idle with FACS for the OS to read. */
			bool low_power_idle;
		}machine;
		struct{const void*data;size_t size;bool processors;}aml;
		struct{char signature[4];uint8_t revision;const void*data;size_t size;}table;
		struct{uint64_t control;uint8_t count;acpi_timer_frame frames[ACPI_TIMER_BLOCK_FRAMES];}timer_block;
	};
}acpi_object_description;

typedef struct driver_acpi_ops{
	/* Called with a lifecycle pin, no global device spinlock. No hardware
	 * initialization/side effects. Error discards the collection transaction. */
	int(*describe)(struct device*device,const acpi_description_context*context,acpi_description_builder*builder);
}driver_acpi_ops;

typedef enum acpi_description_source{
	ACPI_DESCRIPTION_DRIVER,
	ACPI_DESCRIPTION_PLATFORM,
}acpi_description_source;

typedef struct acpi_driver_description{
	acpi_description_source source;
	const char*driver_id;
	const driver_acpi_ops*ops;
	int(*collect)(const acpi_description_context*context,acpi_description_builder*builder);
}acpi_driver_description;

extern acpi_description_builder*acpi_description_create(const acpi_description_context*context);
extern void acpi_description_destroy(acpi_description_builder*builder);
extern int acpi_description_reserve(acpi_description_builder*builder,acpi_object_token*token);
extern int acpi_description_put(acpi_description_builder*builder,acpi_object_token token,const acpi_object_description*object);
extern int acpi_description_add(acpi_description_builder*builder,const acpi_object_description*object,acpi_object_token*token);
extern int acpi_description_find(acpi_description_builder*builder,acpi_object_kind kind,uint32_t uid,acpi_object_token*token);
extern int acpi_description_get(acpi_description_builder*builder,acpi_object_token token,acpi_object_description*object);
extern size_t acpi_description_count(acpi_description_builder*builder);
/* Resolves references and conflicts, then prevents further mutation. */
extern int acpi_description_seal(acpi_description_builder*builder);
extern int acpi_description_collect_drivers(acpi_description_builder*builder);
extern int acpi_description_context_get(acpi_description_builder*builder,acpi_description_context*context);
extern int acpi_description_collect_platform(acpi_description_builder*builder);

#endif
