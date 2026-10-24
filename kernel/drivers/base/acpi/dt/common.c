/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-dt.h"
#include<stdio.h>
#include<stdlib.h>

#define DSDT_UNSET_32 0xffffffffULL
#define DSDT_UNSET_64 0x0000000fffffffffULL
#define DSDT_DSD_UUID "daffd814-6eba-4d8c-8a91-bc9bbf4aa301"
#define DSDT_HIERARCHY_UUID "dbb8e3e6-5886-4ba6-8795-1319f52a966b"
#define DSDT_CHILD_PREFIX "CHD"
#define DSDT_CHILD_SHORT "CH"
#define DSDT_TREE_COMPATIBLE_ID "PRP0001"
#define DSDT_TREE_OSI_FEATURE "Module Device"
#define DSDT_TREE_STA_PRESENT 0x0f
#define DSDT_TREE_STA_ABSENT 0x00
#define DSDT_SERIAL_BUS_STA_PRESENT 0x0f

static uint64_t socinfo_address(acpi_dt_context*context,uint64_t unset){
	uint64_t address;
	if(!context->services.socinfo||context->services.socinfo(context->services.context,&address))return unset;
	return address;
}

static uint64_t chip_version(acpi_dt_context*context,uint64_t unset){
	uint32_t version;
	if(!context->services.chip_version||context->services.chip_version(context->services.context,&version))return unset;
	return version;
}

static uint64_t chip_version_major(acpi_dt_context*context,uint64_t unset){
	uint64_t version=chip_version(context,DSDT_UNSET_32);
	return version==DSDT_UNSET_32?unset:(version>>16)&0xffff;
}

static uint64_t chip_version_minor(acpi_dt_context*context,uint64_t unset){
	uint64_t version=chip_version(context,DSDT_UNSET_32);
	return version==DSDT_UNSET_32?unset:version&0xffff;
}

static uint64_t chip_family(acpi_dt_context*context,uint64_t unset){
	uint32_t family;
	if(!context->services.chip_family||context->services.chip_family(context->services.context,&family))return unset;
	return family;
}

#define FLASH_NOR 1
#define FLASH_SPI 6
#define FLASH_UFS 8
#define FLASH_QSPI_UFS 27
#define FLASH_QSPI_NVME 28
#define STOR_NVME 0
#define STOR_UFS 1
#define STOR_NORUFS 3

static const struct{
	uint32_t flash;
	uint64_t storage;
}boot_storage[]={
	{FLASH_QSPI_UFS,STOR_NORUFS},
	{FLASH_SPI,STOR_NVME},
	{FLASH_NOR,STOR_NVME},
	{FLASH_QSPI_NVME,STOR_NVME},
	{FLASH_UFS,STOR_UFS},
};

static uint64_t boot_device(acpi_dt_context*context,uint64_t unset){
	uint32_t flash;
	if(!context->services.boot_device||context->services.boot_device(context->services.context,&flash))return unset;
	for(size_t i=0;i<ARRAY_SIZE(boot_storage);i++)if(boot_storage[i].flash==flash)return boot_storage[i].storage;
	acpi_dt_warn("boot device %u not recognised; STOR left unset",flash);
	return unset;
}

/*
 * Platform globals the Windows Qualcomm drivers read by name. SOSI must stay
 * QWord-encoded: the chip info library scans the DSDT for it.
 */
