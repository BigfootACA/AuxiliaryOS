/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<acpi.h>
#include<acpica/osl.h>
#include"private.h"

static spinlock interpreter_lock=spinlock_initiator;
static acpi_snapshot*interpreter_snapshot;
static struct acpi_interpreter_region interpreter_regions[ACPI_REGION_COUNT];
static bool interpreter_started;

static int interpreter_error(ACPI_STATUS status){
	switch(status){
		case AE_OK:return 0;
		case AE_NO_MEMORY:return ENOMEM;
		case AE_NOT_FOUND:return ENOENT;
		case AE_NOT_EXIST:return ENOENT;
		case AE_BAD_PARAMETER:return EINVAL;
		case AE_TYPE:return EPROTO;
		case AE_BUFFER_OVERFLOW:return ERANGE;
		case AE_TIME:return ETIMEDOUT;
		case AE_ALREADY_EXISTS:return EEXIST;
		case AE_SUPPORT:return ENOTSUP;
		case AE_NOT_IMPLEMENTED:return ENOTSUP;
		default:return EIO;
	}
}

static int verify_table_mappings(
	const acpi_snapshot*snapshot,const acpi_region regions[ACPI_REGION_COUNT]
){
	const acpi_graph*graph=&snapshot->graph;
	for(unsigned i=0;i<graph->count;i++){
		const acpi_node*node=graph->nodes+i;
		const uint8_t*expected;
		uint8_t*mapped;
		uint64_t address;
		if(node->kind!=ACPI_NODE_TABLE)continue;
		address=regions[node->region].physical+node->offset;
		expected=(const uint8_t*)regions[node->region].data+node->offset;
		if(!(mapped=AcpiOsMapMemory(address,node->length)))return ENOMEM;
		int error=memcmp(mapped,expected,node->length)?EIO:0;
		AcpiOsUnmapMemory(mapped,node->length);
		if(error){
			log_error("ACPI table mapping %c%c%c%c at 0x%"FMT_H64" is corrupt",
				node->signature[0],node->signature[1],node->signature[2],
				node->signature[3],address);
			return error;
		}
	}
	return 0;
}

static void interpreter_release_pages(void){
	for(unsigned i=0;i<ACPI_REGION_COUNT;i++){
		acpi_interpreter_region_free(interpreter_regions+i);
	}
}

bool acpi_interpreter_ready(void){
	return __atomic_load_n(&interpreter_started,__ATOMIC_ACQUIRE);
}

int acpi_interpreter_terminate(void){
	spinlock_lock(&interpreter_lock);
	if(!interpreter_snapshot){
		spinlock_unlock(&interpreter_lock);
		return ENOENT;
	}
	__atomic_store_n(&interpreter_started,false,__ATOMIC_RELEASE);
	spinlock_unlock(&interpreter_lock);
	ACPI_STATUS status=AcpiTerminate();
	if(ACPI_FAILURE(status))return interpreter_error(status);
	AcpiOsSetRootPointer(0);
	spinlock_lock(&interpreter_lock);
	acpi_snapshot_unref(interpreter_snapshot);
	interpreter_snapshot=NULL;
	interpreter_release_pages();
	spinlock_unlock(&interpreter_lock);
	return 0;
}

int acpi_interpreter_initialize(void){
	acpi_snapshot*snapshot=acpi_snapshot_get(NULL);
	if(!snapshot)return ENOENT;
	int error=acpi_interpreter_initialize_snapshot(snapshot);
	acpi_snapshot_unref(snapshot);
	return error;
}

