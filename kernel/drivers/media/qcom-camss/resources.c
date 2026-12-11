// SPDX-License-Identifier: GPL-2.0-only
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/of-tree.h>
#include"camss.h"

struct camss_bank_group{
	enum camss_block_type type;
	unsigned first,count;
	bool lite;
	const char*split_name;
	const char*names[6];
};

static const struct camss_bank_group sdm845[]={
	{CAMSS_CSIPHY,0,4,false,"csiphy",{"csiphy0","csiphy1","csiphy2","csiphy3"}},
	{CAMSS_CSID,0,2,false,"csid",{"csid0","csid1"}},
	{CAMSS_CSID,2,1,true,"csid-lite",{"csid2"}},
	{CAMSS_VFE,0,2,false,"ife",{"vfe0","vfe1"}},
	{CAMSS_VFE,2,1,true,"ife-lite",{"vfe_lite"}},
};

static const struct camss_bank_group sm8750[]={
	{CAMSS_CSIPHY,0,6,false,NULL,{"csiphy0","csiphy1","csiphy2","csiphy3","csiphy4","csiphy5"}},
	{CAMSS_CSID,0,3,false,NULL,{"csid0","csid1","csid2"}},
	{CAMSS_CSID,3,2,true,NULL,{"csid_lite0","csid_lite1"}},
	{CAMSS_VFE,0,3,false,NULL,{"vfe0","vfe1","vfe2"}},
	{CAMSS_VFE,3,2,true,NULL,{"vfe_lite0","vfe_lite1"}},
};

struct camss_layout{
	const struct camss_bank_group*groups;
	unsigned count;
	bool split;
};

#define CAMSS_AGGREGATE(groups) (&(const struct camss_layout){groups,ARRAY_SIZE(groups),false})
#define CAMSS_SPLIT(group) (&(const struct camss_layout){group,1,true})
static const of_match camss_matches[]={
	{"qcom,sm8750-camss",CAMSS_AGGREGATE(sm8750)},
	{"qcom,sdm845-camss",CAMSS_AGGREGATE(sdm845)},
	{"qcom,csiphy-v1.0",CAMSS_SPLIT(&sdm845[0])},
	{"qcom,csid170",CAMSS_SPLIT(&sdm845[1])},
	{"qcom,csid-lite170",CAMSS_SPLIT(&sdm845[2])},
	{"qcom,vfe170",CAMSS_SPLIT(&sdm845[3])},
	{"qcom,vfe-lite170",CAMSS_SPLIT(&sdm845[4])},
};

static int named_index(of_node*node,const char*property,const char*name,int*out){
	int length,index=0,found=-1;
	const char*value=of_get_property(node,property,&length);
	if(!value)return ENOENT;
	while(length>0){
		const char*end=memchr(value,0,length);
		if(!end||end==value)return EINVAL;
		if(!strcmp(value,name)){
			if(found>=0)return EINVAL;
			found=index;
		}
		length-=end-value+1;
		value=end+1;
		index++;
	}
	if(found<0)return ENOENT;
	*out=found;
	return 0;
}

int camss_read_block(of_node*node,enum camss_block_type type,unsigned id,struct camss_block*out){
	const struct camss_layout*layout=NULL;
	if(!out||!of_node_is_valid(node)||(unsigned)type>CAMSS_VFE)return EINVAL;
	if(!of_is_enabled(node))return ENODEV;
	for(unsigned i=0;i<ARRAY_SIZE(camss_matches);i++){
		if(!of_is_compatible(node,camss_matches[i].compatible))continue;
		layout=camss_matches[i].data;
		break;
	}
	if(!layout)return ENODEV;
	for(unsigned i=0;i<layout->count;i++){
		const struct camss_bank_group*g=&layout->groups[i];
		struct camss_block block={.type=type,.id=id,.lite=g->lite};
		int reg,irq,r;
		if(g->type!=type||id<g->first||id-g->first>=g->count)continue;
		const char*name=g->names[id-g->first];
		if(layout->split){
			uint32_t cell;
			if(of_count_u32(node,"cell-index")!=1||of_read_u32(node,"cell-index",&cell)<0)return EINVAL;
			if(cell!=id)return ENOENT;
			name=g->split_name;
		}
		r=named_index(node,"reg-names",name,&reg);
		if(r)return r;
		r=named_index(node,"interrupt-names",name,&irq);
		if(r)return r;
		r=of_address_to_resource(node,reg,&block.base,&block.size);
		if(r)return r;
		if(!block.size||block.base>UINT64_MAX-(block.size-1))return ERANGE;
		block.irq_index=irq;
		*out=block;
		return 0;
	}
	return ENOENT;
}
