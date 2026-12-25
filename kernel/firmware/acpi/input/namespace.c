/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<acpi.h>
#include<acpica/osl.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include"private.h"

struct namespace_device{
	ACPI_HANDLE handle;
	acpi_device*acpi;
	device*dev;
	struct namespace_device*next;
};

struct namespace_scan{
	struct namespace_device*devices;
	unsigned objects;
	unsigned created;
	unsigned skipped;
};

static bool namespace_ready;
#ifdef ACPI_TEST_INSTANCE
static struct namespace_device*test_devices;
#endif

static void acpi_device_free(acpi_device*acpi){
	if(!acpi)return;
	for(unsigned i=0;i<acpi->dependency_count;i++)free((void*)acpi->depends[i]);
	free((void*)acpi->hid);
	free((void*)acpi->cid);
	free((void*)acpi->uid_string);
	free((void*)acpi->path);
	free(acpi);
}

int acpi_device_depends(acpi_device*dev,unsigned index,const char**path){
	if(!dev||!path)return EINVAL;
	if(index>=dev->dependency_count)return ENOENT;
	*path=dev->depends[index];
	return 0;
}

static void device_discard(device*dev,acpi_device*acpi){
	if(dev){
		device_mem_free_all(dev);
		free(dev->data);
		free(dev);
	}
	acpi_device_free(acpi);
}

static const driver namespace_unbound={
	.id="acpi-unbound",
	.name="Unmatched ACPI namespace device",
	.type=DRIVER_GENERIC,
	.features.describe_only=true,
};

static int namespace_error(ACPI_STATUS status){
	switch(status){
		case AE_OK:return 0;
		case AE_NOT_FOUND:return ENOENT;
		case AE_NO_MEMORY:return ENOMEM;
		case AE_BAD_PARAMETER:return EINVAL;
		case AE_TYPE:return EPROTO;
		case AE_BUFFER_OVERFLOW:return ERANGE;
		default:return EIO;
	}
}

static int evaluate(ACPI_HANDLE handle,const char*path,ACPI_BUFFER*buffer){
	ACPI_STATUS status;
	if(!handle||!path||!buffer)return EINVAL;
	buffer->Length=ACPI_ALLOCATE_BUFFER;
	buffer->Pointer=NULL;
	status=AcpiEvaluateObject(handle,(ACPI_STRING)path,NULL,buffer);
	return namespace_error(status);
}

static void eisa_id(uint32_t id,char out[8]){
	uint32_t value=__builtin_bswap32(id);
	out[0]=(char)('@'+((value>>26)&0x1f));
	out[1]=(char)('@'+((value>>21)&0x1f));
	out[2]=(char)('@'+((value>>16)&0x1f));
	for(unsigned i=0;i<4;i++){
		unsigned digit=(value>>(12-i*4))&0xf;
		out[3+i]=digit<10?(char)('0'+digit):(char)('A'+digit-10);
	}
	out[7]='\0';
}

static bool valid_id(const char*id){
	size_t length;
	if(!id||!(length=strlen(id))||length>16)return false;
	for(size_t i=0;i<length;i++)if(id[i]<=' '||id[i]>'~')return false;
	return true;
}

static char*string_object(ACPI_OBJECT*object){
	if(!object)return NULL;
	if(object->Type==ACPI_TYPE_STRING&&object->String.Pointer&&
		valid_id(object->String.Pointer))return strdup(object->String.Pointer);
	if(object->Type==ACPI_TYPE_INTEGER){
		char id[8];
		eisa_id((uint32_t)object->Integer.Value,id);
		return strdup(id);
	}
	return NULL;
}

static char*evaluate_id(ACPI_HANDLE handle,const char*path,bool package_allowed){
	ACPI_BUFFER buffer={0};
	ACPI_OBJECT*object;
	char*id=NULL;
	if(evaluate(handle,path,&buffer))return NULL;
	object=buffer.Pointer;
	if(object&&object->Type==ACPI_TYPE_PACKAGE&&package_allowed){
		for(UINT32 i=0;i<object->Package.Count&&!id;i++)
			id=string_object(&object->Package.Elements[i]);
	}else id=string_object(object);
	AcpiOsFree(buffer.Pointer);
	return id;
}

