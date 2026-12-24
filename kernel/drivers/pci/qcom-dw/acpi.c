/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* PCIe host bridges (PCIx), their child devices and the QPPX power device. */

#include<kernel/soc/qcom/acpi.h>

#define PCIE_HID "PNP0A08"
#define PCIE_CID "PNP0A03"
#define PCIE_STA_PRESENT 0x0f

#define PCIE_OSC_UUID "33db4d5b-1ff7-401c-9657-7441c03dd766"
#define PCIE_OSC_REVISION 1
#define PCIE_OSC_DWORD_CONTROL 2
#define PCIE_OSC_GRANT 0

#define PCIE_RANGE_CHILD_CELLS 3

#define PCIE_SPACE_IO 1
#define PCIE_SPACE_MEMORY32 2
#define PCIE_SPACE_MEMORY64 3
#define PCIE_SPACE_PREFETCH (1U<<30)
#define PCIE_SPACE_TYPE(cell) (((cell)>>24)&0x3)

#define PCIE_PRT_ALL_FUNCTIONS 0xffff
#define PCIE_CHILD_DEVICE_MASK 0x0000f800
#define PCIE_MAX_RANGES 8
#define PCIE_MAX_ROUTES 32

#define PCIE_PEP_PATH "\\_SB.PEP0"
#define PCIE_QPPX_HID "QCOMF117"
#define PCIE_QPPX_ENDPOINT "pci17cb,"
#define PCIE_QPPX_PERST "reset-gpios"
#define PCIE_QPPX_VENDOR_PERST "perst-gpio"
#define PCIE_QPPX_STA_PRESENT 0x0f
#define PCIE_QPPX_POWER_NAME "P0RR"
#define PCIE_QPPX_POWER_PATH "\\_SB.P0RR"
#define PCIE_QPPX_PORT_POWER_NAME "R0RR"
#define PCIE_QPPX_PORT_POWER_PATH "\\_SB.R0RR"
#define PCIE_QPPX_PORT_NAME "RP1"
#define PCIE_QPPX_SYSTEM_LEVEL 5
#define PCIE_QPPX_S0W 4

static const char*const pcie_wcn_compatibles[]={
	"qcom,wcn7860-pmu",
	"qcom,wcn7850-pmu",
};

/* The vendor binding's names for the windows and legacy interrupts. */
static const struct{
	const char*name;
	const char*vendor;
}pcie_reg_names[]={
	{"dbi","dm_core"},
	{"config","conf"},
};

static const char*const pcie_vendor_intx[]={"int_a","int_b","int_c","int_d"};

static int pcie_reg(const void*fdt,int node,const char*name,uint64_t*base,uint64_t*size){
	if(!acpi_dt_get_reg_by_name(fdt,node,name,base,size))return 0;
	for(size_t i=0;i<ARRAY_SIZE(pcie_reg_names);i++)
		if(!strcmp(pcie_reg_names[i].name,name))return acpi_dt_get_reg_by_name(fdt,node,pcie_reg_names[i].vendor,base,size);
	return ENOENT;
}

static uint32_t pcie_eisa_id(const char*id){
	uint32_t vendor=0,product=0;
	for(size_t i=0;i<3;i++)vendor=(vendor<<5)|((uint32_t)(id[i]-'A'+1)&0x1f);
	for(size_t i=3;i<7;i++){
		product<<=4;
		if(id[i]>='0'&&id[i]<='9')product|=(uint32_t)(id[i]-'0');
		else product|=(uint32_t)(id[i]-'A'+10);
	}
	return (((vendor&0xff)<<8)|((vendor>>8)&0xff))|((((product&0xff)<<8)|((product>>8)&0xff))<<16);
}

static void pcie_memory_window(aml_bytes*resources,uint64_t base,uint64_t size,uint64_t translation,bool prefetchable){
	uint8_t type=AML_RD_MEMORY_READ_WRITE;
	if(prefetchable)type|=AML_RD_MEMORY_PREFETCHABLE;
	aml_gen_rd_qword_space(
		resources,AML_RD_SPACE_MEMORY,AML_RD_SPACE_PRODUCER|AML_RD_SPACE_MIN_FIXED|AML_RD_SPACE_MAX_FIXED,
		type,base,base+size-1,translation,size
	);
}