int acpi_interpreter_initialize_expected_snapshot(
	acpi_snapshot*snapshot,acpi_table_provenance expected
){
	acpi_region regions[ACPI_REGION_COUNT]={0};
	ACPI_STATUS status;
	int error;
	if(!snapshot||acpi_snapshot_provenance(snapshot)!=expected)return EINVAL;
	spinlock_lock(&interpreter_lock);
	if(interpreter_started||interpreter_snapshot){
		spinlock_unlock(&interpreter_lock);
		return EEXIST;
	}
	for(unsigned i=0;i<ACPI_REGION_COUNT;i++){
		size_t size=acpi_snapshot_size(snapshot,i);
		if(!size)continue;
		if((error=acpi_interpreter_region_allocate(size,interpreter_regions+i)))goto fail;
		regions[i]=(acpi_region){
			.data=interpreter_regions[i].data,
			.size=interpreter_regions[i].size,
			.physical=interpreter_regions[i].physical,
		};
	}
	if((error=acpi_snapshot_materialize(snapshot,regions)))goto fail;
	if((error=verify_table_mappings(snapshot,regions)))goto fail;
	interpreter_snapshot=acpi_snapshot_ref(snapshot);
	spinlock_unlock(&interpreter_lock);
	AcpiOsSetRootPointer(regions[ACPI_REGION_RECLAIM].physical);
	status=AcpiInitializeSubsystem();
	if(ACPI_FAILURE(status))goto failed_status;
	status=AcpiInitializeTables(NULL,ACPI_ROOT_LIMIT,FALSE);
	if(ACPI_FAILURE(status))goto terminate_status;
	status=AcpiLoadTables();
	if(ACPI_FAILURE(status))goto terminate_status;
	status=AcpiEnableSubsystem(AcpiGbl_FADT.Flags&ACPI_FADT_HW_REDUCED?
		ACPI_NO_ACPI_ENABLE|ACPI_NO_FACS_INIT:0);
	if(ACPI_FAILURE(status))goto terminate_status;
	status=AcpiInitializeObjects(ACPI_FULL_INITIALIZATION);
	if(ACPI_FAILURE(status))goto terminate_status;
	__atomic_store_n(&interpreter_started,true,__ATOMIC_RELEASE);
	log_info("ACPI interpreter initialized from incoming firmware tables");
	return 0;

terminate_status:
	AcpiTerminate();
failed_status:
	error=interpreter_error(status);
	log_error("ACPI interpreter initialization failed: %s",AcpiFormatException(status));
	AcpiOsSetRootPointer(0);
	spinlock_lock(&interpreter_lock);
	acpi_snapshot_unref(interpreter_snapshot);
	interpreter_snapshot=NULL;
	interpreter_release_pages();
	spinlock_unlock(&interpreter_lock);
	return error;

fail:
	spinlock_unlock(&interpreter_lock);
	interpreter_release_pages();
	return error;
}

int acpi_interpreter_initialize_snapshot(acpi_snapshot*snapshot){
	return acpi_interpreter_initialize_expected_snapshot(
		snapshot,ACPI_TABLE_INCOMING);
}

int acpi_interpreter_evaluate_integer(const char*path,uint64_t*value){
	ACPI_BUFFER buffer={.Length=ACPI_ALLOCATE_BUFFER};
	ACPI_OBJECT*object;
	ACPI_STATUS status;
	if(!path||!value||!acpi_interpreter_ready())return EINVAL;
	status=AcpiEvaluateObject(NULL,(ACPI_STRING)path,NULL,&buffer);
	if(ACPI_FAILURE(status))return interpreter_error(status);
	object=buffer.Pointer;
	if(!object||object->Type!=ACPI_TYPE_INTEGER){
		AcpiOsFree(buffer.Pointer);
		return EPROTO;
	}
	*value=object->Integer.Value;
	AcpiOsFree(buffer.Pointer);
	return 0;
}

int acpi_interpreter_evaluate_string(const char*path,char*value,size_t size){
	ACPI_BUFFER buffer={.Length=ACPI_ALLOCATE_BUFFER};
	ACPI_OBJECT*object;
	ACPI_STATUS status;
	if(!path||!value||!size||!acpi_interpreter_ready())return EINVAL;
	status=AcpiEvaluateObject(NULL,(ACPI_STRING)path,NULL,&buffer);
	if(ACPI_FAILURE(status))return interpreter_error(status);
	object=buffer.Pointer;
	if(!object){
		AcpiOsFree(buffer.Pointer);
		return EPROTO;
	}
	if(object->Type!=ACPI_TYPE_STRING||!object->String.Pointer){
		AcpiOsFree(buffer.Pointer);
		return EPROTO;
	}
	if(object->String.Length>=size){
		AcpiOsFree(buffer.Pointer);
		return ERANGE;
	}
	memcpy(value,object->String.Pointer,object->String.Length);
	value[object->String.Length]='\0';
	AcpiOsFree(buffer.Pointer);
	return 0;
}
