/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The framebuffer a downstream bootloader leaves lit, described for the boot console. */

#define TAG "dsi-splash"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<sys/types.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/of.h>
#include"../qcom-display.h"
#include"qcom-dsi-host.h"

#define SPLASH_LABEL "cont_splash_region"
#define SPLASH_SELECTION "msm_drm.dsi_display0="
#define SPLASH_DISABLE "display_no_firmware_fb"
#define SPLASH_TREE_SIZE 1024U
#define SPLASH_BYTES_PER_PIXEL 4U

static uint8_t splash_tree[SPLASH_TREE_SIZE] __attribute__((aligned(8)));
static fdt splash_fdt;
static bool splash_simplefb_warning;

static uint64_t splash_cells(const fdt32_t*cells,int count){
	uint64_t value=0;
	while(count--)value=(value<<32)|fdt32_to_cpu(*cells++);
	return value;
}

static bool splash_region(fdt tree,uint64_t*base,uint64_t*size){
	int parent=fdt_path_offset(tree,"/reserved-memory"),node,address_cells,size_cells,length;
	const char*label;
	const fdt32_t*reg;
	/*
	 * Entered from a running OS (kexec) rather than the bootloader: the
	 * splash region is stale and nothing scans out, so start cold.
	 */
	if(cmdline_lookup(SPLASH_DISABLE)>=0)return false;
	if(parent<0)return false;
	address_cells=fdt_address_cells(tree,parent);
	size_cells=fdt_size_cells(tree,parent);
	if(address_cells<1||address_cells>2||size_cells<1||size_cells>2)return false;
	fdt_for_each_subnode(node,tree,parent){
		label=fdt_getprop(tree,node,"label",&length);
		if(!label||length!=sizeof(SPLASH_LABEL)||memcmp(label,SPLASH_LABEL,sizeof(SPLASH_LABEL)))continue;
		reg=fdt_getprop(tree,node,"reg",&length);
		if(!reg||length<(address_cells+size_cells)*(int)sizeof(*reg))return false;
		*base=splash_cells(reg,address_cells);
		*size=splash_cells(reg+address_cells,size_cells);
		return *size>0;
	}
	return false;
}

/* The bootloader names the panel it lit by node name, as downstream Linux looks it up. */
static int splash_selected_panel(fdt tree,const char*cmdline){
	static const char*const properties[]={"qcom,dsi-panel","qcom,dsi-default-panel"};
	const char*name,*end,*label;
	const fdt32_t*phandle;
	int node,length;
	if(!cmdline||!(name=strstr(cmdline,SPLASH_SELECTION)))return -FDT_ERR_NOTFOUND;
	name+=strlen(SPLASH_SELECTION);
	for(end=name;*end&&*end!=':'&&*end!=' ';end++);
	if(end==name)return -FDT_ERR_NOTFOUND;
	for(node=fdt_node_offset_by_compatible(tree,-1,"qcom,dsi-display");node>=0;
	    node=fdt_node_offset_by_compatible(tree,node,"qcom,dsi-display")){
		label=fdt_getprop(tree,node,"label",&length);
		if(!label||length!=(int)(end-name)+1||label[length-1]||memcmp(label,name,(size_t)(end-name)))continue;
		for(unsigned i=0;i<ARRAY_SIZE(properties);i++)
			if((phandle=fdt_getprop(tree,node,properties[i],&length))&&length==(int)sizeof(*phandle))
				return fdt_node_offset_by_phandle(tree,fdt32_to_cpu(*phandle));
	}
	for(node=fdt_next_node(tree,-1,NULL);node>=0;node=fdt_next_node(tree,node,NULL)){
		const char*node_name=fdt_get_name(tree,node,NULL);
		if(node_name&&strlen(node_name)==(size_t)(end-name)&&!memcmp(node_name,name,(size_t)(end-name)))return node;
	}
	return -FDT_ERR_NOTFOUND;
}

static int splash_default_panel(fdt tree){
	static const char*const properties[]={"qcom,dsi-panel","qcom,dsi-default-panel"};
	int display=fdt_node_offset_by_compatible(tree,-1,"qcom,dsi-display");
	const fdt32_t*phandle;
	int length;
	for(;display>=0;display=fdt_node_offset_by_compatible(tree,display,"qcom,dsi-display")){
		if(!fdt_is_enabled(tree,display))continue;
		if(!fdt_getprop(tree,display,"qcom,dsi-display-active",NULL))continue;
		for(unsigned i=0;i<ARRAY_SIZE(properties);i++)
			if((phandle=fdt_getprop(tree,display,properties[i],&length))&&
			   length==(int)sizeof(*phandle))
				return fdt_node_offset_by_phandle(tree,fdt32_to_cpu(*phandle));
	}
	return -FDT_ERR_NOTFOUND;
}