static int pcie_resources(aml_bytes*resources,const acpi_dt_context*context,int node,const acpi_dt_pcie_bridge*bridge){
	const void*fdt=context->fdt;
	size_t count=0;
	int length;
	aml_gen_rd_word_space(
		resources,AML_RD_SPACE_BUS,AML_RD_SPACE_PRODUCER|AML_RD_SPACE_MIN_FIXED|AML_RD_SPACE_MAX_FIXED,0,
		(uint16_t)bridge->first_bus,(uint16_t)bridge->last_bus,0,(uint16_t)(bridge->last_bus-bridge->first_bus+1)
	);
	if(bridge->from_firmware){
		if(bridge->memory_size)pcie_memory_window(resources,bridge->memory_base,bridge->memory_size,0,false);
		if(bridge->prefetch_size)pcie_memory_window(resources,bridge->prefetch_base,bridge->prefetch_size,0,true);
		return 0;
	}
	int parent=acpi_dt_parent(fdt,node);
	if(parent<0)return ENOENT;
	int address_cells=fdt_address_cells(fdt,parent);
	/* The bridge's own #size-cells, as the reference reads it. */
	int size_cells=fdt_size_cells(fdt,node);
	if(address_cells<1||size_cells<1)return ENOTSUP;
	const uint32_t*ranges=fdt_getprop(fdt,node,"ranges",&length);
	if(!ranges){
		acpi_dt_warn("%s forwards no windows",fdt_get_name(fdt,node,NULL));
		return 0;
	}
	length/=(int)sizeof(uint32_t);
	int entry=PCIE_RANGE_CHILD_CELLS+address_cells+size_cells;
	for(int cursor=0;cursor+entry<=length;cursor+=entry){
		if(count>=PCIE_MAX_RANGES)break;
		uint32_t space=fdt32_to_cpu(ranges[cursor]);
		uint64_t child=acpi_dt_read_cells(&ranges[cursor+1],2);
		uint64_t target=acpi_dt_read_cells(&ranges[cursor+PCIE_RANGE_CHILD_CELLS],address_cells);
		uint64_t size=acpi_dt_read_cells(&ranges[cursor+PCIE_RANGE_CHILD_CELLS+address_cells],size_cells);
		if(!size)continue;
		switch(PCIE_SPACE_TYPE(space)){
			case PCIE_SPACE_IO:
				/*
				 * Not published: a producer claiming the tree's whole I/O window
				 * collides with the I/O the platform already owns, the bridge
				 * fails arbitration and nothing behind it starts.
				 */
				acpi_dt_info("%s forwards an I/O window; not published",fdt_get_name(fdt,node,NULL));
				continue;
			case PCIE_SPACE_MEMORY32:
			case PCIE_SPACE_MEMORY64:
				break;
			default:
				continue;
		}
		pcie_memory_window(resources,child,size,target-child,(space&PCIE_SPACE_PREFETCH)!=0);
		count++;
	}
	return 0;
}