static int evaluate_status(ACPI_HANDLE handle,bool*present){
	ACPI_BUFFER buffer={0};
	ACPI_OBJECT*object;
	int error;
	if(!present)return EINVAL;
	*present=true;
	error=evaluate(handle,"_STA",&buffer);
	if(error==ENOENT)return 0;
	if(error)return error;
	object=buffer.Pointer;
	if(!object||object->Type!=ACPI_TYPE_INTEGER)error=EPROTO;
	else *present=(object->Integer.Value&1)!=0;
	AcpiOsFree(buffer.Pointer);
	return error;
}

static int evaluate_uid(ACPI_HANDLE handle,acpi_device*acpi){
	ACPI_BUFFER buffer={0};
	ACPI_OBJECT*object;
	int error;
	error=evaluate(handle,"_UID",&buffer);
	if(error==ENOENT)return 0;
	if(error)return error;
	object=buffer.Pointer;
	if(!object)error=EIO;
	else if(object->Type==ACPI_TYPE_INTEGER)acpi->uid=object->Integer.Value;
	else if(object->Type==ACPI_TYPE_STRING&&object->String.Pointer)
		acpi->uid_string=strdup(object->String.Pointer);
	else error=EPROTO;
	AcpiOsFree(buffer.Pointer);
	return error;
}

static int evaluate_path(ACPI_HANDLE handle,acpi_device*acpi){
	ACPI_BUFFER buffer={.Length=ACPI_ALLOCATE_BUFFER};
	ACPI_STATUS status=AcpiGetName(handle,ACPI_FULL_PATHNAME,&buffer);
	if(ACPI_FAILURE(status))return namespace_error(status);
	if(buffer.Pointer)acpi->path=strdup(buffer.Pointer);
	AcpiOsFree(buffer.Pointer);
	return acpi->path?0:ENOMEM;
}

static int add_dependency(acpi_device*acpi,ACPI_OBJECT*object){
	char*path=NULL;
	if(!object)return EPROTO;
	if(acpi->dependency_count==ACPI_DEVICE_DEPENDENCY_MAX)return E2BIG;
	if(object->Type==ACPI_TYPE_STRING&&object->String.Pointer)
		path=strdup(object->String.Pointer);
	else if(object->Type==ACPI_TYPE_LOCAL_REFERENCE&&object->Reference.Handle){
		ACPI_BUFFER buffer={.Length=ACPI_ALLOCATE_BUFFER};
		if(ACPI_FAILURE(AcpiGetName(object->Reference.Handle,
			ACPI_FULL_PATHNAME,&buffer)))return EPROTO;
		if(buffer.Pointer)path=strdup(buffer.Pointer);
		AcpiOsFree(buffer.Pointer);
	}else return EPROTO;
	if(!path)return ENOMEM;
	acpi->depends[acpi->dependency_count++]=path;
	return 0;
}

static int resource_next(ACPI_RESOURCE**resource,const uint8_t*end){
	ACPI_RESOURCE*current=*resource;
	const uint8_t*address=(const uint8_t*)current;
	if(!current||address>end||(size_t)(end-address)<sizeof(current->Type)+
		sizeof(current->Length)){
		*resource=NULL;
		return 0;
	}
	if(current->Length<sizeof(current->Type)+sizeof(current->Length)||
		current->Length>(size_t)(end-address))return EPROTO;
	*resource=(ACPI_RESOURCE*)(address+current->Length);
	return 0;
}

static int evaluate_dependencies(ACPI_HANDLE handle,acpi_device*acpi){
	ACPI_BUFFER buffer={0};
	ACPI_OBJECT*object;
	int error;
	error=evaluate(handle,"_DEP",&buffer);
	if(error==ENOENT)return 0;
	if(error)return error;
	object=buffer.Pointer;
	if(object&&object->Type==ACPI_TYPE_PACKAGE){
		for(UINT32 i=0;i<object->Package.Count;i++)
			if((error=add_dependency(acpi,&object->Package.Elements[i])))goto done;
	}else error=add_dependency(acpi,object);
done:
	AcpiOsFree(buffer.Pointer);
	return error;
}