static const struct{
	const char*name;
	uint64_t value;
	uint64_t(*resolve)(acpi_dt_context*context,uint64_t unset);
}globals[]={
	{"SOID",DSDT_UNSET_32,NULL},
	{"STOR",0xabcabcabULL,boot_device},
	{"SIDV",DSDT_UNSET_32,chip_version},
	{"SVMJ",0xffffULL,chip_version_major},
	{"SVMI",0xffffULL,chip_version_minor},
	{"SDFE",0xffffULL,chip_family},
	{"SIDM",DSDT_UNSET_64,NULL},
	{"SUFS",DSDT_UNSET_32,NULL},
	{"PUS3",DSDT_UNSET_32,NULL},
	{"SUS3",DSDT_UNSET_32,NULL},
	{"SIDT",DSDT_UNSET_32,NULL},
	{"SOSN",0xaaaaaaaabbbbbbbbULL,NULL},
	{"PLST",DSDT_UNSET_32,NULL},
	{"EMUL",DSDT_UNSET_32,NULL},
	{"SJTG",DSDT_UNSET_32,NULL},
	{"RMTB",0xaaaaaaaaULL,NULL},
	{"RMTX",0xbbbbbbbbULL,NULL},
	{"RFMB",0xccccccccULL,NULL},
	{"RFMS",0xddddddddULL,NULL},
	{"RFAB",0xeeeeeeeeULL,NULL},
	{"RFAS",0x77777777ULL,NULL},
	{"TCMA",0xdeadbeefULL,NULL},
	{"TCML",0xbeefdeadULL,NULL},
	{"SOSI",0xdeadbeefffffffffULL,socinfo_address},
	{"DPP0",0,NULL},
	{"CCST",0,NULL},
	{"HSFL",0,NULL},
	{"QUFN",0,NULL},
	{"PEPI",0,NULL},
};

static const struct{
	const char*name;
	const char*value;
}global_strings[]={
	{"PSUB","QCOM0000"},
	{"SIDS","000000000000000"},
	{"SFES","000000000000000"},
};

#define SYSTEM_OSC_UUID "0811b06e-4a27-44f9-8d60-3cbbc22e7b48"
#define SYSTEM_OSC_REVISION 1
#define SYSTEM_OSC_DWORD_CONTROL 1
#define SYSTEM_OSC_PCLPI (1U<<7)

static void common_begin(aml_bytes*scope,acpi_dt_context*context){
	for(size_t i=0;i<ARRAY_SIZE(global_strings);i++)aml_gen_name_string8(scope,global_strings[i].name,global_strings[i].value);
	for(size_t i=0;i<ARRAY_SIZE(globals);i++){
		if(globals[i].resolve)aml_gen_name_qword(scope,globals[i].name,globals[i].resolve(context,globals[i].value));
		else aml_gen_name_integer(scope,globals[i].name,globals[i].value);
	}
	/* Grant platform-coordinated LPI, which the processor containers use. */
	aml_gen_osc(scope,SYSTEM_OSC_UUID,SYSTEM_OSC_REVISION,SYSTEM_OSC_DWORD_CONTROL,SYSTEM_OSC_PCLPI);
}

const acpi_dt_driver acpi_dt_driver_common={
	.name="globals",
	.begin=common_begin,
};

void dsdt_add_tree_path(aml_bytes*device,const void*fdt,int node){
	char path[DSDT_MAX_TREE_PATH];
	if(fdt_get_path(fdt,node,path,sizeof(path))){
		acpi_dt_warn("%s has no path that fits in %zu characters",fdt_get_name(fdt,node,NULL),sizeof(path));
		return;
	}
	aml_gen_name_unicode(device,"_STR",path);
}

void dsdt_add_coherency(aml_bytes*device,const void*fdt,int node){
	aml_gen_name_integer(device,"_CCA",acpi_dt_is_coherent(fdt,node)?1:0);
}

void dsdt_add_dependencies(aml_bytes*device,const char*const*paths,size_t count){
	aml_bytes elements,value;
	aml_bytes_init(&elements);
	aml_bytes_init(&value);
	for(size_t i=0;i<count;i++)aml_gen_name_ref(&elements,paths[i]);
	aml_gen_package(&value,count,&elements);
	aml_gen_name_bytes(device,"_DEP",&value);
	aml_bytes_free(&value);
	aml_bytes_free(&elements);
}

void dsdt_add_dependency(aml_bytes*device,const char*path){
	dsdt_add_dependencies(device,&path,1);
}