static void pcie_routing_table(aml_bytes*device,const acpi_dt_context*context,int node){
	const void*fdt=context->fdt;
	aml_bytes entries,entry;
	uint32_t device_mask=0,gsi;
	uint64_t cells;
	size_t count=0;
	int length,step=0;
	const uint32_t*map=fdt_getprop(fdt,node,"interrupt-map",&length);
	aml_bytes_init(&entries);
	if(!map){
		/* The vendor binding names INTA..INTD among the bridge's own interrupts, the same for every device. */
		for(size_t pin=0;pin<ARRAY_SIZE(pcie_vendor_intx);pin++){
			int index=fdt_stringlist_search(fdt,node,"interrupt-names",pcie_vendor_intx[pin]);
			if(index<0||acpi_dt_get_interrupt(fdt,node,(size_t)index,&gsi,NULL))continue;
			aml_bytes_init(&entry);
			aml_gen_integer(&entry,PCIE_PRT_ALL_FUNCTIONS);
			aml_gen_integer(&entry,pin);
			aml_gen_integer(&entry,0);
			aml_gen_integer(&entry,gsi);
			aml_gen_package(&entries,4,&entry);
			aml_bytes_free(&entry);
			count++;
		}
		length=0;
	}
	length/=(int)sizeof(uint32_t);
	const uint32_t*mask=fdt_getprop(fdt,node,"interrupt-map-mask",NULL);
	if(mask)device_mask=fdt32_to_cpu(mask[0]);
	for(int cursor=0;cursor<length;cursor+=step){
		if(cursor+PCIE_RANGE_CHILD_CELLS+1+1>length)break;
		int controller=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(map[cursor+PCIE_RANGE_CHILD_CELLS+1]));
		if(controller<0)break;
		int address_cells=fdt_address_cells(fdt,controller);
		int interrupt_cells=0;
		if(!acpi_dt_get_integer(fdt,controller,"#interrupt-cells",&cells))interrupt_cells=(int)cells;
		if(address_cells<0||interrupt_cells<=0)break;
		step=PCIE_RANGE_CHILD_CELLS+1+1+address_cells+interrupt_cells;
		if(cursor+step>length||count>=PCIE_MAX_ROUTES)break;
		uint32_t pin=fdt32_to_cpu(map[cursor+PCIE_RANGE_CHILD_CELLS]);
		if(!pin)break;
		pin--;
		uint32_t address=PCIE_PRT_ALL_FUNCTIONS;
		if(device_mask&PCIE_CHILD_DEVICE_MASK)address|=((fdt32_to_cpu(map[cursor])&PCIE_CHILD_DEVICE_MASK)>>11)<<16;
		if(acpi_dt_resolve_interrupt(
			fdt,controller,&map[cursor+PCIE_RANGE_CHILD_CELLS+1+1+address_cells],interrupt_cells,&gsi,NULL
		))continue;
		aml_bytes_init(&entry);
		aml_gen_integer(&entry,address);
		aml_gen_integer(&entry,pin);
		aml_gen_integer(&entry,0);
		aml_gen_integer(&entry,gsi);
		aml_gen_package(&entries,4,&entry);
		aml_bytes_free(&entry);
		count++;
	}
	if(count){
		aml_bytes_init(&entry);
		aml_gen_package(&entry,count,&entries);
		aml_gen_name_bytes(device,"_PRT",&entry);
		aml_bytes_free(&entry);
	}
	aml_bytes_free(&entries);
	acpi_dt_info("%u routes",(unsigned)count);
}

/* A NULL or failing hook is firmware without the PCIe protocol. */
static size_t pcie_firmware_bridges(const acpi_dt_context*context,acpi_dt_pcie_root*roots){
	const acpi_dt_services*services=&context->services;
	size_t count;
	if(!services->pcie_bridges||services->pcie_bridges(services->context,roots,ACPI_PCIE_MAX,&count)){
		acpi_dt_warn("no PCIe firmware protocol");
		return 0;
	}
	return count>ACPI_PCIE_MAX?ACPI_PCIE_MAX:count;
}

static bool pcie_qcppx_layout(const void*fdt,int node,uint64_t*dbi){
	uint64_t config,config_size,base,size;
	if(pcie_reg(fdt,node,"config",&config,&config_size))return false;
	if(pcie_reg(fdt,node,"dbi",&base,&size))return false;
	if(config_size!=PCIE_BYTES_PER_BUS||config!=base+PCIE_BYTES_PER_BUS)return false;
	*dbi=base;
	return true;
}

/* The vendor binding leaves the endpoint bare and names the bridge from the WLAN node, by its cell-index. */
static bool pcie_vendor_wlan(const void*fdt,int bridge){
	uint64_t index,root;
	if(acpi_dt_get_integer(fdt,bridge,"cell-index",&index))return false;
	for(int node=fdt_next_node(fdt,-1,NULL);node>=0;node=fdt_next_node(fdt,node,NULL))
		if(fdt_getprop(fdt,node,"qcom,wlan",NULL)&&acpi_dt_is_enabled(fdt,node)&&
			!acpi_dt_get_integer(fdt,node,"qcom,wlan-rc-num",&root)&&root==index)return true;
	return false;
}

int pcie_qcppx_root_port(const void*fdt,int bridge){
	int port,endpoint;
	bool vendor=pcie_vendor_wlan(fdt,bridge);
	fdt_for_each_subnode(port,fdt,bridge){
		if(!acpi_dt_is_enabled(fdt,port))continue;
		fdt_for_each_subnode(endpoint,fdt,port){
			if(!acpi_dt_is_enabled(fdt,endpoint))continue;
			const char*compatible=fdt_getprop(fdt,endpoint,"compatible",NULL);
			if(compatible&&!strncmp(compatible,PCIE_QPPX_ENDPOINT,strlen(PCIE_QPPX_ENDPOINT)))return port;
			if(vendor&&!compatible)return port;
		}
	}
	return -1;
}

