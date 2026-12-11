// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-camss-test"
#include<defines.h>
#include<errno.h>
#include<libfdt.h>
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/media/qcom-camss/camss.h"

extern const unsigned char _binary_camss_binding_dtb_start[];

static int expect(fdt*tree,const char*path,enum camss_block_type type,unsigned id,
	int error,bool lite,uint64_t base,uint64_t size,unsigned irq){
	of_node node={.fdt=tree,.node=fdt_path_offset(*tree,path)};
	struct camss_block block={.size=1};
	int r=camss_read_block(&node,type,id,&block);
	if(r==error&&(r?block.size==1:(block.type==type&&block.id==id&&
	   block.lite==lite&&block.base==base&&block.size==size&&block.irq_index==irq)))return 0;
	log_error("%s: type=%u id=%u expected %d got %d",path,(unsigned)type,id,error,r);
	return 1;
}

static int camss_selftest(void){
	fdt tree=malloc(4096);
	int n,failed=0;
	const char*isp="/isp@1000";
	if(!tree)return ENOMEM;
	if(fdt_open_into(_binary_camss_binding_dtb_start,tree,4096))goto invalid;
	failed+=expect(&tree,isp,CAMSS_CSIPHY,5,0,false,0x1000,0x100,3);
	failed+=expect(&tree,isp,CAMSS_CSID,2,0,false,0x2000,0x200,2);
	failed+=expect(&tree,isp,CAMSS_CSID,4,0,true,0x3000,0x300,1);
	failed+=expect(&tree,isp,CAMSS_VFE,3,0,true,0x4000,0x400,0);
	failed+=expect(&tree,"/isp@5000",CAMSS_CSID,2,0,true,0x5000,0x500,1);
	failed+=expect(&tree,"/isp@5000",CAMSS_VFE,2,0,true,0x6000,0x600,0);
	failed+=expect(&tree,"/isp@6000",CAMSS_VFE,2,0,true,0x6000,0x600,0);
	failed+=expect(&tree,"/phy@7000",CAMSS_CSIPHY,0,0,false,0x7000,0x700,0);
	failed+=expect(&tree,"/csid@8000",CAMSS_CSID,0,0,false,0x8000,0x800,0);
	failed+=expect(&tree,"/csid@9000",CAMSS_CSID,2,0,true,0x9000,0x900,0);
	failed+=expect(&tree,"/isp@a000",CAMSS_VFE,1,0,false,0xa000,0xa00,0);
	failed+=expect(&tree,isp,CAMSS_VFE,5,ENOENT,false,0,0,0);
	failed+=expect(&tree,isp,CAMSS_CSIPHY,1,ENOENT,false,0,0,0);
	failed+=expect(&tree,"/isp@6000",CAMSS_VFE,1,ENOENT,false,0,0,0);
	failed+=expect(&tree,"/isp@6000",CAMSS_CSID,2,ENOENT,false,0,0,0);

	n=fdt_path_offset(tree,"/isp@6000");
	if(n<0||fdt_delprop(tree,n,"cell-index"))goto invalid;
	failed+=expect(&tree,"/isp@6000",CAMSS_VFE,2,EINVAL,false,0,0,0);
	n=fdt_path_offset(tree,isp);
	static const char duplicate[]="csiphy5\0csiphy5";
	if(n<0||fdt_setprop(tree,n,"interrupt-names",duplicate,sizeof(duplicate)))goto invalid;
	failed+=expect(&tree,isp,CAMSS_CSIPHY,5,EINVAL,false,0,0,0);
	if(fdt_setprop(tree,n,"interrupt-names","csiphy5",7))goto invalid;
	failed+=expect(&tree,isp,CAMSS_CSIPHY,5,EINVAL,false,0,0,0);
	if(fdt_setprop_string(tree,n,"interrupt-names","csiphy5"))goto invalid;
	fdt32_t empty_reg[]={cpu_to_fdt32(0x1000),0};
	if(fdt_setprop(tree,n,"reg",empty_reg,sizeof(empty_reg)))goto invalid;
	failed+=expect(&tree,isp,CAMSS_CSIPHY,5,ERANGE,false,0,0,0);
	if(fdt_setprop_string(tree,n,"interrupt-names","other"))goto invalid;
	failed+=expect(&tree,isp,CAMSS_CSIPHY,5,ENOENT,false,0,0,0);
	if(fdt_setprop_string(tree,n,"status","disabled"))goto invalid;
	failed+=expect(&tree,isp,CAMSS_CSIPHY,5,ENODEV,false,0,0,0);
	failed+=expect(&tree,"/interrupt-controller",CAMSS_CSID,0,ENODEV,false,0,0,0);
	free(tree);
	log_info("CAMSS resource binding: %d failures",failed);
	return failed?EIO:0;
invalid:
	free(tree);
	return EIO;
}

REGISTER_DRIVER_SELFTEST(qcom_camss,"qcom-camss","CAMSS device tree resources",camss_selftest,SELFTEST_DEFAULT);
