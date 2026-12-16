// SPDX-License-Identifier: GPL-2.0-only
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of-match.h>
#include"vcodec.h"

static const struct vcodec_platform sdm845={
	.firmware="qcom/venus-5.2/venus.mbn",
	.soc=&vcodec_soc_sdm845,
	.image_version=venus_hfi_image_version,
};

static const struct vcodec_platform sm8550={
	.firmware="qcom/vpu/vpu30_p4.mbn",
	.soc=&vcodec_soc_sm8550,
	.image_version=iris_hfi_gen2_image_version,
};

static const struct vcodec_platform sm8650={
	.firmware="qcom/vpu/vpu33_p4.mbn",
	.soc=&vcodec_soc_sm8650,
	.image_version=iris_hfi_gen2_image_version,
};

static const struct vcodec_platform sm8750={
	.firmware="qcom/vpu/vpu35_p4.mbn",
	.soc=&vcodec_soc_sm8750,
	.image_version=iris_hfi_gen2_image_version,
};

/* Upstream bindings first, then the downstream qcom,msm-vidc ones. */
static const of_match vcodec_matches[]={
	{"qcom,sdm845-venus",&sdm845},
	{"qcom,sdm845-venus-v2",&sdm845},
	{"qcom,sm8550-iris",&sm8550},
	{"qcom,sm8650-iris",&sm8650},
	{"qcom,sm8750-iris",&sm8750},
	{"qcom,sdm845-vidc",&sdm845},
	{"qcom,sm8750-vidc-v2",&sm8750},
};

int vcodec_of_parse(void*tree,int node,struct vcodec_platform*out){
	const struct vcodec_platform*match=NULL;
	struct vcodec_platform p;
	int parent,ac,sc,len;
	const char*fw;
	if(!tree||node<0||!out)return EINVAL;
	if(!fdt_is_enabled(tree,node))return ENODEV;
	for(size_t i=0;i<ARRAY_SIZE(vcodec_matches);i++)
		if(!fdt_node_check_compatible(tree,node,vcodec_matches[i].compatible)){
			match=vcodec_matches[i].data;
			break;
		}
	if(!match)return ENODEV;
	p=*match;
	parent=fdt_parent_offset(tree,node);
	if(parent<0)return EINVAL;
	ac=fdt_get_address_cells(tree,parent);
	sc=fdt_get_size_cells(tree,parent);
	if(ac<1||ac>2||sc<1||sc>2)return EINVAL;
	if(!fdt_getprop(tree,node,"reg",&len)||len%((ac+sc)*sizeof(fdt32_t))||
	   !fdt_get_reg_with_parent(tree,node,parent,0,&p.reg,&p.size)||
	   !p.size||p.reg>UINT64_MAX-(p.size-1))return EINVAL;
	if(fdt_getprop(tree,node,"firmware-name",&len)){
		fw=fdt_stringlist_get(tree,node,"firmware-name",0,&len);
		if(!fw||len<=0)return EINVAL;
		p.firmware=fw;
	}else if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
	*out=p;
	return 0;
}
