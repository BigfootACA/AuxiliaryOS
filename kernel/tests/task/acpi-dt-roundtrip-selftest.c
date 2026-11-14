/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "acpi-dt-roundtrip-test"
#include"../../firmware/acpi/acpi-private.h"
#include"../../firmware/acpi/description-private.h"
#include"../../firmware/acpi/input/private.h"
#include<acpi.h>
#include<acpica/osl.h>
#include<libfdt.h>
#include<stdio.h>
#include<kernel/core/boot-info.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi-generate.h>
#include<kernel/firmware/acpi-input.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static uint64_t fdt_reg_base(const void*tree,int node){
	int parent=of_parent_offset(tree,node);
	int cells=parent>=0?fdt_address_cells(tree,parent):2;
	int length=0;
	const fdt32_t*reg=fdt_getprop(tree,node,"reg",&length);
	if(!reg||cells<1||cells>2||length<cells*(int)sizeof(*reg))return UINT64_MAX;
	if(cells==1)return fdt32_to_cpu(reg[0]);
	return (uint64_t)fdt32_to_cpu(reg[0])<<32|fdt32_to_cpu(reg[1]);
}

static bool fdt_node_enabled(const void*tree,int node){
	int length=0;
	const char*status=fdt_getprop(tree,node,"status",&length);
	return !status||!strcmp(status,"okay")||!strcmp(status,"ok");
}

static bool dt_contains_reg(uint64_t base){
	int node=-1;
	while((node=fdt_next_node(fdt_address,node,NULL))>=0)
		if(fdt_reg_base(fdt_address,node)==base)return true;
	return false;
}

static bool dt_contains_cpu(uint64_t mpidr){
	int node=-1;
	while((node=fdt_next_node(fdt_address,node,NULL))>=0){
		const char*type=fdt_getprop(fdt_address,node,"device_type",NULL);
		if(!type||strcmp(type,"cpu"))continue;
		if(fdt_node_enabled(fdt_address,node)&&fdt_reg_base(fdt_address,node)==mpidr)
			return true;
	}
	return false;
}

static bool dt_pci_matches(const acpi_object_description*object){
	int node=-1;
	while((node=fdt_next_node(fdt_address,node,NULL))>=0){
		if(fdt_node_check_compatible(fdt_address,node,"pci-host-ecam-generic"))continue;
		if(fdt_reg_base(fdt_address,node)!=object->pci_root.ecam)continue;
		int length=0;
		const fdt32_t*range=fdt_getprop(fdt_address,node,"bus-range",&length);
		if(!range||length<2*(int)sizeof(*range))return false;
		return fdt32_to_cpu(range[0])==object->pci_root.first_bus&&
			fdt32_to_cpu(range[1])==object->pci_root.last_bus;
	}
	return false;
}

static int evaluate_status(ACPI_STATUS status){
	if(status==AE_OK)return 0;
	if(status==AE_NOT_FOUND||status==AE_NOT_EXIST)return ENOENT;
	if(status==AE_TYPE)return EPROTO;
	if(status==AE_BUFFER_OVERFLOW)return ERANGE;
	return EIO;
}