/* compatible is a list a driver may bind on any entry of, so carry all. */
void dsdt_add_device_properties_full(
	aml_bytes*device,const void*fdt,int node,const aml_bytes*extra,size_t extra_count,
	const aml_bytes*children,size_t child_count
){
	aml_bytes names,list,pair,property,properties,elements,value,links;
	int length;
	size_t count=0;
	/* The tree's own list, without the upstream compatibles lent to a vendor node. */
	const char*compatible=fdt_getprop(fdt,node,"compatible",&length);
	if(!compatible||length<=0)return;
	aml_bytes_init(&names);
	for(int used=0;used<length;used+=(int)strlen(compatible+used)+1){
		aml_gen_string(&names,compatible+used);
		count++;
	}
	aml_bytes_init(&list);
	aml_gen_package(&list,count,&names);
	aml_bytes_free(&names);
	aml_bytes_init(&pair);
	aml_gen_string(&pair,"compatible");
	aml_bytes_append_bytes(&pair,&list);
	aml_bytes_free(&list);
	aml_bytes_init(&property);
	aml_gen_package(&property,2,&pair);
	aml_bytes_free(&pair);
	if(extra&&extra_count)aml_bytes_append_bytes(&property,extra);
	aml_bytes_init(&properties);
	aml_gen_package(&properties,1+extra_count,&property);
	aml_bytes_free(&property);
	aml_bytes_init(&elements);
	aml_gen_uuid(&elements,DSDT_DSD_UUID);
	aml_bytes_append_bytes(&elements,&properties);
	aml_bytes_free(&properties);
	if(children&&child_count){
		aml_gen_uuid(&elements,DSDT_HIERARCHY_UUID);
		aml_bytes_init(&links);
		aml_gen_package(&links,child_count,children);
		aml_bytes_append_bytes(&elements,&links);
		aml_bytes_free(&links);
	}
	aml_bytes_init(&value);
	aml_gen_package(&value,children&&child_count?4:2,&elements);
	aml_bytes_free(&elements);
	aml_gen_name_bytes(device,"_DSD",&value);
	aml_bytes_free(&value);
}

void dsdt_add_device_properties_ex(aml_bytes*device,const void*fdt,int node,const aml_bytes*extra,size_t extra_count){
	dsdt_add_device_properties_full(device,fdt,node,extra,extra_count,NULL,0);
}

static size_t child_properties(aml_bytes*members,const void*fdt,int node){
	size_t count=0;
	int property;
	if(dsdt_add_cells_property(members,fdt,node,"reg"))count++;
	fdt_for_each_property_offset(property,fdt,node){
		const char*name;
		if(!fdt_getprop_by_offset(fdt,property,&name,NULL))continue;
		if(!strcmp(name,"reg")||!strcmp(name,"phandle")||!strcmp(name,"linux,phandle"))continue;
		if(dsdt_add_tree_property(members,fdt,node,name))count++;
	}
	return count;
}

size_t dsdt_add_child_nodes(aml_bytes*device,aml_bytes*links,const void*fdt,int node){
	char name[5];
	size_t count=0;
	int child;
	fdt_for_each_subnode(child,fdt,node){
		aml_bytes members,package,elements,value,pair;
		if(!acpi_dt_is_enabled(fdt,child))continue;
		if(!dsdt_device_name(name,DSDT_CHILD_PREFIX,DSDT_CHILD_SHORT,count))break;
		aml_bytes_init(&members);
		size_t properties=child_properties(&members,fdt,child);
		if(!properties){
			acpi_dt_warn("%s has nothing that can be carried; not published",fdt_get_name(fdt,child,NULL));
			aml_bytes_free(&members);
			continue;
		}
		aml_bytes_init(&package);
		aml_gen_package(&package,properties,&members);
		aml_bytes_free(&members);
		aml_bytes_init(&elements);
		aml_gen_uuid(&elements,DSDT_DSD_UUID);
		aml_bytes_append_bytes(&elements,&package);
		aml_bytes_free(&package);
		aml_bytes_init(&value);
		aml_gen_package(&value,2,&elements);
		aml_bytes_free(&elements);
		aml_gen_name_bytes(device,name,&value);
		aml_bytes_free(&value);
		aml_bytes_init(&pair);
		aml_gen_string(&pair,fdt_get_name(fdt,child,NULL));
		aml_gen_name_ref(&pair,name);
		aml_gen_package(links,2,&pair);
		aml_bytes_free(&pair);
		count++;
	}
	return count;
}

