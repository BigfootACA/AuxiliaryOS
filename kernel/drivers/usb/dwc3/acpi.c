/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* DWC3 USB controllers: role-switch (URSn) or host-only xHCI (XHCn). */

#include<kernel/soc/qcom/acpi.h>
#include<stdio.h>

#define USB_ROLE_SWITCH_HID "QCOM0D8B"
#define USB_ROLE_SWITCH_CID "PNP0CA1"
#define USB_ROLE_SWITCH_CID2 "QCOMFFE1"
#define USB_XHCI_HID "PNP0D10"
#define USB_HOST_NAME "USB0"
#define USB_FUNCTION_NAME "UFN0"
#define USB_CORE_INTERRUPT "dwc_usb3"
#define USB_VENDOR_GLUE "qcom,dwc-usb3-msm"
#define USB_VENDOR_GLUE_WINDOW "core_base"
#define USB_HUB_NAME "RHUB"
#define USB_PORT_NAME "PRT1"
#define USB_SUPER_SPEED_PORT_NAME "PRT2"
#define USB_S0_WAKE_D3HOT 3
#define USB_STA_PRESENT 0x0f
#define USB_MAX 16

#define PLD_SIZE 20
#define PLD_REVISION 2
#define PLD_IGNORE_COLOR (1U<<7)
#define PLD_USER_VISIBLE (1U<<0)
#define PLD_PANEL(panel) ((uint32_t)(panel)<<3)
#define PLD_VERTICAL(position) ((uint32_t)(position)<<6)
#define PLD_HORIZONTAL(position) ((uint32_t)(position)<<8)
#define PLD_SHAPE(shape) ((uint32_t)(shape)<<10)
#define PLD_PANEL_BACK 5
#define PLD_VERTICAL_CENTER 1
#define PLD_HORIZONTAL_LEFT 0
#define PLD_SHAPE_VERTICAL_RECTANGLE 3
#define PLD_OFFSET_UNSPECIFIED 0xffffU

#define UPC_CONNECTABLE 1
#define UPC_TYPE_C_USB2_SS_SWITCH 0x09

/* The revision 2 _PLD buffer as its five little-endian DWORDs. */
static const uint32_t usb_port_location[PLD_SIZE/4]={
	PLD_REVISION|PLD_IGNORE_COLOR,
	0,
	PLD_USER_VISIBLE|PLD_PANEL(PLD_PANEL_BACK)|PLD_VERTICAL(PLD_VERTICAL_CENTER)|
		PLD_HORIZONTAL(PLD_HORIZONTAL_LEFT)|PLD_SHAPE(PLD_SHAPE_VERTICAL_RECTANGLE),
	0,
	PLD_OFFSET_UNSPECIFIED|PLD_OFFSET_UNSPECIFIED<<16,
};

void usb_add_port_capabilities(aml_bytes*port){
	aml_bytes elements,value;
	uint8_t location[PLD_SIZE];
	aml_bytes_init(&elements);
	aml_gen_integer(&elements,UPC_CONNECTABLE);
	aml_gen_integer(&elements,UPC_TYPE_C_USB2_SS_SWITCH);
	aml_gen_integer(&elements,0);
	aml_gen_integer(&elements,0);
	aml_bytes_init(&value);
	aml_gen_package(&value,4,&elements);
	aml_gen_name_bytes(port,"_UPC",&value);
	aml_bytes_free(&value);
	aml_bytes_free(&elements);
	for(size_t i=0;i<PLD_SIZE;i++)location[i]=(uint8_t)(usb_port_location[i/4]>>(8*(i%4)));
	aml_bytes_init(&elements);
	aml_gen_buffer(&elements,location,sizeof(location));
	aml_bytes_init(&value);
	aml_gen_package(&value,1,&elements);
	aml_gen_name_bytes(port,"_PLD",&value);
	aml_bytes_free(&value);
	aml_bytes_free(&elements);
}