static int evaluate(ACPI_HANDLE handle,const char*path,ACPI_BUFFER*buffer){
	buffer->Length=ACPI_ALLOCATE_BUFFER;
	buffer->Pointer=NULL;
	return evaluate_status(AcpiEvaluateObject(handle,(ACPI_STRING)path,NULL,buffer));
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

static int object_id(const ACPI_OBJECT*object,char*value,size_t size){
	if(!object)return EPROTO;
	if(object->Type==ACPI_TYPE_STRING&&object->String.Pointer){
		if(object->String.Length>=size)return ERANGE;
		memcpy(value,object->String.Pointer,object->String.Length);
		value[object->String.Length]='\0';
		return 0;
	}
	if(object->Type==ACPI_TYPE_INTEGER){
		char id[8];
		if(size<sizeof(id))return ERANGE;
		eisa_id((uint32_t)object->Integer.Value,id);
		memcpy(value,id,sizeof(id));
		return 0;
	}
	return EPROTO;
}

static int evaluate_id(ACPI_HANDLE handle,const char*path,char*value,size_t size){
	ACPI_BUFFER buffer;
	int error=evaluate(handle,path,&buffer);
	if(error)return error;
	ACPI_OBJECT*object=buffer.Pointer;
	if(object&&object->Type==ACPI_TYPE_PACKAGE){
		error=EPROTO;
		for(UINT32 i=0;i<object->Package.Count&&error;i++)
			error=object_id(&object->Package.Elements[i],value,size);
	}else error=object_id(object,value,size);
	AcpiOsFree(buffer.Pointer);
	return error;
}

static int evaluate_uid(ACPI_HANDLE handle,uint64_t*value){
	ACPI_BUFFER buffer;
	int error=evaluate(handle,"_UID",&buffer);
	if(error)return error;
	ACPI_OBJECT*object=buffer.Pointer;
	if(object&&object->Type==ACPI_TYPE_INTEGER)*value=object->Integer.Value;
	else if(object&&object->Type==ACPI_TYPE_STRING&&object->String.Pointer){
		char*end;
		*value=strtoull(object->String.Pointer,&end,0);
		if(!*end)error=0;
		else error=EPROTO;
	}else error=EPROTO;
	AcpiOsFree(buffer.Pointer);
	return error;
}

static int evaluate_integer(ACPI_HANDLE handle,const char*path,uint64_t*value){
	ACPI_BUFFER buffer;
	int error=evaluate(handle,path,&buffer);
	if(error)return error;
	ACPI_OBJECT*object=buffer.Pointer;
	if(object&&object->Type==ACPI_TYPE_INTEGER)*value=object->Integer.Value;
	else error=EPROTO;
	AcpiOsFree(buffer.Pointer);
	return error;
}

typedef struct find_device{
	const char*hid;
	uint64_t uid;
	ACPI_HANDLE handle;
}find_device;

static ACPI_STATUS find_device_by_uid(
	ACPI_HANDLE handle,UINT32 depth,void*context,void**return_value
){
	find_device*find=context;
	char id[16];
	uint64_t uid;
	(void)depth;
	(void)return_value;
	if(!evaluate_id(handle,"_HID",id,sizeof(id))&&!strcmp(id,find->hid)&&
		!evaluate_uid(handle,&uid)&&uid==find->uid){
		find->handle=handle;
		return AE_CTRL_TERMINATE;
	}
	return AE_OK;
}

static bool device_handle(const acpi_object_description*object,const char*hid,ACPI_HANDLE*handle){
	char path[32];
	snprintf(path,sizeof(path),"\\_SB_.%.4s",object->name);
	if(!ACPI_FAILURE(AcpiGetHandle(NULL,(ACPI_STRING)path,handle)))return true;
	find_device find={.hid=hid,.uid=object->uid};
	AcpiWalkNamespace(ACPI_TYPE_DEVICE,ACPI_ROOT_OBJECT,ACPI_UINT32_MAX,
		find_device_by_uid,NULL,&find,NULL);
	if(!find.handle)return false;
	*handle=find.handle;
	return true;
}

static int resources(ACPI_HANDLE handle,ACPI_RESOURCE**out,UINT32*length){
	ACPI_BUFFER buffer={.Length=ACPI_ALLOCATE_BUFFER};
	ACPI_STATUS status=AcpiGetCurrentResources(handle,&buffer);
	if(status==AE_NOT_FOUND||status==AE_NOT_EXIST)return ENOENT;
	if(ACPI_FAILURE(status))return EIO;
	*out=buffer.Pointer;
	*length=buffer.Length;
	return 0;
}

static bool uart_resources(ACPI_HANDLE handle,const acpi_object_description*object){
	ACPI_RESOURCE*resource;
	UINT32 length;
	bool memory=false,irq=false;
	if(resources(handle,&resource,&length)){
		log_error("UART _CRS evaluation failed for base 0x%llx size 0x%llx irq %u",
			(unsigned long long)object->uart.base,(unsigned long long)object->uart.size,
			object->uart.gsi);
		return false;
	}
	const uint8_t*end=(const uint8_t*)resource+length;
	for(;resource&&resource->Type!=ACPI_RESOURCE_TYPE_END_TAG;){
		switch(resource->Type){
			case ACPI_RESOURCE_TYPE_MEMORY32:
				memory=resource->Data.Memory32.Minimum==object->uart.base&&
					(uint64_t)resource->Data.Memory32.Maximum-resource->Data.Memory32.Minimum+1==object->uart.size;
				break;
			case ACPI_RESOURCE_TYPE_FIXED_MEMORY32:
				memory=resource->Data.FixedMemory32.Address==object->uart.base&&
					resource->Data.FixedMemory32.AddressLength==object->uart.size;
				break;
			case ACPI_RESOURCE_TYPE_ADDRESS32:
				memory=resource->Data.Address32.ResourceType==ACPI_MEMORY_RANGE&&
					resource->Data.Address32.Address.Minimum==object->uart.base&&
					resource->Data.Address32.Address.AddressLength==object->uart.size;
				break;
			case ACPI_RESOURCE_TYPE_ADDRESS64:
				memory=resource->Data.Address64.ResourceType==ACPI_MEMORY_RANGE&&
					resource->Data.Address64.Address.Minimum==object->uart.base&&
					resource->Data.Address64.Address.AddressLength==object->uart.size;
				break;
			case ACPI_RESOURCE_TYPE_IRQ:
				irq=resource->Data.Irq.InterruptCount&&resource->Data.Irq.Interrupts[0]==object->uart.gsi;
				if(!irq&&resource->Data.Irq.InterruptCount)log_error("UART _CRS IRQ is %u, expected %u",
					resource->Data.Irq.Interrupts[0],object->uart.gsi);
				break;
			case ACPI_RESOURCE_TYPE_EXTENDED_IRQ:
				irq=resource->Data.ExtendedIrq.InterruptCount&&
					resource->Data.ExtendedIrq.Interrupts[0]==object->uart.gsi;
				if(!irq&&resource->Data.ExtendedIrq.InterruptCount)log_error("UART _CRS extended IRQ is %u, expected %u",
					resource->Data.ExtendedIrq.Interrupts[0],object->uart.gsi);
				break;
			default:break;
		}
		if(resource->Length<2||
			resource->Length>(size_t)(end-(uint8_t*)resource))break;
		resource=ACPI_NEXT_RESOURCE(resource);
	}
	AcpiOsFree((void*)((uint8_t*)end-length));
	if(!memory||!irq)log_error("UART _CRS mismatch for base 0x%llx size 0x%llx irq %u (memory %d irq %d)",
		(unsigned long long)object->uart.base,(unsigned long long)object->uart.size,
		object->uart.gsi,memory,irq);
	return memory&&irq;
}

static bool pci_resources(ACPI_HANDLE handle,const acpi_object_description*object){
	ACPI_RESOURCE*resource;
	UINT32 length;
	bool buses=false;
	if(resources(handle,&resource,&length))return false;
	const uint8_t*end=(const uint8_t*)resource+length;
	for(;resource&&resource->Type!=ACPI_RESOURCE_TYPE_END_TAG;){
		if(resource->Type==ACPI_RESOURCE_TYPE_ADDRESS16||
			resource->Type==ACPI_RESOURCE_TYPE_ADDRESS32||
			resource->Type==ACPI_RESOURCE_TYPE_ADDRESS64){
			UINT8 type;
			UINT64 minimum,length;
			if(resource->Type==ACPI_RESOURCE_TYPE_ADDRESS16)
				type=resource->Data.Address16.ResourceType,
				minimum=resource->Data.Address16.Address.Minimum,
				length=resource->Data.Address16.Address.AddressLength;
			else if(resource->Type==ACPI_RESOURCE_TYPE_ADDRESS32)
				type=resource->Data.Address32.ResourceType,
				minimum=resource->Data.Address32.Address.Minimum,
				length=resource->Data.Address32.Address.AddressLength;
			else type=resource->Data.Address64.ResourceType,
				minimum=resource->Data.Address64.Address.Minimum,
				length=resource->Data.Address64.Address.AddressLength;
			if(type==ACPI_BUS_NUMBER_RANGE)buses=minimum==object->pci_root.first_bus&&
				minimum+length-1==object->pci_root.last_bus;
		}
		if(resource->Length<2||
			resource->Length>(size_t)(end-(uint8_t*)resource))break;
		resource=ACPI_NEXT_RESOURCE(resource);
	}
	AcpiOsFree((void*)((uint8_t*)end-length));
	return buses;
}

typedef struct namespace_check{
	unsigned devices;
	unsigned bad_hid;
	unsigned bad_status;
}namespace_check;

static ACPI_STATUS check_namespace_device(
	ACPI_HANDLE handle,UINT32 depth,void*context,void**return_value
){
	namespace_check*scan=context;
	ACPI_BUFFER name={.Length=ACPI_ALLOCATE_BUFFER},resources_buffer={0};
	char base[192],value[64];
	uint64_t number;
	int error;
	(void)depth;
	(void)return_value;
	scan->devices++;
	if(ACPI_FAILURE(AcpiGetName(handle,ACPI_FULL_PATHNAME,&name))||!name.Pointer){
		scan->bad_hid++;
		return AE_OK;
	}
	snprintf(base,sizeof(base),"%s",(char*)name.Pointer);
	AcpiOsFree(name.Pointer);
	error=evaluate_id(handle,"_HID",value,sizeof(value));
	/* _SB_ and _TZ_ are predefined scopes, not generated devices. */
	if(error&&strcmp(base,"\\_SB_")&&strcmp(base,"\\_TZ_")){
		log_error("namespace device %s has no evaluable _HID: %d",base,error);
		scan->bad_hid++;
	}
	error=evaluate_integer(handle,"_STA",&number);
	if(error!=ENOENT&&(error||(number&~UINT64_C(0xf))))scan->bad_status++;
	error=evaluate_uid(handle,&number);
	if(error&&error!=ENOENT)scan->bad_status++;
	error=evaluate_id(handle,"_CID",value,sizeof(value));
	if(error&&error!=ENOENT)scan->bad_status++;
	resources_buffer.Length=ACPI_ALLOCATE_BUFFER;
	ACPI_STATUS status=AcpiGetCurrentResources(handle,&resources_buffer);
	if(ACPI_SUCCESS(status))AcpiOsFree(resources_buffer.Pointer);
	else if(status!=AE_NOT_FOUND&&status!=AE_NOT_EXIST)scan->bad_status++;
	return AE_OK;
}

static void check_device_object(const acpi_object_description*object){
	char string[64];
	ACPI_HANDLE handle;
	uint64_t value;
	int error;
	const char*hid=object->kind==ACPI_OBJECT_CPU?"ACPI0007":
		object->kind==ACPI_OBJECT_UART?"ARMH0011":"PNP0A08";
	if(!device_handle(object,hid,&handle)){
		check(false,"generated device is present in the ACPI namespace");
		return;
	}
	if(object->kind==ACPI_OBJECT_CPU){
		check(!evaluate_id(handle,"_HID",string,sizeof(string))&&
			!strcmp(string,"ACPI0007"),"generated CPU exposes ACPI0007");
		check(!evaluate_uid(handle,&value)&&value==object->uid,
			"generated CPU _UID matches its DT identity");
		check(!evaluate_integer(handle,"_STA",&value)&&value==(object->cpu.enabled?15:13),
			"generated CPU _STA matches its DT status");
		check(dt_contains_cpu(object->cpu.mpidr),"generated CPU MPIDR exists in the DT");
	}else if(object->kind==ACPI_OBJECT_UART){
		check(!evaluate_id(handle,"_HID",string,sizeof(string))&&
			!strcmp(string,"ARMH0011"),"generated UART exposes ARMH0011");
		check(!evaluate_uid(handle,&value)&&value==object->uid,
			"generated UART _UID matches its DT identity");
		check(dt_contains_reg(object->uart.base),"generated UART MMIO base exists in the DT");
		check(uart_resources(handle,object),"generated UART _CRS matches DT base, size and IRQ");
	}else if(object->kind==ACPI_OBJECT_PCI_ROOT){
		check(!evaluate_id(handle,"_HID",string,sizeof(string))&&
			!strcmp(string,"PNP0A08"),"generated PCI root exposes PNP0A08");
		error=evaluate_id(handle,"_CID",string,sizeof(string));
		check(!error&&!strcmp(string,"PNP0A03"),"generated PCI root exposes PNP0A03");
		check(!evaluate_uid(handle,&value)&&value==object->uid,
			"generated PCI root _UID matches its DT identity");
		check(dt_pci_matches(object),"generated PCI root ECAM and bus range exist in the DT");
		check(pci_resources(handle,object),"generated PCI root _CRS exposes the DT bus range");
	}
}

static int acpi_dt_roundtrip_selftest(void){
	acpi_description_builder*builder=NULL;
	acpi_snapshot*snapshot=NULL;
	namespace_check scan={0};
	passed=failed=0;
	if(boot_info.source!=BOOT_SOURCE_DT||boot_info.dt_kind!=BOOT_DT_HARDWARE)
		return ENODEV;
	const acpi_description_context context={
		.view=ACPI_RESOURCE_VIEW_PHYSICAL,.generation=1,.major=6,.minor=6,
	};
	builder=acpi_description_create(&context);
	if(!builder)return ENOMEM;
	int error=acpi_description_collect_drivers(builder);
	if(!error)error=acpi_description_collect_platform(builder);
	if(!error)error=acpi_description_seal(builder);
	if(!error&&!(snapshot=acpi_arm_generate(builder)))error=errno?:EINVAL;
	if(!error)check(acpi_snapshot_provenance(snapshot)==ACPI_TABLE_GENERATED,
		"DT generation is not mistaken for incoming firmware");
	if(!error)error=acpi_interpreter_initialize_expected_snapshot(
		snapshot,ACPI_TABLE_GENERATED);
	if(error){
		check(false,"load the generated DSDT/SSDT into ACPICA");
		goto done;
	}
	for(unsigned i=0;i<builder->count;i++)if(builder->entries[i]->assigned){
		const acpi_object_description*object=&builder->entries[i]->object;
		if(object->kind==ACPI_OBJECT_CPU||object->kind==ACPI_OBJECT_UART||
			object->kind==ACPI_OBJECT_PCI_ROOT)check_device_object(object);
	}
	ACPI_STATUS status=AcpiWalkNamespace(ACPI_TYPE_DEVICE,ACPI_ROOT_OBJECT,
		ACPI_UINT32_MAX,check_namespace_device,NULL,&scan,NULL);
	check(ACPI_SUCCESS(status),"walk every generated ACPI namespace device");
	check(scan.devices>=3,"generated namespace contains CPU, UART and PCI devices");
	check(!scan.bad_hid,"every generated namespace device has an evaluable _HID");
	check(!scan.bad_status,"every generated namespace _STA/_UID/_CID/_CRS is well formed");
done:
	if(acpi_interpreter_ready())
		check(!acpi_interpreter_terminate(),"release the isolated generated interpreter");
	acpi_snapshot_unref(snapshot);
	acpi_description_destroy(builder);
	log_info("ACPI DT round-trip self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(acpi_dt_roundtrip,"acpi-dt-roundtrip",
	"ACPI generated-table DT round-trip self test",acpi_dt_roundtrip_selftest,
	SELFTEST_DEFAULT);