void dsdt_add_device_properties(aml_bytes*device,const void*fdt,int node){
	aml_bytes extra;
	size_t count=0;
	int property;
	aml_bytes_init(&extra);
	if(dsdt_add_tree_property(&extra,fdt,node,"reg-names"))count++;
	if(dsdt_add_tree_property(&extra,fdt,node,"interrupt-names"))count++;
	fdt_for_each_property_offset(property,fdt,node){
		const char*name;
		if(!fdt_getprop_by_offset(fdt,property,&name,NULL)||name[0]!='#')continue;
		if(dsdt_add_tree_property(&extra,fdt,node,name))count++;
	}
	dsdt_add_device_properties_ex(device,fdt,node,&extra,count);
	aml_bytes_free(&extra);
}

bool dsdt_add_reference_property(aml_bytes*property,acpi_dt_context*context,int node,const char*name,const char*cells_name){
	aml_bytes members,list,pair;
	int length;
	size_t count=0;
	const uint32_t*cells=fdt_getprop(context->fdt,node,name,&length);
	if(!cells||length<(int)sizeof(uint32_t))return false;
	length/=(int)sizeof(uint32_t);
	aml_bytes_init(&members);
	for(int cursor=0;cursor<length;){
		int target=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(cells[cursor++]));
		uint64_t arguments=0;
		if(target>=0&&cells_name)acpi_dt_get_integer(context->fdt,target,cells_name,&arguments);
		const char*path=target>=0?acpi_namespace_lookup(&context->namespace,target):NULL;
		if(!path){
			acpi_dt_warn("%s's %s names a device these tables do not publish",fdt_get_name(context->fdt,node,NULL),name);
			aml_gen_integer(&members,0);
			count++;
			cursor+=(int)arguments;
			continue;
		}
		aml_gen_name_ref(&members,path);
		count++;
		for(uint64_t i=0;i<arguments&&cursor<length;i++,cursor++){
			aml_gen_integer(&members,fdt32_to_cpu(cells[cursor]));
			count++;
		}
	}
	if(!count){
		aml_bytes_free(&members);
		return false;
	}
	aml_bytes_init(&list);
	aml_gen_package(&list,count,&members);
	aml_bytes_free(&members);
	aml_bytes_init(&pair);
	aml_gen_string(&pair,name);
	aml_bytes_append_bytes(&pair,&list);
	aml_bytes_free(&list);
	aml_gen_package(property,2,&pair);
	aml_bytes_free(&pair);
	return true;
}

/* A plain cell list carries no phandle, so it means the same in both. */
bool dsdt_add_cells_property(aml_bytes*property,const void*fdt,int node,const char*name){
	aml_bytes members,package,pair;
	int length;
	const uint32_t*cells=fdt_getprop(fdt,node,name,&length);
	if(!cells||length<(int)sizeof(uint32_t))return false;
	size_t count=(size_t)length/sizeof(uint32_t);
	aml_bytes_init(&members);
	for(size_t i=0;i<count;i++)aml_gen_integer(&members,fdt32_to_cpu(cells[i]));
	aml_bytes_init(&package);
	aml_gen_package(&package,count,&members);
	aml_bytes_free(&members);
	aml_bytes_init(&pair);
	aml_gen_string(&pair,name);
	aml_bytes_append_bytes(&pair,&package);
	aml_bytes_free(&package);
	aml_gen_package(property,2,&pair);
	aml_bytes_free(&pair);
	return true;
}

/* How many strings a property holds, zero if it is not only strings. */
static size_t string_count(const char*value,int length){
	size_t count=0,since=0;
	if(length<2||value[length-1])return 0;
	for(int i=0;i<length;i++){
		if(!value[i]){
			if(!since)return 0;
			count++;
			since=0;
			continue;
		}
		if(value[i]<0x20||value[i]>0x7e)return 0;
		since++;
	}
	return count;
}

