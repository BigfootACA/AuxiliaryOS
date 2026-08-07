/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "fdt-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/log.h>

int fdt_selftest(void){
	uint64_t storage[128];
	fdt32_t reg[]={cpu_to_fdt32(0x12340000),cpu_to_fdt32(0x1000)};
	fdt32_t values[]={cpu_to_fdt32(0x11223344),cpu_to_fdt32(0x55667788)};
	uint64_t base=0,size=0;
	uint32_t value=0;
	int root,bus,node,r;
	if((r=fdt_create_empty_tree(storage,sizeof(storage)))<0)goto fail;
	root=fdt_path_offset(storage,"/");
	if(root<0||(r=fdt_setprop_u32(storage,root,"#address-cells",2))<0||
	   (r=fdt_setprop_u32(storage,root,"#size-cells",2))<0)goto fail;
	if((bus=fdt_add_subnode(storage,root,"bus"))<0||(r=fdt_setprop_u32(
	   storage,bus,"#address-cells",1))<0||(r=fdt_setprop_u32(
	   storage,bus,"#size-cells",1))<0)goto fail;
	if((node=fdt_add_subnode(storage,bus,"device@12340000"))<0||
	   (r=fdt_setprop(storage,node,"reg",reg,sizeof(reg)))<0||
	   (r=fdt_setprop(storage,node,"values",values,sizeof(values)))<0||
	   (r=fdt_setprop_u32(storage,node,"#address-cells",1))<0||
	   (r=fdt_setprop_u32(storage,node,"#size-cells",0))<0)goto fail;
	if(!fdt_get_reg(storage,node,0,&base,&size)||base!=0x12340000||
	   size!=0x1000)goto bad;
	if(fdt_getprop_u32(storage,node,"values",0,&value)!=0||
	   value!=0x11223344||
	   fdt_getprop_u32(storage,node,"values",1,&value)!=0||
	   value!=0x55667788||
	   fdt_getprop_u32(storage,node,"values",2,&value)!=-FDT_ERR_BADOFFSET||
	   fdt_getprop_u32(storage,node,"values",-1,&value)!=-FDT_ERR_BADOFFSET)
		goto bad;
	log_info("FDT self-test: all checks passed");
	return 0;
bad:
	log_error("FDT self-test: decoded property mismatch");
	return EIO;
fail:
	log_error("FDT self-test: fixture creation failed: %s",fdt_strerror(r));
	return EIO;
}
