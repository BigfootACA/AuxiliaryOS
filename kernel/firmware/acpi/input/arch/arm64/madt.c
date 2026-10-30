/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../private.h"
#include"private.h"

struct __attribute__((packed)) madt_gicc{
	uint8_t type;
	uint8_t length;
	uint16_t reserved;
	uint32_t cpu_interface_number;
	uint32_t uid;
	uint32_t flags;
	uint32_t parking_version;
	uint32_t performance_interrupt;
	uint64_t parked_address;
	uint64_t base_address;
	uint64_t gicv_base_address;
	uint64_t gich_base_address;
	uint32_t vgic_interrupt;
	uint64_t gicr_base_address;
	uint64_t mpidr;
};

struct __attribute__((packed)) madt_gicd{
	uint8_t type;
	uint8_t length;
	uint16_t reserved;
	uint32_t gic_id;
	uint64_t base_address;
	uint32_t global_irq_base;
	uint8_t version;
	uint8_t reserved2[3];
};

struct __attribute__((packed)) madt_gicr{
	uint8_t type;
	uint8_t length;
	uint8_t flags;
	uint8_t reserved;
	uint64_t base_address;
	uint32_t length_bytes;
};

struct __attribute__((packed)) madt_its{
	uint8_t type;
	uint8_t length;
	uint8_t flags;
	uint8_t reserved;
	uint32_t id;
	uint64_t base_address;
	uint32_t reserved2;
};

static struct acpi_arm64_madt madt_info;

static int madt_gicc(const acpi_table*table,uint8_t type,const void*data,size_t length){
	(void)table;
	(void)type;
	if(length<sizeof(struct madt_gicc)||madt_info.cpu_count==ACPI_MADT_MAX_GICC)return EINVAL;
	const struct madt_gicc*gicc=data;
	uint64_t mpidr=gicc->mpidr&UINT64_C(0x000000ff00ffffff);
	if(!mpidr)mpidr=gicc->mpidr;
	for(unsigned i=0;i<madt_info.cpu_count;i++){
		if(madt_info.cpu[i].uid==gicc->uid||madt_info.cpu[i].mpidr==mpidr)return EEXIST;
	}
	madt_info.cpu[madt_info.cpu_count++]=(struct acpi_madt_cpu){
		.uid=gicc->uid,
		.flags=gicc->flags,
		.mpidr=mpidr,
		.gicr=gicc->gicr_base_address,
	};
	return 0;
}

static int madt_gicd(const acpi_table*table,uint8_t type,const void*data,size_t length){
	(void)table;
	(void)type;
	if(length<sizeof(struct madt_gicd)||madt_info.has_distributor)return EINVAL;
	const struct madt_gicd*gicd=data;
	/* GICv3 firmware commonly reports a zero global interrupt base. */
	if(!gicd->base_address)return EINVAL;
	if(gicd->version!=3&&gicd->version!=4)return ENOTSUP;
	madt_info.has_distributor=true;
	madt_info.distributor=gicd->base_address;
	madt_info.distributor_length=0x10000;
	madt_info.distributor_irq_base=gicd->global_irq_base;
	madt_info.distributor_version=gicd->version;
	return 0;
}

static int madt_gicr(const acpi_table*table,uint8_t type,const void*data,size_t length){
	(void)table;
	(void)type;
	if(length<sizeof(struct madt_gicr)||madt_info.redistributor_count==ACPI_MADT_MAX_GICR)
		return EINVAL;
	const struct madt_gicr*gicr=data;
	if(!gicr->base_address||gicr->length_bytes<0x20000)return EINVAL;
	madt_info.redistributor[madt_info.redistributor_count++]=(struct acpi_madt_range){
		.base=gicr->base_address,
		.length=gicr->length_bytes,
		.flags=gicr->flags,
	};
	return 0;
}

static int madt_its(const acpi_table*table,uint8_t type,const void*data,size_t length){
	(void)table;
	(void)type;
	if(length<sizeof(struct madt_its)||madt_info.its_count==ACPI_MADT_MAX_ITS)return EINVAL;
	const struct madt_its*its=data;
	if(!its->base_address)return EINVAL;
	for(unsigned i=0;i<madt_info.its_count;i++)if(madt_info.its[i].id==its->id)return EEXIST;
	madt_info.its[madt_info.its_count++]=(struct acpi_madt_its){
		.id=its->id,
		.base=its->base_address,
		.length=0x20000,
		.flags=its->flags,
	};
	return 0;
}

#define GICC_REGISTRATION(_name,_type,_size) \
	static const struct acpi_subtable_registration _name={ \
		.signature={'A','P','I','C'},.type=_type,.minimum_length=_size,.required=true,.handle=madt_gicc, \
	}; \
	REGISTER_ACPI_SUBTABLE(_name,_name)

GICC_REGISTRATION(gicc,0x0b,sizeof(struct madt_gicc));

static const struct acpi_subtable_registration gicd_registration={
	.signature={'A','P','I','C'},.type=0x0c,.minimum_length=sizeof(struct madt_gicd),
	.required=true,.handle=madt_gicd,
};
REGISTER_ACPI_SUBTABLE(gicd,gicd_registration);

static const struct acpi_subtable_registration gicr_registration={
	.signature={'A','P','I','C'},.type=0x0e,.minimum_length=sizeof(struct madt_gicr),
	.required=false,.handle=madt_gicr,
};
REGISTER_ACPI_SUBTABLE(gicr,gicr_registration);

static const struct acpi_subtable_registration its_registration={
	.signature={'A','P','I','C'},.type=0x0f,.minimum_length=sizeof(struct madt_its),
	.required=false,.handle=madt_its,
};
REGISTER_ACPI_SUBTABLE(its,its_registration);

const struct acpi_arm64_madt*acpi_arm64_madt_info(void){
	return &madt_info;
}