/*
 * Only shapes that say what they are on their own pass: strings, empty
 * (true), and '#' cell counts. Other cells may be phandles, which would
 * reference nothing once the tree is gone.
 */
bool dsdt_add_tree_property(aml_bytes*property,const void*fdt,int node,const char*name){
	aml_bytes pair,members,list;
	int length;
	const char*value=fdt_getprop(fdt,node,name,&length);
	if(!value||length<0)return false;
	size_t strings=string_count(value,length);
	aml_bytes_init(&pair);
	aml_gen_string(&pair,name);
	if(!length)aml_gen_integer(&pair,1);
	else if(strings==1)aml_gen_string(&pair,value);
	else if(strings>1){
		aml_bytes_init(&members);
		for(int used=0;used<length;used+=(int)strlen(value+used)+1)aml_gen_string(&members,value+used);
		aml_bytes_init(&list);
		aml_gen_package(&list,strings,&members);
		aml_bytes_free(&members);
		aml_bytes_append_bytes(&pair,&list);
		aml_bytes_free(&list);
	}else if(name[0]=='#'&&length==(int)sizeof(uint32_t)){
		uint32_t cell;
		memcpy(&cell,value,sizeof(cell));
		aml_gen_integer(&pair,fdt32_to_cpu(cell));
	}else{
		aml_bytes_free(&pair);
		return false;
	}
	aml_gen_package(property,2,&pair);
	aml_bytes_free(&pair);
	return true;
}

/*
 * A tree GPIO becomes a GpioIo in _CRS and a _DSD property naming it:
 * { <device>, <resource index>, <pin index>, <active low> }.
 */
bool dsdt_add_gpio_property(
	aml_bytes*resources,aml_bytes*property,acpi_dt_context*context,int node,
	const char*name,const char*self,size_t index
){
	aml_bytes members,package,pair;
	int length;
	const uint32_t*cells=fdt_getprop(context->fdt,node,name,&length);
	if(!cells||length<(int)(3*sizeof(uint32_t)))return false;
	int controller=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(cells[0]));
	const char*controller_path=acpi_namespace_lookup(&context->namespace,controller);
	if(!controller_path)return false;
	uint32_t pin=fdt32_to_cpu(cells[1]),flags=fdt32_to_cpu(cells[2]);
	if(pin>UINT16_MAX)return false;
	aml_gen_rd_gpio_io(resources,(uint16_t)pin,(flags&1)!=0,controller_path);
	aml_bytes_init(&members);
	aml_gen_name_ref(&members,self);
	aml_gen_integer(&members,index);
	aml_gen_integer(&members,0);
	aml_gen_integer(&members,(flags&1)!=0);
	aml_bytes_init(&package);
	aml_gen_package(&package,4,&members);
	aml_bytes_free(&members);
	aml_bytes_init(&pair);
	aml_gen_string(&pair,name);
	aml_bytes_append_bytes(&pair,&package);
	aml_bytes_free(&package);
	aml_gen_package(property,2,&pair);
	aml_bytes_free(&pair);
	return true;
}

/* PRP0001 means "look at _DSD's compatible"; _UID must differ per device. */
void dsdt_add_tree_hardware_id(aml_bytes*device,acpi_dt_context*context){
	aml_gen_name_string8(device,"_HID",DSDT_TREE_COMPATIBLE_ID);
	aml_gen_name_integer(device,"_UID",context->tree_hardware_ids++);
}