static bool usb_has_super_speed(const void*fdt,int node){
	int length;
	const char*speed=fdt_getprop(fdt,node,"maximum-speed",&length);
	if(speed&&length>0)return !strncmp(speed,"super-speed",strlen("super-speed"));
	if(fdt_getprop(fdt,node,"phy-names",NULL))return fdt_stringlist_search(fdt,node,"phy-names","usb3-phy")>=0;
	const fdt32_t*phys=fdt_getprop(fdt,node,"usb-phy",&length);
	return phys&&length>=(int)(2*sizeof(*phys));
}

static void usb_add_root_port(aml_bytes*hub,const char*name,uint64_t address){
	aml_bytes port;
	aml_bytes_init(&port);
	aml_gen_name_integer(&port,"_ADR",address);
	usb_add_port_capabilities(&port);
	aml_gen_device(hub,name,&port);
	aml_bytes_free(&port);
}

static void usb_add_root_hub(aml_bytes*device,bool super_speed){
	aml_bytes hub;
	aml_bytes_init(&hub);
	aml_gen_name_integer(&hub,"_ADR",0);
	usb_add_root_port(&hub,USB_PORT_NAME,1);
	if(super_speed)usb_add_root_port(&hub,USB_SUPER_SPEED_PORT_NAME,2);
	aml_gen_device(device,USB_HUB_NAME,&hub);
	aml_bytes_free(&hub);
}

static void usb_add_compatible_ids(aml_bytes*device){
	aml_bytes elements,value;
	aml_bytes_init(&elements);
	aml_gen_string(&elements,USB_ROLE_SWITCH_CID);
	aml_gen_string(&elements,USB_ROLE_SWITCH_CID2);
	aml_bytes_init(&value);
	aml_gen_package(&value,2,&elements);
	aml_gen_name_bytes(device,"_CID",&value);
	aml_bytes_free(&value);
	aml_bytes_free(&elements);
}

#define DBG2_PORT_TYPE_VENDOR 0x8003
#define DBG2_PORT_SUBTYPE_VENDOR 0x5143
#define DBG2_VENDOR_BLOCK_SIZE 0x1000

/*
 * Qualcomm's ACPI_DEBUG_DEVICE_OEM_DATA_V3. The High Speed profiles come
 * first (KDNET busparams=1 picks the first after the UART), SuperSpeed after.
 */
typedef struct __attribute__((packed)) usb_debug_fixup{
	uint8_t base_address_register;
	uint8_t phase;
	uint16_t reserved;
	uint32_t offset;
	uint32_t and_value;
	uint32_t or_value;
}usb_debug_fixup;

typedef struct __attribute__((packed)) usb_debug_oem_data{
	uint16_t controller_type;
	uint16_t reserved;
	uint32_t signature;
	uint32_t write_count;
	usb_debug_fixup fixups[8];
	uint8_t usb_core;
	uint8_t reserved1;
	uint16_t reserved2;
	uint32_t core_signature;
}usb_debug_oem_data;

_Static_assert(sizeof(usb_debug_oem_data)==148,"USB debug OEM data is 148 bytes");

/* Synopsys function controller, 'FIX2' fixups, 'USBC' core. */
#define USB_DEBUG_HEADER .controller_type=5,.signature=0x46495832,.write_count=3,.core_signature=0x55534243
#define USB_DEBUG_HIGH_SPEED { \
	{0,2,0,0xc700,0xfffffff8,0},          /* HS device speed. */ \
	{0,2,0,0xf8810,0,0x10100000},         /* ULPI VBUS valid. */ \
	{0,2,0,0xf88b4,0,0x00000deb},         /* Debugger awareness. */ \
}
#define USB_DEBUG_SUPER_SPEED { \
	{0,2,0,0xc704,0xffffe1ff,0},          /* Disable U1/U2. */ \
	{0,1,0,0xf8810,0,0x10100000},         /* VBUS valid after reset. */ \
	{0,2,0,0xf88b4,0,0x00000deb}, \
}

static const usb_debug_oem_data usb_debug_modern[]={
	{USB_DEBUG_HEADER,.fixups=USB_DEBUG_HIGH_SPEED,.usb_core=0},
	{USB_DEBUG_HEADER,.fixups=USB_DEBUG_HIGH_SPEED,.usb_core=1},
	{USB_DEBUG_HEADER,.fixups=USB_DEBUG_SUPER_SPEED,.usb_core=0},
	{USB_DEBUG_HEADER,.fixups=USB_DEBUG_SUPER_SPEED,.usb_core=1},
};

