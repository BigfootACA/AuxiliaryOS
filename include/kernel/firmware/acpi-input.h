/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_INPUT_H
#define KERNEL_FIRMWARE_ACPI_INPUT_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/core/initdata.h>
#include<kernel/firmware/acpi.h>

typedef struct acpi_table acpi_table;
typedef struct device device;
typedef struct acpi_device acpi_device;

struct __attribute__((packed)) acpi_gas{
	uint8_t address_space;
	uint8_t bit_width;
	uint8_t bit_offset;
	uint8_t access_size;
	uint64_t address;
};

struct acpi_timer_info{
	uint32_t gsiv[4];
	uint32_t flags[4];
};

struct acpi_serial_info{
	struct acpi_gas uart;
	uint8_t interface_type;
	uint8_t interrupt_type;
	uint32_t gsi;
	uint32_t uart_clock;
	uint32_t baud;
	uint32_t size;
	bool valid;
};

enum acpi_resource_kind{
	ACPI_INPUT_RESOURCE_MEMORY,
	ACPI_INPUT_RESOURCE_IO,
	ACPI_INPUT_RESOURCE_IRQ,
	ACPI_INPUT_RESOURCE_BUS,
};

struct acpi_input_resource{
	enum acpi_resource_kind kind;
	uint64_t base;
	uint64_t translation;
	uint64_t length;
	uint32_t irq;
	uint8_t flags;
};

#define ACPI_DEVICE_RESOURCE_MAX 32U
#define ACPI_DEVICE_DEPENDENCY_MAX 8U

enum acpi_property_type{
	ACPI_PROPERTY_INTEGER,
	ACPI_PROPERTY_STRING,
	ACPI_PROPERTY_ARRAY,
	ACPI_PROPERTY_REFERENCE,
	ACPI_PROPERTY_UNKNOWN,
};

struct acpi_device{
	const char*hid;
	const char*cid;
	const char*uid_string;
	const char*path;
	uint64_t uid;
	void*handle;
	struct acpi_device*parent;
	device*dev;
	void*data;
	unsigned resource_count;
	struct acpi_input_resource resource[ACPI_DEVICE_RESOURCE_MAX];
	const char*depends[ACPI_DEVICE_DEPENDENCY_MAX];
	unsigned dependency_count;
	bool present;
};

enum acpi_dispatch_phase{
	ACPI_PHASE_EARLY,
	ACPI_PHASE_CONSOLE,
	ACPI_PHASE_MEMORY,
	ACPI_PHASE_CPU,
	ACPI_PHASE_INTERRUPT,
	ACPI_PHASE_TIMER,
	ACPI_PHASE_DEVICE,
	ACPI_PHASE_COUNT,
	ACPI_PHASE_MAX = UINT32_MAX,
};

typedef int(*acpi_table_handler)(const acpi_table*table);
typedef int(*acpi_subtable_handler)(uint8_t type,const void*data,size_t length,void*context);

typedef int(*acpi_registered_subtable_handler)(
	const acpi_table*table,uint8_t type,const void*data,size_t length
);

struct acpi_table_registration{
	char signature[4];
	enum acpi_dispatch_phase phase;
	uint8_t minimum_revision;
	uint8_t maximum_revision;
	bool required;
	acpi_table_handler handle;
};

struct acpi_subtable_registration{
	char signature[4];
	uint8_t type;
	uint16_t minimum_length;
	bool required;
	acpi_registered_subtable_handler handle;
};

extern int acpi_input_initialize(uint64_t root);
extern bool acpi_input_ready(void);
extern int acpi_table_get(const char signature[4],uint16_t instance,acpi_table**table);
extern void acpi_table_put(acpi_table*table);
extern const acpi_header*acpi_table_header(const acpi_table*table);
extern const void*acpi_table_data(const acpi_table*table);
extern uint16_t acpi_table_instance(const acpi_table*table);
extern acpi_table_provenance acpi_table_source(const acpi_table*table);
extern int acpi_table_validate(const acpi_header*header,size_t capacity);
extern int acpi_subtable_walk(
	const acpi_table*table,size_t offset,size_t minimum,
	acpi_subtable_handler handler,void*context
);
extern int acpi_subtable_walk_bytes(
	const acpi_header*header,size_t capacity,size_t offset,size_t minimum,
	acpi_subtable_handler handler,void*context
);
extern int acpi_subtable_dispatch(const acpi_table*table,uint8_t type,const void*data,size_t length);
extern int acpi_table_dispatch(enum acpi_dispatch_phase phase);
extern int acpi_psci_config(bool*compliant,bool*use_hvc);
extern int acpi_timer_firmware(const struct acpi_timer_info**info);
extern int acpi_serial_console(const struct acpi_serial_info**info);
extern device*acpi_serial_device(void);
extern int acpi_pci_mcfg_get(
	unsigned index,uint64_t*base,uint16_t*segment,uint8_t*bus_start,uint8_t*bus_end
);
extern int acpi_pci_route_irq(acpi_device*root,uint32_t address,uint8_t pin,unsigned*irq);
extern int acpi_platform_create(void);
extern int acpi_platform_probe_cpus(void);
extern int acpi_namespace_scan(void);
extern bool acpi_namespace_ready(void);
extern int acpi_interpreter_initialize(void);
extern int acpi_interpreter_initialize_snapshot(acpi_snapshot*snapshot);
extern bool acpi_interpreter_ready(void);
extern int acpi_interpreter_evaluate_integer(const char*path,uint64_t*value);
extern int acpi_interpreter_evaluate_string(const char*path,char*value,size_t size);
extern int acpi_device_property_u32(acpi_device*dev,const char*name,uint32_t*value);
extern int acpi_device_property_u64(acpi_device*dev,const char*name,uint64_t*value);
extern int acpi_device_property_string(acpi_device*dev,const char*name,char*value,size_t size);
extern int acpi_device_property_type(acpi_device*dev,const char*name,enum acpi_property_type*type);
extern int acpi_device_property_u64_array(
	acpi_device*dev,const char*name,uint64_t*values,size_t capacity,size_t*count
);
extern int acpi_device_depends(acpi_device*dev,unsigned index,const char**path);
extern int acpi_device_resource_memory(acpi_device*dev,unsigned index,uint64_t*base,uint64_t*length);
extern int acpi_device_resource_io(acpi_device*dev,unsigned index,uint64_t*base,uint64_t*length);
extern int acpi_device_resource_irq(acpi_device*dev,unsigned index,unsigned*irq,uint8_t*flags);

#define REGISTER_ACPI_TABLE(_name,_registration) \
	INITDATA(_name,INITDATA_ACPI_TABLE,&(_registration))
#define REGISTER_ACPI_SUBTABLE(_name,_registration) \
	INITDATA(_name,INITDATA_ACPI_SUBTABLE,&(_registration))

#endif