int acpi_pci_route_irq(acpi_device*root,uint32_t address,uint8_t pin,unsigned*irq){
	ACPI_BUFFER buffer={0};
	ACPI_OBJECT*prt;
	ACPI_STATUS status;
	int error;
	if(!root||!root->handle||!irq||pin>3)return EINVAL;
	if((error=evaluate(root->handle,"_PRT",&buffer)))return error;
	prt=buffer.Pointer;
	if(!prt||prt->Type!=ACPI_TYPE_PACKAGE){
		AcpiOsFree(buffer.Pointer);
		return EPROTO;
	}
	for(UINT32 i=0;i<prt->Package.Count;i++){
		ACPI_OBJECT*entry=&prt->Package.Elements[i];
		if(entry->Type!=ACPI_TYPE_PACKAGE||entry->Package.Count!=4||
			entry->Package.Elements[0].Type!=ACPI_TYPE_INTEGER||
			entry->Package.Elements[1].Type!=ACPI_TYPE_INTEGER||
			entry->Package.Elements[3].Type!=ACPI_TYPE_INTEGER){
			error=EPROTO;
			goto done;
		}
		uint32_t route=(uint32_t)entry->Package.Elements[0].Integer.Value;
		uint32_t route_pin=(uint32_t)entry->Package.Elements[1].Integer.Value;
		if(((route>>16)!=0xffffU&&(route>>16)!=(address>>16))||
			((route&0xffff)!=0xffffU&&(route&0xffff)!=(address&0xffff))||
			route_pin!=pin)continue;
		ACPI_OBJECT*source=&entry->Package.Elements[2];
		uint32_t index=(uint32_t)entry->Package.Elements[3].Integer.Value;
		if(source->Type==ACPI_TYPE_INTEGER&&source->Integer.Value==0){
			*irq=index;
			error=0;
			goto done;
		}
		ACPI_HANDLE link;
		if(source->Type==ACPI_TYPE_LOCAL_REFERENCE&&source->Reference.Handle)
			link=source->Reference.Handle;
		else if(source->Type==ACPI_TYPE_STRING&&source->String.Pointer){
			status=AcpiGetHandle(root->handle,source->String.Pointer,&link);
			if(ACPI_FAILURE(status)){
				error=namespace_error(status);
				goto done;
			}
		}else{
			error=EPROTO;
			goto done;
		}
		ACPI_BUFFER crs={.Length=ACPI_ALLOCATE_BUFFER};
		status=AcpiGetCurrentResources(link,&crs);
		if(ACPI_FAILURE(status)){
			error=namespace_error(status);
			goto done;
		}
		error=ENOENT;
		const uint8_t*crs_end=(const uint8_t*)crs.Pointer+crs.Length;
		for(ACPI_RESOURCE*resource=crs.Pointer;resource;){
			int broken;
			if(resource->Type==ACPI_RESOURCE_TYPE_END_TAG)break;
			if(resource->Type==ACPI_RESOURCE_TYPE_IRQ){
				if(index>=resource->Data.Irq.InterruptCount)
					goto crs_next;
				*irq=resource->Data.Irq.Interrupts[index];
				error=0;
				break;
			}
			if(resource->Type==ACPI_RESOURCE_TYPE_EXTENDED_IRQ){
				if(index>=resource->Data.ExtendedIrq.InterruptCount)
					goto crs_next;
				*irq=resource->Data.ExtendedIrq.Interrupts[index];
				error=0;
				break;
			}
crs_next:
			if((broken=resource_next(&resource,crs_end))){
				error=broken;
				break;
			}
		}
		AcpiOsFree(crs.Pointer);
		goto done;
	}
	error=ENOENT;
done:
	AcpiOsFree(buffer.Pointer);
	return error;
}

static irq_type irq_resource_type(UINT8 triggering,UINT8 polarity){
	if(triggering==ACPI_EDGE_SENSITIVE)
		return polarity==ACPI_ACTIVE_LOW?IRQ_TYPE_EDGE_FALLING:IRQ_TYPE_EDGE_RISING;
	return polarity==ACPI_ACTIVE_LOW?IRQ_TYPE_LEVEL_LOW:IRQ_TYPE_LEVEL_HIGH;
}

static int add_resource(acpi_device*acpi,enum acpi_resource_kind kind,uint64_t base,uint64_t length,uint32_t irq,uint8_t type){
	if(acpi->resource_count==ACPI_DEVICE_RESOURCE_MAX)return E2BIG;
	if(kind!=ACPI_INPUT_RESOURCE_IRQ&&(!length||base>UINT64_MAX-length))return EOVERFLOW;
	acpi->resource[acpi->resource_count++]=(struct acpi_input_resource){
		.kind=kind,
		.base=base,
		.length=length,
		.irq=irq,
		.flags=type,
	};
	return 0;
}