static const usb_debug_oem_data usb_debug_legacy[] = {
	{.controller_type = 5, .signature = 0x46495832, .write_count = 2,
	 .fixups = {{0, 2, 0, 0xc700, 0xfffffff8, 0},
		    {0, 2, 0, 0xf8810, 0, 0x10100000}}, .core_signature = 0x55534243},
	{.controller_type = 5, .signature = 0x46495832, .write_count = 2,
	 .fixups = {{0, 2, 0, 0xc700, 0xfffffff8, 0},
		    {0, 2, 0, 0xf8810, 0, 0x10100000}}, .usb_core = 1,
	 .core_signature = 0x55534243},
};

static bool usb_is_controller(const void *fdt, int node);
static bool usb_is_wrapper(const void *fdt, int node);

/* The profile the provider of the controller's core clock names, if any. */
static const usb_debug_oem_data *usb_debug_declared(const void *fdt, int wrapper)
{
	int length, clock_index, cursor = 0;
	const usb_debug_oem_data *profiles = NULL;
	const uint32_t *clocks;

	clock_index = fdt_stringlist_search(fdt, wrapper, "clock-names", "core");
	if (clock_index < 0)
		clock_index = fdt_stringlist_search(fdt, wrapper, "clock-names", "core_clk");
	if (clock_index < 0)
		return NULL;
	clocks = fdt_getprop(fdt, wrapper, "clocks", &length);
	if (!clocks || length < 4)
		return NULL;
	for (int index = 0; index <= clock_index && cursor < length / 4; index++) {
		int controller = acpi_dt_node_by_phandle(fdt, fdt32_to_cpu(clocks[cursor++]));
		uint64_t cells;

		if (controller < 0 ||
		    acpi_dt_get_integer(fdt, controller, "#clock-cells", &cells) ||
		    cells > (unsigned int)(length / 4 - cursor))
			return NULL;
		if (index == clock_index && cells == 1) {
			if (fdt_stringlist_search(fdt, controller,
				"qcom,usb-debug-profile", "legacy") == 0) {
				profiles = usb_debug_legacy;
			} else if (fdt_stringlist_search(fdt, controller,
				"qcom,usb-debug-profile", "modern") == 0) {
				profiles = usb_debug_modern;
			}
		}
		cursor += (int)cells;
	}
	return profiles;
}

/* Whether a PHY of the controller is an eUSB2 one, by "phys" or "usb-phy". */
static bool usb_debug_has_eusb2(const void *fdt, int node)
{
	static const char *const names[] = { "phys", "usb-phy" };

	for (size_t i = 0; i < ARRAY_SIZE(names); i++) {
		int length, cursor = 0;
		const uint32_t *phys = fdt_getprop(fdt, node, names[i], &length);

		while (phys && cursor < length / 4) {
			int phy = acpi_dt_node_by_phandle(fdt, fdt32_to_cpu(phys[cursor++]));
			uint64_t cells = 0;

			if (phy < 0)
				break;
			if (acpi_dt_compatible_contains(fdt, phy, "eusb2"))
				return true;
			/* Only "phys" carries arguments after each phandle. */
			if (i == 0 && acpi_dt_get_integer(fdt, phy, "#phy-cells", &cells))
				break;
			if (cells > (unsigned int)(length / 4 - cursor))
				break;
			cursor += (int)cells;
		}
	}
	return false;
}

/* Qualcomm numbers its DWC3 cores by address; a disabled one keeps its number. */
static bool usb_debug_core_by_address(const void *fdt, int node, uint64_t *core_id)
{
	uint64_t own, base, size;
	int other;

	if (acpi_dt_get_reg(fdt, node, 0, &own, &size))
		return false;
	*core_id = 0;
	for (other = fdt_next_node(fdt, -1, NULL); other >= 0;
	     other = fdt_next_node(fdt, other, NULL)) {
		if (!acpi_dt_compatible_contains(fdt, other, "dwc3") ||
		    usb_is_wrapper(fdt, other) ||
		    acpi_dt_get_reg(fdt, other, 0, &base, &size))
			continue;
		if (base < own)
			(*core_id)++;
	}
	return true;
}