int pcie_wcn_pmu(const void*fdt){
	for(size_t i=0;i<ARRAY_SIZE(pcie_wcn_compatibles);i++){
		int node=acpi_dt_find_compatible(fdt,pcie_wcn_compatibles[i]);
		if(node>=0&&acpi_dt_is_enabled(fdt,node))return node;
	}
	return -1;
}

int pcie_qcppx_bridge(const void*fdt){
	uint64_t dbi,domain;
	for(int node=fdt_next_node(fdt,-1,NULL);node>=0;node=fdt_next_node(fdt,node,NULL)){
		if(!acpi_dt_is_pci_host_bridge(fdt,node)||!acpi_dt_is_enabled(fdt,node))continue;
		if(acpi_dt_get_integer(fdt,node,"linux,pci-domain",&domain)||domain)continue;
		if(!pcie_qcppx_layout(fdt,node,&dbi))continue;
		if(pcie_qcppx_root_port(fdt,node)<0)continue;
		return node;
	}
	return -1;
}

static void pcie_bridge_from_tree(const void*fdt,size_t ordinal,acpi_dt_pcie_bridge*bridge){
	uint64_t base,size,domain;
	int length,node=bridge->node;
	bridge->segment=(uint32_t)ordinal;
	if(!acpi_dt_get_integer(fdt,node,"linux,pci-domain",&domain))bridge->segment=(uint32_t)domain;
	const uint32_t*bus_range=fdt_getprop(fdt,node,"bus-range",&length);
	if(bus_range&&length==(int)(2*sizeof(uint32_t))){
		bridge->first_bus=fdt32_to_cpu(bus_range[0]);
		bridge->last_bus=fdt32_to_cpu(bus_range[1]);
	}
	if(pcie_reg(fdt,node,"config",&base,&size))return;
	if(pcie_qcppx_bridge(fdt)==node&&pcie_qcppx_layout(fdt,node,&base)){
		bridge->ecam=base;
		bridge->last_bus=bridge->first_bus+1;
		bridge->powered=true;
		acpi_dt_info(
			"%s is powered by %s; ECAM is the DBI 0x%llx, buses %u..%u",
			fdt_get_name(fdt,node,NULL),PCIE_QPPX_PATH,(unsigned long long)base,bridge->first_bus,bridge->last_bus
		);
		return;
	}
	if(size<=PCIE_BYTES_PER_BUS){
		acpi_dt_warn(
			"%s has a %llu-byte config window, which is a translation aperture rather than ECAM; no MCFG entry",
			fdt_get_name(fdt,node,NULL),(unsigned long long)size
		);
		return;
	}
	bridge->ecam=base;
	if(!bus_range)bridge->last_bus=(uint32_t)(size/PCIE_BYTES_PER_BUS-1);
}