static int add_address_resource(
	acpi_device*acpi,UINT8 space,uint64_t base,uint64_t translation,uint64_t length
){
	/* Bus-number ranges describe PCI hierarchy, not CPU-visible windows. */
	if(space==ACPI_BUS_NUMBER_RANGE)return 0;
	if(space!=ACPI_MEMORY_RANGE&&space!=ACPI_IO_RANGE)return EPROTO;
	if(!length)return 0;
	if(base>UINT64_MAX-translation||base+translation>UINT64_MAX-length)
		return EOVERFLOW;
	int error=add_resource(acpi,space==ACPI_IO_RANGE?
		ACPI_INPUT_RESOURCE_IO:ACPI_INPUT_RESOURCE_MEMORY,base,length,0,0);
	if(!error)acpi->resource[acpi->resource_count-1].translation=translation;
	return error;
}

static int parse_resources(ACPI_HANDLE handle,acpi_device*acpi){
	ACPI_BUFFER buffer={0};
	ACPI_RESOURCE*resource;
	int error=0;
	if(!handle||!acpi)return EINVAL;
	buffer.Length=ACPI_ALLOCATE_BUFFER;
	ACPI_STATUS status=AcpiGetCurrentResources(handle,&buffer);
	if(status==AE_NOT_FOUND||status==AE_NOT_EXIST)return 0;
	if(ACPI_FAILURE(status))return namespace_error(status);
	const uint8_t*end=(const uint8_t*)buffer.Pointer+buffer.Length;
	for(resource=buffer.Pointer;resource;){
		switch(resource->Type){
			case ACPI_RESOURCE_TYPE_IRQ:
				for(UINT8 i=0;i<resource->Data.Irq.InterruptCount;i++){
					error=add_resource(acpi,ACPI_INPUT_RESOURCE_IRQ,0,0,
						resource->Data.Irq.Interrupts[i],
						irq_resource_type(resource->Data.Irq.Triggering,
							resource->Data.Irq.Polarity));
					if(error)goto done;
				}
				break;
			case ACPI_RESOURCE_TYPE_EXTENDED_IRQ:
				if(resource->Data.ExtendedIrq.ResourceSource.StringPtr)break;
				for(UINT8 i=0;i<resource->Data.ExtendedIrq.InterruptCount;i++){
					error=add_resource(acpi,ACPI_INPUT_RESOURCE_IRQ,0,0,
						resource->Data.ExtendedIrq.Interrupts[i],
						irq_resource_type(resource->Data.ExtendedIrq.Triggering,
							resource->Data.ExtendedIrq.Polarity));
					if(error)goto done;
				}
				break;
			case ACPI_RESOURCE_TYPE_IO:
				error=add_resource(acpi,ACPI_INPUT_RESOURCE_IO,
					resource->Data.Io.Minimum,
					(uint64_t)resource->Data.Io.Maximum-resource->Data.Io.Minimum+1,
					0,0);
				break;
			case ACPI_RESOURCE_TYPE_FIXED_IO:
				error=add_resource(acpi,ACPI_INPUT_RESOURCE_IO,
					resource->Data.FixedIo.Address,
					resource->Data.FixedIo.AddressLength,0,0);
				break;
			case ACPI_RESOURCE_TYPE_MEMORY32:
				error=add_resource(acpi,ACPI_INPUT_RESOURCE_MEMORY,
					resource->Data.Memory32.Minimum,
					(uint64_t)resource->Data.Memory32.Maximum-resource->Data.Memory32.Minimum+1,
					0,0);
				break;
			case ACPI_RESOURCE_TYPE_FIXED_MEMORY32:
				error=add_resource(acpi,ACPI_INPUT_RESOURCE_MEMORY,
					resource->Data.FixedMemory32.Address,
					resource->Data.FixedMemory32.AddressLength,0,0);
				break;
		case ACPI_RESOURCE_TYPE_ADDRESS32:
			error=add_address_resource(acpi,
				resource->Data.Address32.ResourceType,
				resource->Data.Address32.Address.Minimum,
				resource->Data.Address32.Address.TranslationOffset,
				resource->Data.Address32.Address.AddressLength);
			break;
		case ACPI_RESOURCE_TYPE_ADDRESS64:
			error=add_address_resource(acpi,
				resource->Data.Address64.ResourceType,
				resource->Data.Address64.Address.Minimum,
				resource->Data.Address64.Address.TranslationOffset,
				resource->Data.Address64.Address.AddressLength);
			break;
		case ACPI_RESOURCE_TYPE_EXTENDED_ADDRESS64:
			error=add_address_resource(acpi,
				resource->Data.ExtAddress64.ResourceType,
				resource->Data.ExtAddress64.Address.Minimum,
				resource->Data.ExtAddress64.Address.TranslationOffset,
				resource->Data.ExtAddress64.Address.AddressLength);
				break;
			case ACPI_RESOURCE_TYPE_GENERIC_REGISTER:
				if(resource->Data.GenericReg.SpaceId==ACPI_ADR_SPACE_SYSTEM_MEMORY)
					error=add_resource(acpi,ACPI_INPUT_RESOURCE_MEMORY,
						resource->Data.GenericReg.Address,
						resource->Data.GenericReg.BitWidth/8U,0,0);
				break;
			default:break;
		}
		if(error)goto done;
		if(resource->Type==ACPI_RESOURCE_TYPE_END_TAG)break;
		if((error=resource_next(&resource,end)))goto done;
	}
done:
	AcpiOsFree(buffer.Pointer);
	return error;
}