/*
 * A device tree made for Linux names no profile. The modern fixups belong to
 * the generation whose USB 2 PHY is an eUSB2 one, which it does describe.
 */
static const usb_debug_oem_data *usb_debug_profile(const void *fdt, int node,
						       unsigned int *core)
{
	int wrapper = acpi_dt_parent(fdt, node);
	const usb_debug_oem_data *profiles;
	uint64_t core_id;

	if (wrapper < 0 || !fdt_node_check_compatible(fdt, node, "qcom,snps-dwc3"))
		wrapper = node;
	profiles = usb_debug_declared(fdt, wrapper);
	if (!profiles && acpi_dt_compatible_contains(fdt, wrapper, "qcom,") &&
	    (usb_debug_has_eusb2(fdt, node) || usb_debug_has_eusb2(fdt, wrapper)))
		profiles = usb_debug_modern;
	if (!profiles)
		return NULL;
	if (acpi_dt_get_integer(fdt, node, "usb-core-id", &core_id) &&
	    (wrapper == node || acpi_dt_get_integer(fdt, wrapper,
		"usb-core-id", &core_id)) &&
	    !usb_debug_core_by_address(fdt, node, &core_id))
		return NULL;
	if (core_id >= 2)
		return NULL;
	*core = (unsigned int)core_id;
	return profiles;
}

#define USB_DSM_HOST_UUID "ce2ee385-00e6-48cb-9f05-2edb927c4899"
#define USB_DSM_UFN_UUID_20 "fe56cfeb-49d5-4378-a8a2-2978dbe54ad2"
#define USB_DSM_UFN_UUID_39 "18de299f-9476-4fc9-b43b-8aeb713ed751"

static int usb_nodes[USB_MAX];
static size_t usb_count;
static size_t usb_claimed;

static const char*const usb_compatible[]={"dwc3","xhci",NULL};

static bool usb_is_controller(const void*fdt,int node){
	for(size_t i=0;usb_compatible[i];i++)if(acpi_dt_compatible_contains(fdt,node,usb_compatible[i]))return true;
	return false;
}

static void usb_begin(aml_bytes*scope,acpi_dt_context*context){
	usb_count=0;
	usb_claimed=0;
}

typedef struct usb_dsm_case{
	const char*uuid;
	const aml_dsm_function*functions;
	size_t function_count;
}usb_dsm_case;

/* Function 0 answers only revision 0 with the full bitmap. */
static void usb_dsm_function_dispatch(aml_bytes*body,const aml_dsm_function*functions,size_t count){
	static const uint8_t function_zero_only[]={0x01};
	for(size_t function=0;function<count;function++){
		aml_bytes arg,index,number,predicate,value,statement;
		aml_bytes_init(&arg);
		aml_bytes_init(&index);
		aml_bytes_init(&number);
		aml_bytes_init(&predicate);
		aml_bytes_init(&value);
		aml_bytes_init(&statement);
		aml_gen_arg(&arg,2);
		aml_gen_to_integer(&index,&arg);
		aml_gen_integer(&number,functions[function].function);
		aml_gen_equal(&predicate,&index,&number);
		if(!functions[function].function&&functions[function].kind==AML_DSM_RETURN_BUFFER){
			aml_bytes revision,zero,revision_predicate,then,otherwise;
			aml_bytes_init(&revision);
			aml_bytes_init(&zero);
			aml_bytes_init(&revision_predicate);
			aml_bytes_init(&then);
			aml_bytes_init(&otherwise);
			aml_bytes_free(&arg);
			aml_bytes_init(&arg);
			aml_gen_arg(&arg,1);
			aml_gen_to_integer(&revision,&arg);
			aml_gen_integer(&zero,0);
			aml_gen_equal(&revision_predicate,&revision,&zero);
			aml_gen_buffer(&value,functions[function].bytes,functions[function].size);
			aml_gen_return(&then,&value);
			aml_bytes_free(&value);
			aml_bytes_init(&value);
			aml_gen_buffer(&value,function_zero_only,sizeof(function_zero_only));
			aml_gen_return(&otherwise,&value);
			aml_gen_if_else(&statement,&revision_predicate,&then,&otherwise);
			aml_bytes_free(&revision);
			aml_bytes_free(&zero);
			aml_bytes_free(&revision_predicate);
			aml_bytes_free(&then);
			aml_bytes_free(&otherwise);
		}else{
			if(functions[function].kind==AML_DSM_RETURN_BUFFER)aml_gen_buffer(&value,functions[function].bytes,functions[function].size);
			else aml_gen_integer(&value,functions[function].value);
			aml_gen_return(&statement,&value);
		}
		aml_gen_if_else(body,&predicate,&statement,NULL);
		aml_bytes_free(&arg);
		aml_bytes_free(&index);
		aml_bytes_free(&number);
		aml_bytes_free(&predicate);
		aml_bytes_free(&value);
		aml_bytes_free(&statement);
	}
}