static bool splash_u32(fdt tree,int node,const char*name,uint32_t*value){
	const fdt32_t*cell;
	int length;
	if(!(cell=fdt_getprop(tree,node,name,&length))||length!=(int)sizeof(*cell))return false;
	*value=fdt32_to_cpu(*cell);
	return true;
}

static void splash_simplefb_reject(fdt tree, int node, const char *condition)
{
	const char *name;

	if (splash_simplefb_warning)
		return;
	splash_simplefb_warning = true;
	name = fdt_get_name(tree, node, NULL);
	log_warn("simple-framebuffer %s rejected: %s", name ?: "?", condition);
}

/* A bootloader may describe the same lit scanout only as simple-framebuffer. */
static bool splash_simplefb(fdt tree, uint32_t *width, uint32_t *height, int *framebuffer)
{
	of_node node;
	of_phandle_args memory;
	const char *format;
	uint64_t base, size, required;
	uint32_t stride;
	int offset, length;

	if (!tree || !width || !height || !framebuffer)
		return false;
	*framebuffer = -1;
	for (offset = fdt_next_node(tree, -1, NULL); offset >= 0;
	     offset = fdt_next_node(tree, offset, NULL)) {
		if (fdt_node_check_compatible(tree, offset, "simple-framebuffer") ||
		    !fdt_is_enabled(tree, offset))
			continue;
		if (!splash_u32(tree, offset, "width", width) ||
		    !splash_u32(tree, offset, "height", height) ||
		    !*width || !*height || *width > UINT32_MAX / 4U) {
			splash_simplefb_reject(tree, offset, "invalid dimensions");
			continue;
		}
		format = fdt_getprop(tree, offset, "format", &length);
		if (!format || length <= 0 || format[length - 1] ||
		    (strcmp(format, "a8r8g8b8") && strcmp(format, "x8r8g8b8") &&
		     strcmp(format, "a8b8g8r8") && strcmp(format, "x8b8g8r8"))) {
			splash_simplefb_reject(tree, offset, "unsupported format");
			continue;
		}
		stride = *width * 4U;
		if (splash_u32(tree, offset, "stride", &stride) && stride < *width * 4U) {
			splash_simplefb_reject(tree, offset, "stride is smaller than width");
			continue;
		}
		if ((uint64_t)stride > UINT64_MAX / (uint64_t)*height) {
			splash_simplefb_reject(tree, offset, "stride and height overflow");
			continue;
		}
		required = (uint64_t)stride * (uint64_t)*height;
		base = size = 0;
		node = (of_node) { .fdt = &tree, .node = offset };
		length = of_parse_phandle_with_fixed_args(&node, "memory-region", 0, 0,
								 &memory);
		if (!length) {
			if (of_reserved_memory_claim(&memory.node) ||
			    of_address_to_resource(&memory.node, 0, &base, &size)) {
				splash_simplefb_reject(tree, offset, "invalid memory-region");
				continue;
			}
		} else if (length != ENOENT) {
			splash_simplefb_reject(tree, offset, "invalid memory-region reference");
			continue;
		} else if (of_get_reg(&node, 0, &base, &size)) {
			splash_simplefb_reject(tree, offset, "missing framebuffer aperture");
			continue;
		}
		if (!base || !size || size < required || base > UINT64_MAX - size) {
			splash_simplefb_reject(tree, offset, "framebuffer aperture is too small");
			continue;
		}
		*framebuffer = offset;
		return true;
	}
	return false;
}

/* Every timing of a panel shares its active area; one controller drives each slice of it. */
static bool splash_panel_size(fdt tree, int panel, uint32_t *width, uint32_t *height)
{
	int timings = fdt_subnode_offset(tree, panel, "qcom,mdss-dsi-display-timings");
	int timing, length;
	uint32_t controllers = 1;
	const fdt32_t *controller_list;

	if (timings < 0)
		return false;
	fdt_for_each_subnode(timing, tree, timings) {
		if (splash_u32(tree, timing, "qcom,mdss-dsi-panel-width", width) &&
		    splash_u32(tree, timing, "qcom,mdss-dsi-panel-height", height))
			break;
	}
	if (timing < 0 || !*width || !*height)
		return false;
	controller_list = fdt_getprop(tree, panel, "qcom,dsi-ctrl-num", &length);
	if (controller_list) {
		if (length < (int)sizeof(*controller_list) ||
		    length > 2 * (int)sizeof(*controller_list) ||
		    length % (int)sizeof(*controller_list))
			return false;
		controllers = (uint32_t)length / sizeof(*controller_list);
	}
	if (*width > UINT32_MAX / controllers / SPLASH_BYTES_PER_PIXEL)
		return false;
	*width *= controllers;
	return true;
}

