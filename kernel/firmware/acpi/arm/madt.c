/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"generate-private.h"

#define ACPI_GICC_ENABLED 1U
#define ACPI_GICC_PERFORMANCE_EDGE (1U<<1)
#define ACPI_GICC_MAINTENANCE_EDGE (1U<<2)
#define ACPI_GICC_ONLINE_CAPABLE (1U<<3)
#define ACPI_MSI_OVERRIDE 1U

static uint64_t cpu_redistributor(const acpi_arm_generation*generation,uint32_t uid){
	for(unsigned i=0;i<generation->objects->count;i++){
		const acpi_object_description*object=&generation->objects->entries[i]->object;
		if(object->kind==ACPI_OBJECT_GIC_REDIST&&object->uid==uid)return object->gic_redist.base;
	}
	return 0;
}

static const acpi_object_description*cpu_pmu(const acpi_arm_generation*generation,uint32_t uid){
	for(unsigned i=0;i<generation->objects->count;i++){
		const acpi_object_description*object=&generation->objects->entries[i]->object;
		if(object->kind==ACPI_OBJECT_PMU&&object->uid==uid)return object;
	}
	return NULL;
}

int acpi_arm_add_madt(acpi_arm_generation*generation){
	const acpi_object_description*gic=generation->gic;
	size_t size=8+sizeof(acpi_arm_gicd)+generation->cpus*sizeof(acpi_arm_gicc)+generation->msi_frames*sizeof(acpi_arm_msi_frame);
	/* ACPI wants either every GICC to name its frame or GICR ranges. */
	bool per_cpu=gic->gic.version!=ACPI_GIC_V2;
	for(unsigned i=0;per_cpu&&i<generation->objects->count;i++){
		const acpi_object_description*object=&generation->objects->entries[i]->object;
		if(object->kind==ACPI_OBJECT_CPU&&!cpu_redistributor(generation,object->uid))per_cpu=false;
	}
	if(gic->gic.version!=ACPI_GIC_V2&&!per_cpu)size+=sizeof(acpi_arm_gicr);
	uint8_t*payload=zalloc(size);
	if(!payload)return ENOMEM;
	/* GICCs first, then the distributor and MSI frames, as firmware lays them out. */
	uint8_t*next=payload+8;
	for(unsigned i=0;i<generation->objects->count;i++){
		const acpi_object_description*object=&generation->objects->entries[i]->object;
		if(object->kind!=ACPI_OBJECT_CPU)continue;
		acpi_arm_gicc*cpu=(void*)next;
		cpu->type=ACPI_MADT_GICC;
		cpu->length=sizeof(*cpu);
		cpu->interface_number=object->uid;
		cpu->uid=object->uid;
		cpu->flags=object->cpu.enabled?ACPI_GICC_ENABLED:ACPI_GICC_ONLINE_CAPABLE;
		cpu->mpidr=object->cpu.mpidr;
		cpu->efficiency=object->cpu.efficiency;
		if(gic->gic.version==ACPI_GIC_V2)cpu->physical_base=gic->gic.cpu_interface;
		else if(per_cpu)cpu->gicr=cpu_redistributor(generation,object->uid);
		const acpi_object_description*pmu=cpu_pmu(generation,object->uid);
		if(pmu){
			cpu->performance_gsi=pmu->pmu.gsi;
			if(pmu->pmu.edge)cpu->flags|=ACPI_GICC_PERFORMANCE_EDGE;
		}
		cpu->maintenance_gsi=gic->gic.maintenance_gsi;
		if(gic->gic.maintenance_edge)cpu->flags|=ACPI_GICC_MAINTENANCE_EDGE;
		next+=sizeof(*cpu);
	}
	acpi_arm_gicd*dist=(void*)next;
	dist->type=ACPI_MADT_GICD;
	dist->length=sizeof(*dist);
	dist->base=gic->gic.distributor;
	dist->version=gic->gic.version;
	next=(uint8_t*)(dist+1);
	for(unsigned i=0;i<generation->objects->count;i++){
		const acpi_object_description*object=&generation->objects->entries[i]->object;
		if(object->kind!=ACPI_OBJECT_GIC_MSI)continue;
		acpi_arm_msi_frame*frame=(void*)next;
		frame->type=ACPI_MADT_MSI_FRAME;
		frame->length=sizeof(*frame);
		frame->id=object->uid;
		frame->base=object->gic_msi.base;
		frame->flags=ACPI_MSI_OVERRIDE;
		frame->first=object->gic_msi.first;
		frame->count=object->gic_msi.count;
		next+=sizeof(*frame);
	}
	int error=0;
	if(gic->gic.version!=ACPI_GIC_V2&&!per_cpu){
		acpi_arm_gicr*rdist=(void*)next;
		if(gic->gic.redistributor_size>UINT32_MAX){
			error=EOVERFLOW;
			goto done;
		}
		rdist->type=ACPI_MADT_GICR;
		rdist->length=sizeof(*rdist);
		rdist->base=gic->gic.redistributor;
		rdist->size=gic->gic.redistributor_size;
	}
	acpi_table_token token;
	error=acpi_set_add_table(generation->tables,"APIC",5,payload,size,&token);
done:
	free(payload);
	return error;
}