static void usb_add_dsm(aml_bytes*device,const usb_dsm_case*cases,size_t case_count){
	static const uint8_t unsupported[]={0x00};
	aml_bytes body,value;
	aml_bytes_init(&body);
	for(size_t i=0;i<case_count;i++){
		aml_bytes arg0,uuid,predicate,matched;
		aml_bytes_init(&arg0);
		aml_bytes_init(&uuid);
		aml_bytes_init(&predicate);
		aml_bytes_init(&matched);
		aml_gen_arg(&arg0,0);
		aml_gen_uuid(&uuid,cases[i].uuid);
		aml_gen_equal(&predicate,&arg0,&uuid);
		usb_dsm_function_dispatch(&matched,cases[i].functions,cases[i].function_count);
		aml_gen_if_else(&body,&predicate,&matched,NULL);
		aml_bytes_free(&arg0);
		aml_bytes_free(&uuid);
		aml_bytes_free(&predicate);
		aml_bytes_free(&matched);
	}
	aml_bytes_init(&value);
	aml_gen_buffer(&value,unsupported,sizeof(unsupported));
	aml_gen_return(&body,&value);
	aml_bytes_free(&value);
	aml_gen_method(device,"_DSM",4,true,&body);
	aml_bytes_free(&body);
}

static void usb_add_dsm_methods(aml_bytes*device,bool function_role){
	static const uint8_t host_bitmap[]={0x1d};
	static const uint8_t ufn_bitmap[]={0x03};
	static const aml_dsm_function host_functions[]={
		{.function=0,.kind=AML_DSM_RETURN_BUFFER,.bytes=host_bitmap,.size=sizeof(host_bitmap)},
		{.function=2,.kind=AML_DSM_RETURN_INTEGER,.value=0},
		{.function=3,.kind=AML_DSM_RETURN_INTEGER,.value=0},
		{.function=4,.kind=AML_DSM_RETURN_INTEGER,.value=2},
	};
	static const aml_dsm_function ufn_functions_20[]={
		{.function=0,.kind=AML_DSM_RETURN_BUFFER,.bytes=ufn_bitmap,.size=sizeof(ufn_bitmap)},
		{.function=1,.kind=AML_DSM_RETURN_INTEGER,.value=0x20},
	};
	static const aml_dsm_function ufn_functions_39[]={
		{.function=0,.kind=AML_DSM_RETURN_BUFFER,.bytes=ufn_bitmap,.size=sizeof(ufn_bitmap)},
		{.function=1,.kind=AML_DSM_RETURN_INTEGER,.value=0x39},
	};
	static const usb_dsm_case host_cases[]={
		{USB_DSM_HOST_UUID,host_functions,ARRAY_SIZE(host_functions)},
	};
	static const usb_dsm_case ufn_cases[]={
		{USB_DSM_UFN_UUID_20,ufn_functions_20,ARRAY_SIZE(ufn_functions_20)},
		{USB_DSM_UFN_UUID_39,ufn_functions_39,ARRAY_SIZE(ufn_functions_39)},
	};
	if(function_role)usb_add_dsm(device,ufn_cases,ARRAY_SIZE(ufn_cases));
	else usb_add_dsm(device,host_cases,ARRAY_SIZE(host_cases));
}