static bool splash_panel_controller(fdt tree, int panel, uint32_t cell)
{
	const fdt32_t *controllers;
	int length;

	controllers = fdt_getprop(tree, panel, "qcom,dsi-ctrl-num", &length);
	if (!controllers)
		return true;
	if (length < (int)sizeof(*controllers) ||
	    length > 2 * (int)sizeof(*controllers) ||
	    length % sizeof(*controllers))
		return false;
	for (int i = 0; i < length / (int)sizeof(*controllers); i++)
		if (fdt32_to_cpu(controllers[i]) == cell)
			return true;
	return false;
}

static bool splash_panel_size_for_display(fdt tree, int panel, int display,
						  uint32_t *width, uint32_t *height)
{
	const fdt32_t *controllers;
	int length;

	if (!splash_panel_size(tree, panel, width, height))
		return false;
	controllers = fdt_getprop(tree, panel, "qcom,dsi-ctrl-num", &length);
	if (controllers)
		return true;
	controllers = fdt_getprop(tree, display, "qcom,dsi-ctrl", &length);
	if (!controllers || length < (int)sizeof(*controllers) ||
	    length > 2 * (int)sizeof(*controllers) ||
	    length % (int)sizeof(*controllers))
		return false;
	if (*width > UINT32_MAX / ((unsigned int)length / sizeof(*controllers)))
		return false;
	*width *= (unsigned int)length / sizeof(*controllers);
	return true;
}

uint32_t qcom_dsi_firmware_scanout_selected(device *dev, const char *cmdline)
{
	static const char *const properties[] = {
		"qcom,dsi-panel", "qcom,dsi-default-panel",
	};
	fdt tree = dev ? of_node_get_fdt(&dev->of) : NULL;
	const fdt32_t *references;
	const char *type;
	uint64_t base, size;
	uint32_t width = 0, height = 0, fb_width = 0, fb_height = 0;
	uint32_t mask = 0, cell;
	int panel, display, length, framebuffer = -1;
	bool selected, marker, simplefb;

	if (!tree)
		return 0;
	marker = splash_region(tree, &base, &size) && base && base <= UINT64_MAX - size;
	simplefb = splash_simplefb(tree, &fb_width, &fb_height, &framebuffer);
	if (!marker && !simplefb)
		return 0;
	panel = splash_selected_panel(tree, cmdline);
	selected = panel >= 0;
	if (panel < 0)
		panel = splash_default_panel(tree);
	if (panel < 0 || !fdt_is_enabled(tree, panel) ||
	    !splash_panel_size(tree, panel, &width, &height))
		return 0;
	if (marker && !simplefb &&
	    (uint64_t)width * SPLASH_BYTES_PER_PIXEL * height > size)
		return 0;
	if (marker && !simplefb) {
		type = fdt_getprop(tree, panel, "qcom,mdss-dsi-panel-type", &length);
		if (!type || length != sizeof("dsi_cmd_mode") ||
		    memcmp(type, "dsi_cmd_mode", sizeof("dsi_cmd_mode")))
			return 0;
	} else if (!marker) {
		type = fdt_getprop(tree, panel, "qcom,mdss-dsi-panel-type", &length);
		if (!type || length != sizeof("dsi_video_mode") ||
		    memcmp(type, "dsi_video_mode", sizeof("dsi_video_mode")))
			return 0;
	}
	for (display = fdt_node_offset_by_compatible(tree, -1, "qcom,dsi-display");
	     display >= 0;
	     display = fdt_node_offset_by_compatible(tree, display, "qcom,dsi-display")) {
		const char *selection = cmdline ? strstr(cmdline, SPLASH_SELECTION) : NULL;
		bool matches = selected && selection &&
			dsi_downstream_boot_panel_for(tree, display,
				selection + strlen(SPLASH_SELECTION)) == panel;
		uint32_t display_width = 0, display_height = 0;
		uint32_t interfaces = 0;

		if (!fdt_is_enabled(tree, display))
			continue;
		if (!selected && !fdt_getprop(tree, display, "qcom,dsi-display-active", NULL) &&
		    !simplefb)
			continue;
		for (unsigned int i = 0; !matches && i < ARRAY_SIZE(properties); i++) {
			references = fdt_getprop(tree, display, properties[i], &length);
			if (!references)
				continue;
			matches = length == (int)sizeof(*references) &&
				fdt_node_offset_by_phandle(tree, fdt32_to_cpu(*references)) ==
				panel;
			break;
		}
		if (!matches)
			continue;
		if (simplefb &&
		    (!splash_panel_size_for_display(tree, panel, display,
						    &display_width, &display_height) ||
			 display_width != fb_width || display_height != fb_height)) {
			splash_simplefb_reject(tree, framebuffer, "panel mode dimensions differ");
			continue;
		}
		references = fdt_getprop(tree, display, "qcom,mdp", &length);
		if (references) {
			if (length != (int)sizeof(*references) ||
			    fdt_node_offset_by_phandle(tree, fdt32_to_cpu(*references)) !=
			    dev->of.node)
				continue;
		} else if (fdt_parent_offset(tree, display) !=
			   fdt_parent_offset(tree, dev->of.node)) {
			continue;
		}
		references = fdt_getprop(tree, display, "qcom,dsi-ctrl", &length);
		if (!references || length < (int)sizeof(*references) ||
		    length > 2 * (int)sizeof(*references) ||
		    length % (int)sizeof(*references))
			continue;
		for (unsigned int i = 0; i < (unsigned int)length / sizeof(*references); i++) {
			int controller = fdt_node_offset_by_phandle(tree,
								fdt32_to_cpu(references[i]));

			if (controller < 0 || !fdt_is_enabled(tree, controller) ||
			    !splash_u32(tree, controller, "cell-index", &cell) || cell > 1U)
				return 0;
			if (!splash_panel_controller(tree, panel, cell))
				continue;
			if (interfaces & BIT(cell + 1U))
				return 0;
			interfaces |= BIT(cell + 1U);
		}
		if (!interfaces || (mask & interfaces))
			return 0;
		mask |= interfaces;
	}
	return mask;
}