void dsdt_add_tree_only_status(aml_bytes*device){
	aml_bytes body,predicate,then,value;
	aml_bytes_init(&body);
	aml_bytes_init(&predicate);
	aml_bytes_init(&then);
	aml_bytes_init(&value);
	aml_gen_name_ref(&predicate,"\\_OSI");
	aml_gen_string(&predicate,DSDT_TREE_OSI_FEATURE);
	aml_gen_integer(&value,DSDT_TREE_STA_PRESENT);
	aml_gen_return(&then,&value);
	aml_gen_if_else(&body,&predicate,&then,NULL);
	aml_bytes_free(&value);
	aml_gen_integer(&value,DSDT_TREE_STA_ABSENT);
	aml_gen_return(&body,&value);
	aml_gen_method(device,"_STA",0,false,&body);
	aml_bytes_free(&value);
	aml_bytes_free(&then);
	aml_bytes_free(&predicate);
	aml_bytes_free(&body);
}

void dsdt_add_tree_compatible_id(aml_bytes*device){
	dsdt_add_compatible_ids(device,NULL);
}

/* _CID in preference order: a vendor id, then the tree-derived one. */
void dsdt_add_compatible_ids(aml_bytes*device,const char*first){
	aml_bytes elements,value;
	size_t count=1;
	aml_bytes_init(&elements);
	if(first){
		aml_gen_string(&elements,first);
		count++;
	}
	aml_gen_string(&elements,DSDT_TREE_COMPATIBLE_ID);
	aml_bytes_init(&value);
	aml_gen_package(&value,count,&elements);
	aml_gen_name_bytes(device,"_CID",&value);
	aml_bytes_free(&value);
	aml_bytes_free(&elements);
}

static const dsdt_serial_bus_part*serial_bus_part(const void*fdt,int root,const dsdt_serial_bus_part*parts,size_t count){
	if(root<0)return NULL;
	for(size_t i=0;i<count;i++)if(acpi_dt_compatible_contains(fdt,root,parts[i].part))return parts+i;
	return NULL;
}

static void dma_dependencies(aml_bytes*device,acpi_dt_context*context,int node){
	int length;
	const uint32_t*dmas=fdt_getprop(context->fdt,node,"dmas",&length);
	if(!dmas||length<=0||length%sizeof(uint32_t))return;
	size_t words=(size_t)length/sizeof(uint32_t),count=0;
	const char**paths=calloc(words,sizeof(*paths));
	if(!paths)return;
	bool valid=true;
	for(size_t position=0;position<words;){
		uint64_t cells;
		int provider=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(dmas[position++]));
		if(provider<0||acpi_dt_get_integer(context->fdt,provider,"#dma-cells",&cells)||cells>words-position){
			valid=false;
			break;
		}
		position+=(size_t)cells;
		const char*path=acpi_namespace_lookup(&context->namespace,provider);
		if(!path)continue;
		size_t i;
		for(i=0;i<count&&strcmp(paths[i],path);i++);
		if(i==count)paths[count++]=path;
	}
	if(valid&&count)dsdt_add_dependencies(device,paths,count);
	free(paths);
}

static void serial_bus_string(aml_bytes*device,const void*fdt,int node){
	int length;
	const uint32_t*dmas=fdt_getprop(fdt,node,"dmas",&length);
	size_t block;
	uint32_t engine;
	if(gpi_dma_engine(fdt,dmas,length,&block,&engine)){
		char text[24];
		snprintf(text,sizeof(text),"QUP_%u_SE_%u",(unsigned)block,engine);
		aml_gen_name_unicode(device,"_STR",text);
		return;
	}
	dsdt_add_tree_path(device,fdt,node);
}