static void usb_add_return_method(aml_bytes*device,const char*name,const char*path){
	aml_bytes body,value;
	aml_bytes_init(&body);
	aml_bytes_init(&value);
	aml_gen_name_ref(&value,path);
	aml_gen_return(&body,&value);
	aml_gen_method(device,name,0,false,&body);
	aml_bytes_free(&value);
	aml_bytes_free(&body);
}

static void usb_add_role_methods(aml_bytes*device,bool function_role){
	aml_bytes body,value,elements,source,target;
	if(!function_role){
		aml_bytes_init(&body);
		aml_bytes_init(&value);
		aml_gen_integer(&value,USB_STA_PRESENT);
		aml_gen_return(&body,&value);
		aml_gen_method(device,"_STA",0,false,&body);
		aml_bytes_free(&value);
		aml_bytes_free(&body);
		aml_bytes_init(&body);
		aml_bytes_init(&source);
		aml_bytes_init(&target);
		aml_gen_arg(&source,0);
		aml_gen_name_ref(&target,"\\_SB.DPP0");
		aml_gen_store(&body,&source,&target);
		aml_gen_method(device,"DPM0",1,false,&body);
		aml_bytes_free(&source);
		aml_bytes_free(&target);
		aml_bytes_free(&body);
		usb_add_return_method(device,"CCVL","\\_SB.CCST");
		usb_add_return_method(device,"HSEN","\\_SB.HSFL");
	}else usb_add_return_method(device,"CCVL","\\_SB.CCST");
	usb_add_dsm_methods(device,function_role);
	aml_bytes_init(&body);
	aml_bytes_init(&elements);
	aml_bytes_init(&value);
	aml_gen_package(&value,0,&elements);
	aml_gen_return(&body,&value);
	aml_gen_method(device,"PHYC",0,false,&body);
	aml_bytes_free(&elements);
	aml_bytes_free(&value);
	aml_bytes_free(&body);
}

/* The vendor glue around the controller, which holds the wrapper's registers and its PHY interrupts. */
static int usb_glue(const void*fdt,int node){
	int parent=acpi_dt_parent(fdt,node);
	return parent>=0&&!fdt_node_check_compatible(fdt,parent,USB_VENDOR_GLUE)?parent:-1;
}

/* An interrupt by name on the controller, else on its glue, where the vendor binding suffixes it _irq. */
static bool usb_named_interrupt(const void*fdt,int node,int glue,const char*name,uint32_t*gsi){
	char vendor[32];
	int index=fdt_stringlist_search(fdt,node,"interrupt-names",name);
	if(index>=0)return !acpi_dt_get_interrupt(fdt,node,(size_t)index,gsi,NULL);
	/* The vendor controller names none of its own; its one interrupt is the core's. */
	if(!strcmp(name,USB_CORE_INTERRUPT)&&!fdt_getprop(fdt,node,"interrupt-names",NULL))return !acpi_dt_get_interrupt(fdt,node,0,gsi,NULL);
	if(glue<0)return false;
	snprintf(vendor,sizeof(vendor),"%s_irq",name);
	if((index=fdt_stringlist_search(fdt,glue,"interrupt-names",name))<0)index=fdt_stringlist_search(fdt,glue,"interrupt-names",vendor);
	return index>=0&&!acpi_dt_get_interrupt(fdt,glue,(size_t)index,gsi,NULL);
}

/*
 * The core, the power event, then the PHY wake lines; all but the core are
 * wake sources and the DP, DM and SS PHY lines are edge. The function role
 * takes the first two.
 */