uint32_t qcom_dsi_firmware_scanout(device*dev){
	return qcom_dsi_firmware_scanout_selected(dev,cmdline_get());
}

static fdt*splash_source(void){
	fdt tree=fdt_address;
	uint64_t base,size;
	uint32_t width=0,height=0,stride;
	fdt64_t reg[2];
	int panel,node,r;
	if(!tree||!splash_region(tree,&base,&size))return NULL;
	if((panel=splash_selected_panel(tree,cmdline_get()))<0&&(panel=splash_default_panel(tree))<0)return NULL;
	if(!splash_panel_size(tree,panel,&width,&height))return NULL;
	stride=width*SPLASH_BYTES_PER_PIXEL;
	if((uint64_t)stride*height>size){
		log_warn("splash %ux%u does not fit its %#"FMT_H64" byte region",width,height,size);
		return NULL;
	}
	reg[0]=cpu_to_fdt64(base),reg[1]=cpu_to_fdt64(size);
	if(fdt_create_empty_tree(splash_tree,sizeof(splash_tree))||
	   fdt_setprop_u32(splash_tree,0,"#address-cells",2)||fdt_setprop_u32(splash_tree,0,"#size-cells",2)||
	   (node=fdt_add_subnode(splash_tree,0,"framebuffer"))<0||
	   fdt_setprop_string(splash_tree,node,"compatible","simple-framebuffer")||
	   fdt_setprop(splash_tree,node,"reg",reg,sizeof(reg))||
	   fdt_setprop_u32(splash_tree,node,"width",width)||fdt_setprop_u32(splash_tree,node,"height",height)||
	   fdt_setprop_u32(splash_tree,node,"stride",stride)||fdt_setprop_string(splash_tree,node,"format","a8r8g8b8"))
		return NULL;
	log_info(
		"splash %ux%u at %#"FMT_H64" from %s",width,height,base,fdt_get_name(tree,panel,NULL)?:"?"
	);
	splash_fdt=splash_tree;
	r=dsi_splash_clock_init(&(of_node){.fdt=&fdt_address,.node=panel},cmdline_get(),&splash_fdt);
	if(r){
		log_warn("splash clock handoff unavailable: %s",strerror(r));
		return NULL;
	}
	return &splash_fdt;
}

REGISTER_FIRMWARE_DISPLAY_SOURCE(qcom_dsi_splash,splash_source);