bool dsdt_add_serial_bus_controller(
	aml_bytes*scope,acpi_dt_context*context,int node,size_t index,const char*prefix,
	const char*shorter,const dsdt_serial_bus_part*parts,size_t part_count
){
	aml_bytes device,resources;
	char name[5];
	const dsdt_serial_bus_part*part=serial_bus_part(context->fdt,fdt_path_offset(context->fdt,"/"),parts,part_count);
	if(!part)return false;
	aml_bytes_init(&resources);
	if(dsdt_add_dt_resources(&resources,context->fdt,node)){
		aml_bytes_free(&resources);
		return false;
	}
	if(!dsdt_device_name(name,prefix,shorter,index)){
		acpi_dt_warn("more than a hundred %s controllers; %s has no name",prefix,fdt_get_name(context->fdt,node,NULL));
		aml_bytes_free(&resources);
		return false;
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",part->hid);
	aml_gen_name_integer(&device,"_UID",index);
	aml_gen_name_integer(&device,"_STA",DSDT_SERIAL_BUS_STA_PRESENT);
	dsdt_add_coherency(&device,context->fdt,node);
	dsdt_add_compatible_ids(&device,part->cid);
	dma_dependencies(&device,context,node);
	dsdt_add_device_properties(&device,context->fdt,node);
	aml_gen_current_resources(&device,&resources);
	serial_bus_string(&device,context->fdt,node);
	aml_gen_device(scope,name,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,name);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
	return true;
}

void dsdt_report_serial_bus(const char*prefix,size_t found,size_t published){
	if(found==published){
		if(published)acpi_dt_info("%zu %s controllers",published,prefix);
		return;
	}
	acpi_dt_warn("%zu of %zu %s controllers not published; this part has no known _HID",found-published,found,prefix);
}

/* A rail number after a prefix, 0 when the name holds anything else. */
static uint32_t rpmh_rail_number(const char*name){
	uint32_t value=0;
	if(!*name)return 0;
	for(;*name>='0'&&*name<='9';name++)value=value*10+(uint32_t)(*name-'0');
	return *name?0:value;
}

static const struct{
	const char*resource;
	const char*kind;
}rpmh_rail_kinds[]={
	{"smp","smps"},
	{"ldo","ldo"},
	{"bob","bob"},
};

/*
 * Upstream names a rail by its node (ldo11) below a regulators node that
 * carries qcom,pmic-id. Downstream puts the consumer's regulator node below
 * one holding qcom,resource-name, the cmd-db name: ldob11, smpb2, bobb1.
 */
bool dsdt_rpmh_rail(const void*fdt,int regulator,dsdt_rpmh_rail_id*rail){
	int parent=acpi_dt_parent(fdt,regulator),length;
	const char*name;
	if(parent<0||!acpi_dt_is_enabled(fdt,parent))return false;
	if(acpi_dt_compatible_contains(fdt,parent,"-rpmh-regulators")){
		const char*pmic=fdt_getprop(fdt,parent,"qcom,pmic-id",&length);
		if(!pmic||length!=2||!(name=fdt_get_name(fdt,regulator,NULL)))return false;
		for(size_t i=0;i<ARRAY_SIZE(rpmh_rail_kinds);i++){
			size_t prefix=strlen(rpmh_rail_kinds[i].kind);
			if(strncmp(name,rpmh_rail_kinds[i].kind,prefix)||!(rail->index=rpmh_rail_number(name+prefix)))continue;
			rail->pmic=pmic[0];
			rail->kind=rpmh_rail_kinds[i].kind;
			return true;
		}
		return false;
	}
	if(!(name=fdt_getprop(fdt,parent,"qcom,resource-name",&length))||length<6||name[length-1])return false;
	for(size_t i=0;i<ARRAY_SIZE(rpmh_rail_kinds);i++){
		size_t prefix=strlen(rpmh_rail_kinds[i].resource);
		if(strncmp(name,rpmh_rail_kinds[i].resource,prefix)||name[prefix]<'a'||name[prefix]>'z')continue;
		if(!(rail->index=rpmh_rail_number(name+prefix+1)))return false;
		rail->pmic=name[prefix];
		rail->kind=rpmh_rail_kinds[i].kind;
		return true;
	}
	return false;
}

/* The initial mode in upstream RPMh numbering; downstream counts one higher, from a pass-through mode. */
bool dsdt_rpmh_initial_mode(const void*fdt,int regulator,uint64_t*mode){
	if(!acpi_dt_get_integer(fdt,regulator,"regulator-initial-mode",mode))return true;
	if(acpi_dt_get_integer(fdt,regulator,"qcom,init-mode",mode)||!*mode)return false;
	(*mode)--;
	return true;
}