static int usb_add_role_interrupts(aml_bytes*resources,const void*fdt,int node,bool function_role){
	static const struct{
		const char*name;
		bool edge;
	}named[]={
		{USB_CORE_INTERRUPT,false},
		{"pwr_event",false},
		{"hs_phy_irq",false},
		{"dp_hs_phy_irq",true},
		{"dm_hs_phy_irq",true},
		{"ss_phy_irq",true},
	};
	size_t count=0,limit=function_role?2:16;
	int glue=usb_glue(fdt,node);
	uint32_t gsi;
	if(!fdt_getprop(fdt,node,"interrupt-names",NULL)&&glue<0){
		for(size_t i=0;i<limit;i++){
			if(acpi_dt_get_interrupt(fdt,node,i,&gsi,NULL))break;
			uint8_t flags=AML_RD_INT_CONSUMER|AML_RD_INT_SHARED;
			if(i)flags|=AML_RD_INT_WAKE_CAPABLE;
			if(!function_role&&i>=3)flags|=AML_RD_INT_EDGE;
			aml_gen_rd_interrupt(resources,flags,&gsi,1);
			count++;
		}
		return count?0:ENOENT;
	}
	for(size_t i=0;i<ARRAY_SIZE(named)&&i<limit;i++){
		uint8_t flags=AML_RD_INT_CONSUMER|AML_RD_INT_SHARED;
		if(!usb_named_interrupt(fdt,node,glue,named[i].name,&gsi))continue;
		if(i)flags|=AML_RD_INT_WAKE_CAPABLE;
		if(!function_role&&named[i].edge)flags|=AML_RD_INT_EDGE;
		aml_gen_rd_interrupt(resources,flags,&gsi,1);
		count++;
	}
	return count?0:ENOENT;
}

/* Behind a vendor glue the controller's own window stops short of the wrapper registers the glue maps. */
static int usb_add_registers(aml_bytes*resources,const void*fdt,int node){
	uint64_t base,size,core;
	int glue=usb_glue(fdt,node);
	if(glue>=0&&!acpi_dt_get_reg_by_name(fdt,glue,USB_VENDOR_GLUE_WINDOW,&base,&size)&&!acpi_dt_get_reg(fdt,node,0,&core,NULL)&&
		core>=base&&base+size<=UINT32_MAX){
		aml_gen_rd_memory32_fixed(resources,true,(uint32_t)base,(uint32_t)size);
		return 0;
	}
	return dsdt_add_registers(resources,fdt,node);
}

static void usb_add_role(aml_bytes*device,const char*name,uint64_t address,bool function_role,const aml_bytes*interrupts,bool super_speed){
	aml_bytes role;
	aml_bytes_init(&role);
	aml_gen_name_integer(&role,"_ADR",address);
	aml_gen_name_integer(&role,"_S0W",USB_S0_WAKE_D3HOT);
	usb_add_role_methods(&role,function_role);
	aml_gen_current_resources(&role,interrupts);
	usb_add_root_hub(&role,super_speed);
	aml_gen_device(device,name,&role);
	aml_bytes_free(&role);
}

static bool usb_is_wrapper(const void *fdt, int node);

static void usb_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	/* Legacy glue is represented by its child controller. */
	if(!fdt_node_check_compatible(context->fdt,node,USB_VENDOR_GLUE))return;
	if (usb_is_wrapper(context->fdt, node))
		return;
	index=usb_claimed++;
	aml_bytes device,registers,host_interrupts,function_interrupts;
	char name[5];
	aml_bytes_init(&registers);
	if(usb_add_registers(&registers,context->fdt,node)){
		acpi_dt_error("%s has no register window; not published",fdt_get_name(context->fdt,node,NULL));
		aml_bytes_free(&registers);
		return;
	}
	aml_bytes_init(&host_interrupts);
	aml_bytes_init(&function_interrupts);
	usb_add_role_interrupts(&host_interrupts,context->fdt,node,false);
	usb_add_role_interrupts(&function_interrupts,context->fdt,node,true);
	int length;
	const char*mode=fdt_getprop(context->fdt,node,"dr_mode",&length);
	bool host = mode && length == (int)sizeof("host") && !memcmp(mode, "host", sizeof("host"));
	bool role_switch = !host ||
		fdt_getprop(context->fdt, node, "usb-role-switch", NULL) != NULL;
	aml_bytes_init(&device);
	if(role_switch){
		aml_gen_name_string8(&device,"_HID",USB_ROLE_SWITCH_HID);
		usb_add_compatible_ids(&device);
	}else aml_gen_name_string8(&device,"_HID",USB_XHCI_HID);
	aml_gen_name_integer(&device,"_UID",index);
	dsdt_add_coherency(&device,context->fdt,node);
	aml_gen_name_integer(&device,"_STA",USB_STA_PRESENT);
	if(role_switch){
		aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
		aml_gen_current_resources(&device,&registers);
		bool super_speed=usb_has_super_speed(context->fdt,node);
		usb_add_role(&device,USB_HOST_NAME,0,false,&host_interrupts,super_speed);
		usb_add_role(&device,USB_FUNCTION_NAME,1,true,&function_interrupts,super_speed);
	}else{
		aml_bytes_append_bytes(&registers,&host_interrupts);
		aml_gen_current_resources(&device,&registers);
	}
	if(!dsdt_device_name(name,role_switch?"URS":"XHC",role_switch?"UR":"XH",index)){
		acpi_dt_error("instance %zu has no four-character name",index);
		aml_bytes_free(&device);
		aml_bytes_free(&registers);
		aml_bytes_free(&host_interrupts);
		aml_bytes_free(&function_interrupts);
		return;
	}
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,name,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,name);
	acpi_dt_info("%s is %s (%s)",name,role_switch?USB_ROLE_SWITCH_HID:USB_XHCI_HID,fdt_get_name(context->fdt,node,NULL));
	aml_bytes_free(&device);
	aml_bytes_free(&registers);
	aml_bytes_free(&host_interrupts);
	aml_bytes_free(&function_interrupts);
	if(usb_count<USB_MAX)usb_nodes[usb_count++]=node;
}