static void pcie_resolve(const acpi_dt_context*context,acpi_dt_pcie*pcie){
	const void*fdt=context->fdt;
	acpi_dt_pcie_root roots[ACPI_PCIE_MAX];
	int qcppx=pcie_qcppx_bridge(fdt);
	/* A bridge QPPX owns is described from the tree; firmware is asked only about the others. */
	size_t count=pcie->count==1&&pcie->entries[0].node==qcppx?0:pcie_firmware_bridges(context,roots);
	for(size_t i=0;i<pcie->count;i++){
		acpi_dt_pcie_bridge*bridge=&pcie->entries[i];
		/* The next OS's QPPX owns this bridge whoever trained its link, as
		 * the platform firmware describes it. */
		if(bridge->node==qcppx){
			pcie_bridge_from_tree(fdt,i,bridge);
			continue;
		}
		/* The tree is only the fallback: its warnings would misreport a
		 * bridge whose owner describes it. */
		if(count!=pcie->count){
			pcie_bridge_from_tree(fdt,i,bridge);
			acpi_dt_warn(
				"%s described from the tree: firmware offers %u root bridges, the tree has %u.  "
				"Segment %u, ECAM 0x%llx, buses %u..%u are the tree's answers, and an OS that finds no "
				"devices behind this bridge was told where configuration space is by the wrong owner",
				fdt_get_name(fdt,bridge->node,NULL),(unsigned)count,(unsigned)pcie->count,
				bridge->segment,(unsigned long long)bridge->ecam,bridge->first_bus,bridge->last_bus
			);
			continue;
		}
		bridge->segment=roots[i].segment;
		bridge->ecam=roots[i].ecam;
		bridge->first_bus=roots[i].first_bus;
		bridge->last_bus=roots[i].bus_count?roots[i].first_bus+roots[i].bus_count-1:roots[i].first_bus;
		bridge->memory_base=roots[i].memory_base;
		bridge->memory_size=roots[i].memory_size;
		bridge->prefetch_base=roots[i].prefetch_base;
		bridge->prefetch_size=roots[i].prefetch_size;
		bridge->from_firmware=true;
		acpi_dt_info(
			"%s is segment %u, ECAM 0x%llx, buses %u..%u, memory 0x%llx+0x%llx",
			fdt_get_name(fdt,bridge->node,NULL),bridge->segment,(unsigned long long)bridge->ecam,
			bridge->first_bus,bridge->last_bus,(unsigned long long)bridge->memory_base,
			(unsigned long long)bridge->memory_size
		);
	}
}

/*
 * Devices below the host bridge. Config space says what a PCI device is, so
 * each is named by _ADR alone; the same nesting gives what only the board
 * knows (PHY wiring, GPIO functions) somewhere to hang as fwnode properties.
 */
#define PCIE_CHILD_NAME_LENGTH 5
#define PCIE_MAX_CHILD_DEPTH 8
#define PCIE_ADDRESS_DEVICE_SHIFT 11
#define PCIE_ADDRESS_DEVICE_MASK 0x1f
#define PCIE_ADDRESS_FUNCTION_SHIFT 8
#define PCIE_ADDRESS_FUNCTION_MASK 0x07
#define PCIE_ADR_DEVICE_SHIFT 16

/* The tree's own shape, meaningless in ACPI or already in config space. */
static const char*const pcie_skip_properties[]={
	"reg",
	"compatible",
	"device_type",
	"ranges",
	"dma-ranges",
	"bus-range",
	"phandle",
	"status",
	"name",
};

static bool pcie_skip_property(const char*name){
	for(size_t i=0;i<ARRAY_SIZE(pcie_skip_properties);i++)if(!strcmp(name,pcie_skip_properties[i]))return true;
	return false;
}

static bool pcie_child_address(const void*fdt,int node,uint32_t*adr,char*name){
	static const char hex[]="0123456789ABCDEF";
	int length;
	const uint32_t*reg=fdt_getprop(fdt,node,"reg",&length);
	if(!reg||length<(int)sizeof(uint32_t))return false;
	uint32_t high=fdt32_to_cpu(reg[0]);
	uint32_t device=(high>>PCIE_ADDRESS_DEVICE_SHIFT)&PCIE_ADDRESS_DEVICE_MASK;
	uint32_t function=(high>>PCIE_ADDRESS_FUNCTION_SHIFT)&PCIE_ADDRESS_FUNCTION_MASK;
	*adr=(device<<PCIE_ADR_DEVICE_SHIFT)|function;
	name[0]='D';
	name[1]=hex[(device>>4)&0xf];
	name[2]=hex[device&0xf];
	name[3]=hex[function];
	name[4]=0;
	return true;
}

static void pcie_child_properties(aml_bytes*device,const void*fdt,int node){
	aml_bytes extra;
	const char*name;
	size_t count=0;
	int property;
	aml_bytes_init(&extra);
	fdt_for_each_property_offset(property,fdt,node){
		if(!fdt_getprop_by_offset(fdt,property,&name,NULL)||pcie_skip_property(name))continue;
		if(dsdt_add_tree_property(&extra,fdt,node,name))count++;
	}
	dsdt_add_device_properties_ex(device,fdt,node,&extra,count);
	aml_bytes_free(&extra);
}

