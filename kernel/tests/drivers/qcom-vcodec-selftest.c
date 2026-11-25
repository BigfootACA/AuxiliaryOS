// SPDX-License-Identifier: GPL-2.0-only
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/media/qcom/vcodec/vcodec.h"

static int check_packet(const struct vcodec_platform*p,const uint32_t*wire,size_t len){
	uint8_t buf[66],guard[sizeof(buf)];
	memset(guard,0xa5,sizeof(guard));
	memcpy(buf,guard,sizeof(buf));
	if(!p->image_version||p->image_version(NULL,len,7,13)!=EINVAL||
	   p->image_version(buf+1,len-1,7,13)!=ENOSPC||memcmp(buf,guard,sizeof(buf)))return EIO;
	if(p->image_version(buf+1,len,7,13)||memcmp(buf+1,wire,len)||
	   buf[0]!=guard[0]||memcmp(buf+1+len,guard+1+len,sizeof(buf)-1-len))return EIO;
	return 0;
}

static int vcodec_selftest(void){
	static const uint32_t venus[]={16,0x10006,1,6};
	static const uint32_t iris[]={64,0,7,0,0,0,0,1,32,0x03000001,0xb,0,0,13,0,0};
	static const char vendor[]="qcom,msm-vidc\0qcom,sdm845-vidc";
	uint64_t tree[128];
	struct vcodec_platform p={0};
	fdt32_t reg[]={0,cpu_to_fdt32(0xaa00000),0,cpu_to_fdt32(0xf0000)};
	fdt32_t legacy_reg[]={cpu_to_fdt32(0xaa00000),cpu_to_fdt32(0x200000)};
	int n;
	if(fdt_create_empty_tree(tree,sizeof(tree))||
	   fdt_setprop_u32(tree,0,"#address-cells",2)||fdt_setprop_u32(tree,0,"#size-cells",2))return EIO;
	n=fdt_add_subnode(tree,0,"video-codec@aa00000");
	if(n<0||
	   fdt_setprop_string(tree,n,"compatible","qcom,sm8750-iris")||
	   fdt_setprop(tree,n,"reg",reg,sizeof(reg)))return EIO;
	if(vcodec_of_parse(tree,n,&p)||strcmp(p.firmware,"qcom/vpu/vpu35_p4.mbn")||
	   p.reg!=0xaa00000||p.size!=0xf0000||check_packet(&p,iris,sizeof(iris)))return EIO;
	if(fdt_setprop_string(tree,n,"compatible","qcom,sm8750-vidc-v2")||
	   vcodec_of_parse(tree,n,&p)||check_packet(&p,iris,sizeof(iris)))return EIO;
	if(fdt_setprop_string(tree,n,"compatible","qcom,sdm845-venus-v2")||
	   vcodec_of_parse(tree,n,&p)||strcmp(p.firmware,"qcom/venus-5.2/venus.mbn")||
	   check_packet(&p,venus,sizeof(venus)))return EIO;
	if(fdt_setprop_u32(tree,0,"#address-cells",1)||fdt_setprop_u32(tree,0,"#size-cells",1)||
	   fdt_setprop(tree,n,"reg",legacy_reg,sizeof(legacy_reg))||
	   fdt_setprop(tree,n,"compatible",vendor,sizeof(vendor))||
	   fdt_setprop_string(tree,n,"firmware-name","qcom/test/video.mbn")||
	   vcodec_of_parse(tree,n,&p)||strcmp(p.firmware,"qcom/test/video.mbn")||
	   p.reg!=0xaa00000||p.size!=0x200000||check_packet(&p,venus,sizeof(venus)))return EIO;
	if(fdt_setprop(tree,n,"firmware-name","bad",3)||vcodec_of_parse(tree,n,&p)!=EINVAL||
	   fdt_delprop(tree,n,"firmware-name")||
	   fdt_setprop_string(tree,n,"status","disabled")||vcodec_of_parse(tree,n,&p)!=ENODEV||
	   fdt_setprop_string(tree,n,"status","ok")||
	   fdt_setprop(tree,n,"reg",reg,sizeof(reg)-1)||vcodec_of_parse(tree,n,&p)!=EINVAL||
	   fdt_delprop(tree,n,"reg")||
	   vcodec_of_parse(tree,n,&p)!=EINVAL)return EIO;
	if(fdt_setprop_string(tree,n,"compatible","qcom,msm-vidc")||
	   vcodec_of_parse(tree,n,&p)!=ENODEV)return EIO;
	return 0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec,"qcom-vcodec","Qualcomm video codec firmware interface",vcodec_selftest,SELFTEST_DEFAULT);