/* A glue node whose child is the controller is not a debug port itself. */
static bool usb_is_wrapper(const void*fdt,int node){
	int child;
	fdt_for_each_subnode(child,fdt,node)if(usb_is_controller(fdt,child))return true;
	return false;
}

static void usb_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	acpi_dt_dbg2_port port,super_speed[USB_MAX];
	size_t super_speed_count=0;
	if(usb_claimed>USB_MAX)acpi_dt_warn("%zu USB controllers; only the first %u are debug ports",usb_claimed,USB_MAX);
	for(size_t i=0;i<usb_count;i++){
		uint64_t base,size;
		int node=usb_nodes[i];
		unsigned int core = 2;
		const usb_debug_oem_data *profiles = usb_debug_profile(context->fdt, node, &core);
		int speed_length;
		const char *speed = fdt_getprop(context->fdt, node, "maximum-speed", &speed_length);
		bool super_speed_capable = !speed ||
			(speed_length >= (int)sizeof("super-speed") &&
			 !strncmp(speed, "super-speed", sizeof("super-speed") - 1));
		if(usb_is_wrapper(context->fdt,node))continue;
		if(acpi_dt_get_reg(context->fdt,node,0,&base,&size)){
			acpi_dt_warn("%s has no reg; not recorded as a debug port",fdt_get_name(context->fdt,node,NULL));
			continue;
		}
		memset(&port,0,sizeof(port));
		port.type=DBG2_PORT_TYPE_VENDOR;
		port.subtype=DBG2_PORT_SUBTYPE_VENDOR;
		port.windows=2;
		port.base[0]=base;
		port.size[0]=(uint32_t)size;
		port.base[1]=base;
		port.size[1]=DBG2_VENDOR_BLOCK_SIZE;
		if (profiles) {
			port.size[0]=0x000fffff;
			port.oem_data = &profiles[core];
			port.oem_size=sizeof(usb_debug_oem_data);
		}
		port.name=acpi_namespace_lookup(&context->namespace,node);
		if(!port.name)port.name=DBG2_NO_NAMESPACE_OBJECT;
		acpi_dt_dbg2_record(&context->dbg2,&port);
		if (profiles == usb_debug_modern && super_speed_capable) {
			super_speed[super_speed_count]=port;
			super_speed[super_speed_count++].oem_data = &usb_debug_modern[2 + core];
		}
	}
	for(size_t i=0;i<super_speed_count;i++)acpi_dt_dbg2_record(&context->dbg2,super_speed+i);
}

const driver_acpi_ops dwc3_acpi={
	.dt_order=ACPI_DT_USB,
	.dt_begin=usb_begin,
	.dt_describe=usb_add,
	.dt_end=usb_end,
};