static void pcie_add_power_references(aml_bytes*device,const char*path,bool reset){
	static const char*const names[]={"_PR0","_PR3","_PRR"};
	aml_bytes element,value;
	for(size_t i=0;i<(reset?ARRAY_SIZE(names):ARRAY_SIZE(names)-1);i++){
		aml_bytes_init(&element);
		aml_gen_name_ref(&element,path);
		aml_bytes_init(&value);
		aml_gen_package(&value,1,&element);
		aml_gen_name_bytes(device,names[i],&value);
		aml_bytes_free(&value);
		aml_bytes_free(&element);
	}
}

static void pcie_write_children(aml_bytes*scope,const acpi_dt_context*context,int parent,size_t depth,bool powered);

static void pcie_write_child(aml_bytes*scope,const acpi_dt_context*context,int node,size_t depth,bool powered){
	const void*fdt=context->fdt;
	aml_bytes device;
	char name[PCIE_CHILD_NAME_LENGTH];
	uint32_t adr;
	if(!acpi_dt_is_enabled(fdt,node)||!pcie_child_address(fdt,node,&adr,name))return;
	bool port=powered&&!depth;
	if(port)strcpy(name,PCIE_QPPX_PORT_NAME);
	aml_bytes_init(&device);
	aml_gen_name_integer(&device,"_ADR",adr);
	if(port){
		pcie_add_power_references(&device,PCIE_QPPX_PORT_POWER_PATH,true);
		aml_gen_name_integer(&device,"_S0W",PCIE_QPPX_S0W);
	}
	pcie_child_properties(&device,fdt,node);
	dsdt_add_tree_path(&device,fdt,node);
	pcie_write_children(&device,context,node,depth+1,false);
	aml_gen_device(scope,name,&device);
	acpi_dt_info("%s is _ADR 0x%08x",fdt_get_name(fdt,node,NULL),adr);
	aml_bytes_free(&device);
}

static void pcie_write_children(aml_bytes*scope,const acpi_dt_context*context,int parent,size_t depth,bool powered){
	int node;
	if(depth>=PCIE_MAX_CHILD_DEPTH)return;
	fdt_for_each_subnode(node,context->fdt,parent)pcie_write_child(scope,context,node,depth,powered);
}

static void pcie_add_method(aml_bytes*body,const char*name,const aml_bytes*value){
	aml_bytes code;
	aml_bytes_init(&code);
	if(value)aml_gen_return(&code,value);
	aml_gen_method(body,name,0,false,&code);
	aml_bytes_free(&code);
}

static void pcie_write_power_resource(aml_bytes*scope,const char*name,bool reset){
	aml_bytes body,value;
	aml_bytes_init(&body);
	aml_bytes_init(&value);
	aml_gen_integer(&value,0);
	pcie_add_method(&body,"_STA",&value);
	aml_bytes_free(&value);
	pcie_add_method(&body,"_ON",NULL);
	pcie_add_method(&body,"_OFF",NULL);
	if(reset)pcie_add_method(&body,"_RST",NULL);
	aml_gen_power_resource(scope,name,PCIE_QPPX_SYSTEM_LEVEL,0,&body);
	aml_bytes_free(&body);
}