static struct namespace_device*find_namespace(struct namespace_scan*scan,ACPI_HANDLE handle){
	for(struct namespace_device*item=scan->devices;item;item=item->next)
		if(item->handle==handle)return item;
	return NULL;
}

static device*find_parent(struct namespace_scan*scan,ACPI_HANDLE handle){
	ACPI_HANDLE parent;
	while(!ACPI_FAILURE(AcpiGetParent(handle,&parent))&&parent){
		struct namespace_device*item=find_namespace(scan,parent);
		if(item&&item->dev)return item->dev;
		handle=parent;
	}
	return drv_system;
}

static int attach_memory_resources(device*dev,acpi_device*acpi){
	for(unsigned i=0;i<acpi->resource_count;i++){
		const struct acpi_input_resource*resource=&acpi->resource[i];
		uint64_t base;
		if(resource->kind!=ACPI_INPUT_RESOURCE_MEMORY)continue;
		if(resource->base>UINT64_MAX-resource->translation)return EOVERFLOW;
		base=resource->base+resource->translation;
		if(base>UINTPTR_MAX||resource->length>UINTN_MAX||
			base>UINTPTR_MAX-resource->length)return EOVERFLOW;
		if(!device_mem_add(dev,(uintptr_t)base,(uintn_t)resource->length))
			return errno?:ENOMEM;
	}
	return 0;
}

static const driver*match_acpi_device(acpi_device*acpi,of_match**match){
	char compatible[128];
	const driver*driver=NULL;
	if(acpi->hid&&!strcmp(acpi->hid,"PRP0001")&&
		!acpi_device_property_string(acpi,"compatible",compatible,sizeof(compatible)))
		driver=driver_find_by_compatible(compatible,strlen(compatible),match);
	if(!driver&&acpi->hid)driver=driver_find_by_acpi_id(acpi->hid,match);
	if(!driver&&acpi->cid)driver=driver_find_by_acpi_id(acpi->cid,match);
	return driver;
}

static bool duplicate_platform_device(acpi_device*acpi){
#ifdef __aarch64__
	device*serial=acpi_serial_device();
	if(!serial||!serial->acpi||!serial->acpi->data)return false;
	const struct acpi_serial_info*info=serial->acpi->data;
	for(unsigned i=0;i<acpi->resource_count;i++){
		const struct acpi_input_resource*resource=&acpi->resource[i];
		if(resource->base+resource->translation==info->uart.address)return true;
	}
#endif
	return false;
}

