/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_DESCRIPTION_H
#define KERNEL_FIRMWARE_ACPI_DESCRIPTION_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

struct device;
struct acpi_object_description;
struct acpi_dt_context;
struct acpi_dt_console;
struct acpi_dt_services;
struct aml_bytes;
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
	/* Accepts the console among several serial candidates. Candidates are
	 * offered in ascending UID order and the first accepted one becomes
	 * the SPCR console; without a policy the lowest UID is used. */
	bool(*select_console)(const struct acpi_object_description*candidate,void*context);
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
			/* Some platforms wire the PL011 as a rising-edge SPI. */
			bool edge;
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

/* AML ordering is ABI: callbacks refer to namespaces published by prior phases. */
typedef enum driver_acpi_phase{
	ACPI_DT_PEP=2, /* Power dependencies precede consumers. */
	ACPI_DT_SCM, /* Secure firmware precedes remote processors. */
	ACPI_DT_TIMER, /* Architected timer ownership. */
	ACPI_DT_PSCI, /* Firmware power interface ownership. */
	ACPI_DT_SMMU, /* IOMMU names precede DMA consumers. */
	ACPI_DT_GPIO, /* GPIO paths precede GPIO consumers. */
	ACPI_DT_REGULATOR, /* Collect rails before consumer finalization. */
	ACPI_DT_PCIE, /* Root bridges precede their final resource assembly. */
	ACPI_DT_UFS, /* Storage namespace order. */
	ACPI_DT_SPMI, /* PMIC paths precede PMIC consumers. */
	ACPI_DT_ADC, /* ADC depends on SPMI/PMIC paths. */
	ACPI_DT_FAN, /* Cooling paths precede thermal zones. */
	ACPI_DT_TSENS, /* Thermal-zone finalization follows cooling publication. */
	ACPI_DT_SDHC, /* Removable-storage namespace order. */
	ACPI_DT_USB, /* USB resources precede debug-table assembly. */
	ACPI_DT_UART, /* Serial paths precede Bluetooth. */
	ACPI_DT_BLUETOOTH, /* Uses UART and GPIO paths. */
	ACPI_DT_LID, /* Uses GPIO paths. */
	ACPI_DT_ADSP, /* Audio processor precedes FastRPC finalization. */
	ACPI_DT_CDSP, /* Compute processor follows audio processor. */
	ACPI_DT_IPCC, /* Mailbox paths precede IPC consumers. */
	ACPI_DT_MPROC, /* IPC namespaces precede FastRPC. */
	ACPI_DT_FASTRPC, /* Uses processor and SMMU paths. */
	ACPI_DT_LLCC, /* System-cache namespace order. */
	ACPI_DT_RNG, /* Random-generator namespace order. */
	ACPI_DT_BAM, /* DMA paths precede serial buses. */
	ACPI_DT_GPI, /* Serial-engine DMA paths precede serial buses. */
	ACPI_DT_QCE, /* Crypto namespace order. */
	ACPI_DT_I2C, /* I2C paths precede client finalization. */
	ACPI_DT_SPI, /* SPI paths precede client finalization. */
	ACPI_DT_NANOSIC, /* Keyboard client uses I2C and supply paths. */
	ACPI_DT_NOVATEK, /* Touch client uses SPI and supply paths. */
	ACPI_DT_GOODIX_BERLIN, /* Touch client uses SPI paths. */
	ACPI_DT_FOCALTECH, /* Touch clients use I2C and GPIO paths. */
	ACPI_DT_GAMEPAD, /* Uses UART and GPIO paths. */
	ACPI_DT_FS19XX, /* Amplifier clients use I2C paths. */
	ACPI_DT_AW882XX,
	ACPI_DT_AW8693X, /* Haptic clients use I2C and GPIO paths. */
	ACPI_DT_CAMSS, /* Aggregate camera banks after serial buses. */
	ACPI_DT_FINGERPRINT, /* Fingerprint uses GPIO and supply paths. */
	ACPI_DT_SC96231, /* Charger client uses I2C and GPIO paths. */
	ACPI_DT_KTZ8866, /* Backlight clients use I2C paths. */
	ACPI_DT_AW99706,
	ACPI_DT_PMIC_GLINK, /* PMIC clients use completed serial-bus paths. */
	ACPI_DT_MDSS, /* Display consumes IOMMU and power paths. */
	ACPI_DT_GPU, /* Combined graphics ownership follows display. */
	ACPI_DT_SCMI_MAILBOX, /* Mailbox paths precede SCMI finalization. */
	ACPI_DT_SCMI_SHMEM, /* Shared-memory paths precede SCMI finalization. */
	ACPI_DT_CLOCK, /* Clock initialization reads the complete namespace. */
	ACPI_DT_PINCTRL, /* Pin initialization follows clock initialization. */
}driver_acpi_phase;

typedef struct driver_acpi_ops{
	/* Called with a lifecycle pin, no global device spinlock. No hardware
	 * initialization/side effects. Error discards the collection transaction. */
	int(*describe)(struct device*device,const acpi_description_context*context,acpi_description_builder*builder);
	/* DT descriptions run without a device or probe, in stable namespace order. */
	driver_acpi_phase dt_order;
	int(*dt_console)(const void*fdt,struct acpi_dt_console*console);
	void(*dt_prepare)(struct aml_bytes*scope,struct acpi_dt_context*context);
	bool(*dt_bus_name)(struct aml_bytes*scope,const void*fdt,int node);
	void(*dt_services)(struct acpi_dt_services*services);
	int(*dt_objects)(struct acpi_dt_context*context,acpi_description_builder*builder,acpi_object_kind kind);
	void(*dt_begin)(struct aml_bytes*scope,struct acpi_dt_context*context);
	void(*dt_describe)(struct aml_bytes*scope,struct acpi_dt_context*context,int node,size_t index);
	void(*dt_end)(struct aml_bytes*scope,struct acpi_dt_context*context,size_t count);
	const struct driver_acpi_ops*dt_next;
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
	/* Platform providers collect in ascending order, so the collected
	 * objects do not depend on the registration order of the providers. */
	int order;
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