static void pcie_write_qcppx(aml_bytes*scope,const acpi_dt_context*context,const acpi_dt_pcie_bridge*bridge){
	const void*fdt=context->fdt;
	aml_bytes device,resources,element,valid;
	const uint32_t*cells=NULL;
	const char*controller=NULL;
	int port=pcie_qcppx_root_port(fdt,bridge->node);
	if(port>=0)cells=acpi_dt_gpio_cells(fdt,port,PCIE_QPPX_PERST,NULL);
	/* The vendor binding keeps PERST on the bridge. */
	if(!cells)cells=acpi_dt_gpio_cells(fdt,bridge->node,PCIE_QPPX_PERST,PCIE_QPPX_VENDOR_PERST);
	if(cells){
		int gpio=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(cells[0]));
		if(gpio>=0)controller=acpi_namespace_lookup(&context->namespace,gpio);
	}
	if(!controller||fdt32_to_cpu(cells[1])>UINT16_MAX){
		acpi_dt_error("%s has no published PERST line; %s not published",fdt_get_name(fdt,bridge->node,NULL),PCIE_QPPX_PATH);
		return;
	}
	pcie_write_power_resource(scope,PCIE_QPPX_POWER_NAME,false);
	pcie_write_power_resource(scope,PCIE_QPPX_PORT_POWER_NAME,true);
	aml_bytes_init(&resources);
	aml_gen_rd_gpio_io(&resources,(uint16_t)fdt32_to_cpu(cells[1]),false,controller);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(fdt,PCIE_QPPX_HID).text);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_CCA",0);
	aml_gen_name_integer(&device,"_STA",PCIE_QPPX_STA_PRESENT);
	dsdt_add_dependency(&device,controller);
	aml_gen_current_resources(&device,&resources);
	aml_bytes_init(&element);
	aml_gen_integer(&element,1);
	aml_bytes_init(&valid);
	aml_gen_package(&valid,1,&element);
	pcie_add_method(&device,"_QPG",&valid);
	aml_gen_device(scope,PCIE_QPPX_NAME,&device);
	acpi_dt_info(
		"%s drives %s, PERST %s pin %u",
		PCIE_QPPX_PATH,fdt_get_name(fdt,bridge->node,NULL),controller,fdt32_to_cpu(cells[1])
	);
	aml_bytes_free(&valid);
	aml_bytes_free(&element);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static void pcie_write_device(aml_bytes*scope,acpi_dt_context*context,const acpi_dt_pcie_bridge*bridge){
	const void*fdt=context->fdt;
	aml_bytes device,resources;
	char name[5];
	aml_bytes_init(&resources);
	if(pcie_resources(&resources,context,bridge->node,bridge)){
		acpi_dt_error("%s cannot be described; not published",fdt_get_name(fdt,bridge->node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	if(!dsdt_device_name(name,"PCI","PC",bridge->segment)){
		acpi_dt_error("segment %u has no four-character name",bridge->segment);
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_integer(&device,"_HID",pcie_eisa_id(PCIE_HID));
	aml_gen_name_integer(&device,"_CID",pcie_eisa_id(PCIE_CID));
	aml_gen_name_integer(&device,"_UID",bridge->segment);
	aml_gen_name_integer(&device,"_SEG",bridge->segment);
	aml_gen_name_integer(&device,"_BBN",bridge->first_bus);
	aml_gen_name_integer(&device,"_CCA",bridge->coherent?1:0);
	aml_gen_name_integer(&device,"_STA",PCIE_STA_PRESENT);
	dsdt_add_tree_path(&device,fdt,bridge->node);
	pcie_routing_table(&device,context,bridge->node);
	aml_gen_current_resources(&device,&resources);
	aml_gen_osc(&device,PCIE_OSC_UUID,PCIE_OSC_REVISION,PCIE_OSC_DWORD_CONTROL,PCIE_OSC_GRANT);
	if(bridge->powered){
		static const char*const dependencies[]={PCIE_PEP_PATH,PCIE_QPPX_PATH};
		dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
		pcie_add_power_references(&device,PCIE_QPPX_POWER_PATH,false);
		aml_gen_name_integer(&device,"_S0W",PCIE_QPPX_S0W);
	}
	pcie_write_children(&device,context,bridge->node,0,bridge->powered);
	aml_gen_device(scope,name,&device);
	acpi_namespace_record(&context->namespace,bridge->node,DSDT_SYSTEM_BUS,name);
	if(bridge->powered)pcie_write_qcppx(scope,context,bridge);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static void pcie_begin(aml_bytes*scope,acpi_dt_context*context){
	(void)scope;
	context->pcie.count=0;
}

static void pcie_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	(void)scope;
	(void)index;
	if(!acpi_dt_is_pci_host_bridge(context->fdt,node)||context->pcie.count>=ACPI_PCIE_MAX)return;
	acpi_dt_pcie_bridge*bridge=&context->pcie.entries[context->pcie.count++];
	memset(bridge,0,sizeof(*bridge));
	bridge->node=node;
	bridge->coherent=acpi_dt_is_coherent(context->fdt,node);
}

static void pcie_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	(void)claimed;
	if(!context->pcie.count)return;
	pcie_resolve(context,&context->pcie);
	for(size_t i=0;i<context->pcie.count;i++)pcie_write_device(scope,context,&context->pcie.entries[i]);
}


const driver_acpi_ops qcom_pcie_acpi={
	.dt_order=ACPI_DT_PCIE,
	.dt_begin=pcie_begin,
	.dt_describe=pcie_add,
	.dt_end=pcie_end,
};