static int create_device(struct namespace_scan*scan,ACPI_HANDLE handle){
	acpi_device*acpi;
	device*dev;
	of_match*match=NULL;
	const driver*driver;
	bool present;
	int error;
	scan->objects++;
	if((error=evaluate_status(handle,&present))){
		log_warn("ACPI namespace object has invalid _STA: %s",strerror(error));
		scan->skipped++;
		return 0;
	}
	if(!present){
		scan->skipped++;
		return 0;
	}
	if(!(acpi=zalloc(sizeof(*acpi))))return ENOMEM;
	acpi->handle=handle;
	acpi->present=true;
	acpi->hid=evaluate_id(handle,"_HID",false);
	acpi->cid=evaluate_id(handle,"_CID",true);
	if(!acpi->hid&&!acpi->cid){
		free(acpi);
		scan->skipped++;
		return 0;
	}
	if((error=evaluate_uid(handle,acpi))||(error=evaluate_path(handle,acpi))||
		(error=evaluate_dependencies(handle,acpi))){
		log_warn("ACPI device %s metadata is invalid: %s",
			acpi->path?:"(unnamed)",strerror(error));
		acpi_device_free(acpi);
		scan->skipped++;
		return 0;
	}
	driver=match_acpi_device(acpi,&match);
	if(!(dev=device_create_by_driver(driver?:&namespace_unbound))){
		acpi_device_free(acpi);
		return errno?:ENOMEM;
	}
	acpi->dev=dev;
	dev->acpi=acpi;
	dev->of.match=match;
	dev->features.physical_resources=true;
	dev->bus_unbound=!driver;
	dev->bus_unmatched=!driver;
	if((error=parse_resources(handle,acpi))){
		log_warn("ACPI device %s resources are invalid: %s",acpi->path,strerror(error));
		goto discard;
	}
	snprintf(dev->id,sizeof(dev->id),"acpi:%s",acpi->path?acpi->path:acpi->hid);
	if((error=attach_memory_resources(dev,acpi))){
		log_warn("ACPI device %s memory resources are invalid: %s",acpi->path,strerror(error));
		goto discard;
	}
	if(duplicate_platform_device(acpi)){
		scan->skipped++;
		goto discard;
	}
	if((error=device_register(find_parent(scan,handle),dev))){
		log_warn("register ACPI device %s failed: %s",acpi->path,strerror(error));
		goto discard;
	}
	struct namespace_device*item=zalloc(sizeof(*item));
	if(!item){
		error=ENOMEM;
		goto unregister;
	}
	*item=(struct namespace_device){.handle=handle,.acpi=acpi,.dev=dev,.next=scan->devices};
	scan->devices=item;
	scan->created++;
	log_debug("ACPI device %s HID %s CID %s",acpi->path,acpi->hid?:"-",acpi->cid?:"-");
	return 0;
unregister:
	(void)device_unregister(dev);
discard:
	scan->skipped++;
	device_discard(dev,acpi);
	return error;
}

static ACPI_STATUS namespace_walk(ACPI_HANDLE handle,UINT32 depth,void*context,void**return_value){
	struct namespace_scan*scan=context;
	(void)depth;
	(void)return_value;
	int error=create_device(scan,handle);
	if(error)log_warn("enumerate ACPI namespace object failed: %s",strerror(error));
	return AE_OK;
}

int acpi_namespace_scan(void){
	struct namespace_scan scan={0};
	ACPI_STATUS status;
	if(!acpi_interpreter_ready())return ENOENT;
	status=AcpiWalkNamespace(ACPI_TYPE_DEVICE,ACPI_ROOT_OBJECT,ACPI_UINT32_MAX,
		namespace_walk,NULL,&scan,NULL);
	while(scan.devices){
		struct namespace_device*next=scan.devices->next;
#ifdef ACPI_TEST_INSTANCE
		scan.devices->next=test_devices;
		test_devices=scan.devices;
#else
		if(!scan.devices->dev)acpi_device_free(scan.devices->acpi);
		free(scan.devices);
#endif
		scan.devices=next;
	}
	if(ACPI_FAILURE(status))return namespace_error(status);
	__atomic_store_n(&namespace_ready,true,__ATOMIC_RELEASE);
	log_info("ACPI namespace: %u devices, %u created, %u skipped",
		scan.objects,scan.created,scan.skipped);
	return 0;
}

bool acpi_namespace_ready(void){
	return __atomic_load_n(&namespace_ready,__ATOMIC_ACQUIRE);
}

#ifdef ACPI_TEST_INSTANCE
int acpi_namespace_clear(void){
	while(test_devices){
		struct namespace_device*item=test_devices;
		int error=device_unregister(item->dev);
		if(error)return error;
		test_devices=item->next;
		device_discard(item->dev,item->acpi);
		free(item);
	}
	namespace_ready=false;
	return 0;
}
#endif
