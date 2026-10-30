/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_CORE_FWNODE_H
#define KERNEL_CORE_FWNODE_H

#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/firmware/acpi-input.h>

enum fwnode_type{
	FWNODE_NONE,
	FWNODE_OF,
	FWNODE_ACPI,
};

struct fwnode{
	enum fwnode_type type;
	union{
		of_node*of;
		acpi_device*acpi;
	};
};

extern int device_fwnode(device*dev,struct fwnode*node);
extern bool fwnode_is_available(const struct fwnode*node);
extern int fwnode_property_read_u32(const struct fwnode*node,const char*name,uint32_t*value);
extern int fwnode_property_read_u64(const struct fwnode*node,const char*name,uint64_t*value);
extern int fwnode_property_read_string(const struct fwnode*node,const char*name,char*value,size_t size);
extern int fwnode_property_type(
	const struct fwnode*node,const char*name,enum acpi_property_type*type
);
extern int fwnode_property_read_u64_array(
	const struct fwnode*node,const char*name,uint64_t*values,size_t capacity,size_t*count
);
extern int fwnode_get_memory_resource(
	const struct fwnode*node,unsigned index,uint64_t*base,uint64_t*length
);
extern int fwnode_get_io_resource(
	const struct fwnode*node,unsigned index,uint64_t*base,uint64_t*length
);
extern int fwnode_get_irq(const struct fwnode*node,unsigned index,unsigned*irq,irq_type*type);

#endif
