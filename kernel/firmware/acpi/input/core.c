/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"private.h"
#include<kernel/core/spinlock.h>
#include<kernel/firmware/acpi-boot.h>

struct acpi_table{
	unsigned refs;
	acpi_snapshot*snapshot;
	const acpi_node*node;
	uint16_t instance;
};

static acpi_snapshot*input_snapshot;
static spinlock input_lock=spinlock_initiator;

int acpi_input_initialize(uint64_t root){
	if(!root)return EINVAL;
	spinlock_lock(&input_lock);
	if(input_snapshot){
		spinlock_unlock(&input_lock);
		return EEXIST;
	}
	spinlock_unlock(&input_lock);
	acpi_snapshot*snapshot=acpi_snapshot_get(NULL);
	if(snapshot&&acpi_snapshot_provenance(snapshot)==ACPI_TABLE_INCOMING){
		spinlock_lock(&input_lock);
		if(!input_snapshot)input_snapshot=acpi_snapshot_ref(snapshot);
		spinlock_unlock(&input_lock);
		acpi_snapshot_unref(snapshot);
		return 0;
	}
	if(snapshot)acpi_snapshot_unref(snapshot);
	int error=acpi_capture_boot_root(root);
	if(error)return error;
	snapshot=acpi_snapshot_get(NULL);
	if(!snapshot||acpi_snapshot_provenance(snapshot)!=ACPI_TABLE_INCOMING){
		if(snapshot)acpi_snapshot_unref(snapshot);
		return EINVAL;
	}
	spinlock_lock(&input_lock);
	if(!input_snapshot)input_snapshot=acpi_snapshot_ref(snapshot);
	spinlock_unlock(&input_lock);
	acpi_snapshot_unref(snapshot);
	return 0;
}

bool acpi_input_ready(void){
	return __atomic_load_n(&input_snapshot,__ATOMIC_ACQUIRE)!=NULL;
}

int acpi_table_get(const char signature[4],uint16_t instance,acpi_table**table){
	if(!signature||!table||!instance)return EINVAL;
	*table=NULL;
	spinlock_lock(&input_lock);
	acpi_snapshot*snapshot=acpi_snapshot_ref(input_snapshot);
	spinlock_unlock(&input_lock);
	if(!snapshot)return ENOENT;
	uint16_t seen=0;
	for(unsigned i=0;i<snapshot->graph.count;i++){
		const acpi_node*node=snapshot->graph.nodes+i;
		if(node->kind!=ACPI_NODE_TABLE||memcmp(node->signature,signature,4))continue;
		if(++seen!=instance)continue;
		acpi_table*view=zalloc(sizeof(*view));
		if(!view){
			acpi_snapshot_unref(snapshot);
			return ENOMEM;
		}
		view->refs=1;
		view->snapshot=snapshot;
		view->node=node;
		view->instance=instance;
		*table=view;
		return 0;
	}
	acpi_snapshot_unref(snapshot);
	return ENOENT;
}

void acpi_table_put(acpi_table*table){
	if(table&&!__atomic_sub_fetch(&table->refs,1,__ATOMIC_ACQ_REL)){
		acpi_snapshot_unref(table->snapshot);
		free(table);
	}
}

const acpi_header*acpi_table_header(const acpi_table*table){
	return table?(const acpi_header*)acpi_node_bytes(table->snapshot,table->node):NULL;
}

const void*acpi_table_data(const acpi_table*table){
	return acpi_table_header(table);
}

uint16_t acpi_table_instance(const acpi_table*table){
	return table?table->instance:0;
}

acpi_table_provenance acpi_table_source(const acpi_table*table){
	return table?table->snapshot->provenance:ACPI_TABLE_GENERATED;
}

int acpi_table_validate(const acpi_header*header,size_t capacity){
	if(!header||capacity<sizeof(*header))return EINVAL;
	if(header->length<sizeof(*header)||header->length>capacity||header->length>ACPI_SOURCE_LIMIT)return EINVAL;
	return acpi_checksum(header,header->length)?EINVAL:0;
}

int acpi_subtable_walk_bytes(
	const acpi_header*header,size_t capacity,size_t offset,size_t minimum,
	acpi_subtable_handler handler,void*context
){
	if(!header||capacity<sizeof(*header)||header->length<sizeof(*header)||
		header->length>capacity||minimum<2||offset<sizeof(*header)||
		offset>header->length)return EINVAL;
	const uint8_t*bytes=(const uint8_t*)header;
	size_t position=offset;
	while(position<header->length){
		if(header->length-position<minimum)return EINVAL;
		const uint8_t*entry=bytes+position;
		size_t length=entry[1];
		if(length<minimum||length>header->length-position)return EINVAL;
		int error=handler?handler(entry[0],entry,length,context):0;
		if(error)return error;
		position+=length;
	}
	return 0;
}

int acpi_subtable_walk(
	const acpi_table*table,size_t offset,size_t minimum,
	acpi_subtable_handler handler,void*context
){
	const acpi_header*header=acpi_table_header(table);
	return header?acpi_subtable_walk_bytes(
		header,header->length,offset,minimum,handler,context
	):EINVAL;
}

int acpi_table_dispatch(enum acpi_dispatch_phase phase){
	if(!acpi_input_ready())return ENOENT;
	int result=0;
	FOREACH_INITDATA(INITDATA_ACPI_TABLE,i){
		const struct acpi_table_registration*registration=i.data->value;
		if(!registration||!registration->handle||registration->phase!=phase)continue;
		unsigned found=0;
		for(uint16_t instance=1;instance;instance++){
			acpi_table*table=NULL;
			int error=acpi_table_get(registration->signature,instance,&table);
			if(error==ENOENT)break;
			if(error){
				if(registration->required&&!result)result=error;
				log_warn("ACPI %c%c%c%c instance %u is unavailable: %s",
					registration->signature[0],registration->signature[1],
					registration->signature[2],registration->signature[3],
					instance,strerror(error));
				break;
			}
			found++;
			const acpi_header*header=acpi_table_header(table);
			if(header->revision<registration->minimum_revision||
				(registration->maximum_revision&&header->revision>registration->maximum_revision))
				error=ENOTSUP;
			else error=registration->handle(table);
			acpi_table_put(table);
			if(error){
				if(registration->required&&!result)result=error;
				log_warn("ACPI %c%c%c%c instance %u handling failed: %s",
					registration->signature[0],registration->signature[1],
					registration->signature[2],registration->signature[3],
					instance,strerror(error));
			}
		}
		if(!found&&registration->required){
			if(!result)result=ENOENT;
			log_error("required ACPI table %c%c%c%c is missing",
				registration->signature[0],registration->signature[1],
				registration->signature[2],registration->signature[3]);
		}
	}
	return result;
}

int acpi_subtable_dispatch(const acpi_table*table,uint8_t type,const void*data,size_t length){
	const acpi_header*header=acpi_table_header(table);
	if(!header||!data||length<2)return EINVAL;
	int result=0;
	FOREACH_INITDATA(INITDATA_ACPI_SUBTABLE,i){
		const struct acpi_subtable_registration*registration=i.data->value;
		if(!registration||!registration->handle||registration->type!=type)continue;
		if(memcmp(registration->signature,header->signature,sizeof(header->signature)))continue;
		if(length<registration->minimum_length){
			if(registration->required&&!result)result=EINVAL;
			continue;
		}
		int error=registration->handle(table,type,data,length);
		if(error&&registration->required&&!result)result=error;
	}
	return result;
}
