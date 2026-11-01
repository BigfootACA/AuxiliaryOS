/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-clock-data"
#include"qcom-gcc-private.h"

static int cell(const void*tree,int node,const char*name,uint32_t*value,uint32_t max,bool required){
	int bytes;
	const fdt32_t*data=fdt_getprop(tree,node,name,&bytes);
	if(!data)return bytes==-FDT_ERR_NOTFOUND&&!required?0:EINVAL;
	if(bytes!=sizeof(*data))return EINVAL;
	uint32_t parsed=fdt32_to_cpu(*data);
	if(parsed>max)return ERANGE;
	*value=parsed;
	return 0;
}

static int string(const void*tree,int node,const char*name,const char**value,bool required){
	int bytes;
	const char*data=fdt_getprop(tree,node,name,&bytes);
	if(!data)return bytes==-FDT_ERR_NOTFOUND&&!required?0:EINVAL;
	if(bytes<2||strnlen(data,bytes)!=(size_t)bytes-1U)return EINVAL;
	*value=data;
	return 0;
}

static int rows(const void*tree,int node,const char*name,unsigned stride,unsigned max,
	const fdt32_t**values,unsigned*count){
	int bytes;
	*values=fdt_getprop(tree,node,name,&bytes);
	*count=0;
	if(!*values)return bytes==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(bytes<=0||bytes%(stride*sizeof(**values)))return EINVAL;
	*count=(unsigned)bytes/(stride*sizeof(**values));
	return *count>max?E2BIG:0;
}

static int slots(const void*tree,int node,const char*name,unsigned max,int*container,unsigned*count){
	int child,r;
	*count=0;
	*container=fdt_subnode_offset(tree,node,name);
	if(*container<0)return *container==-FDT_ERR_NOTFOUND?0:EINVAL;
	fdt_for_each_subnode(child,tree,*container){
		uint32_t id;
		if((r=cell(tree,child,"id",&id,max-1U,true)))return r;
		*count=MAX(*count,id+1U);
	}
	return 0;
}

void qcom_gcc_profile_free(qcom_gcc_loaded_profile*loaded){
	if(!loaded)return;
	qcom_gcc_profile*profile=&loaded->profile;
	free((void*)profile->clocks);
	free((void*)profile->parents);
	free((void*)profile->rates);
	free((void*)profile->dividers);
	free((void*)profile->resets);
	free((void*)profile->gdscs);
	free((void*)profile->pll_configs);
	free((void*)profile->inits);
	free(loaded->supplies);
	free(loaded->tree);
	free(loaded);
}

int qcom_gcc_profile_load(const void*tree,size_t size,const char*compatible,qcom_gcc_loaded_profile**result){
	qcom_gcc_loaded_profile*loaded;
	qcom_gcc_profile*profile;
	int node,container,child,r;
	unsigned count;
	size_t tree_size;
	uint32_t value;
	if(!result)return EINVAL;
	*result=NULL;
	if(!tree||!compatible||size<sizeof(struct fdt_header)||fdt_check_full(tree,size))return EINVAL;
	fdt_for_each_subnode(node,tree,0)
		if(!fdt_node_check_compatible(tree,node,compatible))break;
	if(node<0)return ENODEV;
	if(!(loaded=zalloc(sizeof(*loaded))))return ENOMEM;
	tree_size=fdt_totalsize(tree);
	if(!(loaded->tree=malloc(tree_size))){r=ENOMEM;goto fail;}
	memcpy(loaded->tree,tree,tree_size);
	tree=loaded->tree;
	profile=&loaded->profile;
#define FIELD_NAME(_target,_field,_name,_max) do{ \
	value=(uint32_t)(_target)->_field; \
	if((r=cell(tree,child,_name,&value,_max,false)))goto fail; \
	(_target)->_field=value; \
}while(0)
#define FIELD(_target,_field,_max) FIELD_NAME(_target,_field,#_field,_max)
#define STR(_target,_field,_name,_required) do{ \
	if((r=string(tree,child,_name,&(_target)->_field,_required)))goto fail; \
}while(0)
	child=node;
	STR(profile,compatible,"compatible",true);
	FIELD(profile,num_banks,16U);
	if(!profile->num_banks){r=EINVAL;goto fail;}
/* Flat rows contain parent selectors, rates, dividers, resets or masked writes. */
#define ROWS(_target,_name,_field,_stride,_max,_type,...) do{ \
	const fdt32_t*values; \
	if((r=rows(tree,node,_name,_stride,_max,&values,&count)))goto fail; \
	(_target)->num_##_field=count; \
	if(count){ \
		_type*items=zalloc(sizeof(*items)*count); \
		if(!items){r=ENOMEM;goto fail;} \
		(_target)->_field=items; \
		for(unsigned i=0;i<count;i++){ \
			uint32_t v[_stride]; \
			for(unsigned j=0;j<_stride;j++)v[j]=fdt32_to_cpu(values[i*_stride+j]); \
			__VA_ARGS__ \
		} \
	} \
}while(0)
	ROWS(profile,"parents",parents,3U,4096U,qcom_gcc_parent_desc,
		if((v[0]!=UINT32_MAX&&v[0]>INT16_MAX)||v[1]>7U||
			(v[2]!=UINT32_MAX&&v[2]>INT16_MAX)){r=ERANGE;goto fail;}
		items[i]=(qcom_gcc_parent_desc){.internal=(int32_t)v[0],.config=v[1],.input=(int32_t)v[2]};
	);
	if(fdt_getprop(tree,node,"parent-names",NULL)){
		if(fdt_stringlist_count(tree,node,"parent-names")!=(int)profile->num_parents){r=EINVAL;goto fail;}
		for(unsigned i=0;i<profile->num_parents;i++){
			const char*name=fdt_stringlist_get(tree,node,"parent-names",i,NULL);
			if(name&&*name)((qcom_gcc_parent_desc*)profile->parents)[i].name=name;
		}
	}
	ROWS(profile,"rates",rates,5U,4096U,qcom_gcc_rate,
		if(v[1]>7U||v[2]>UINT8_MAX){r=ERANGE;goto fail;}
		items[i]=(qcom_gcc_rate){v[0],v[1],v[2],v[3],v[4]};
	);
	ROWS(profile,"dividers",dividers,2U,4096U,qcom_gcc_divider,
		if(v[0]>UINT16_MAX||!v[1]||v[1]>UINT16_MAX){r=ERANGE;goto fail;}
		items[i]=(qcom_gcc_divider){v[0],v[1]};
	);
	ROWS(profile,"reset-registers",resets,6U,512U,qcom_gcc_reset_desc,
		if(v[0]>UINT8_MAX||v[2]>31U||v[4]>UINT16_MAX||v[5]>1U){r=ERANGE;goto fail;}
		items[i]=(qcom_gcc_reset_desc){.bank=v[0],.reg=v[1],.bit=v[2],.bitmask=v[3],.delay_us=v[4],.valid=v[5]};
	);
	ROWS(profile,"inits",inits,4U,4096U,qcom_gcc_reg_init,
		if(v[0]>UINT8_MAX){r=ERANGE;goto fail;}
		items[i]=(qcom_gcc_reg_init){v[0],v[1],v[2],v[3]};
	);
	ROWS(loaded,"supplies",supplies,1U,64U,qcom_gcc_supply,
		const char*name=fdt_stringlist_get(tree,node,"supply-names",i,NULL);
		if(!name||!*name||v[0]>INT_MAX){r=EINVAL;goto fail;}
		items[i]=(qcom_gcc_supply){name,v[0]};
	);
	if(loaded->num_supplies&&fdt_stringlist_count(tree,node,"supply-names")!=(int)loaded->num_supplies){r=EINVAL;goto fail;}
#undef ROWS
#define SLOTS(_name,_field,_max,_type,...) do{ \
	if((r=slots(tree,node,_name,_max,&container,&count)))goto fail; \
	profile->num_##_field=count; \
	if(count){ \
		_type*items=zalloc(sizeof(*items)*count); \
		if(!items){r=ENOMEM;goto fail;} \
		profile->_field=items; \
		fdt_for_each_subnode(child,tree,container){ \
			uint32_t id; \
			if((r=cell(tree,child,"id",&id,count-1U,true)))goto fail; \
			_type*item=&items[id]; \
			__VA_ARGS__ \
		} \
	} \
}while(0)
	SLOTS("clocks",clocks,512U,qcom_gcc_clock_desc,
		if(item->name){r=EEXIST;goto fail;}
		STR(item,name,"label",true);
		FIELD(item,type,QCOM_CLK_PLL_POSTDIV);FIELD(item,flags,UINT8_MAX);
		FIELD(item,bank,UINT8_MAX);FIELD_NAME(item,reg,"offset",UINT32_MAX);FIELD(item,mask,UINT32_MAX);
		FIELD(item,halt_reg,UINT32_MAX);FIELD(item,hwcg_reg,UINT32_MAX);FIELD(item,vote_reg,UINT32_MAX);
		FIELD(item,shift,UINT8_MAX);FIELD(item,width,UINT8_MAX);FIELD(item,halt_bit,31U);
		FIELD(item,halt_check,UINT8_MAX);FIELD(item,hwcg_bit,31U);FIELD(item,branch_mode,UINT8_MAX);
		FIELD(item,safe_src,7U);FIELD(item,rate_start,UINT16_MAX);FIELD(item,rate_count,UINT16_MAX);
		FIELD(item,parent_start,UINT16_MAX);FIELD(item,parent_count,UINT8_MAX);
	);
	SLOTS("domains",gdscs,QCOM_GCC_MAX_GDSCS,qcom_gcc_gdsc_desc,
		if(item->name){r=EEXIST;goto fail;}
		item->parent=-1;
		STR(item,name,"label",true);STR(item,supply,"supply",false);
		FIELD(item,gdscr,UINT32_MAX);FIELD(item,hw_ctrl,UINT32_MAX);FIELD(item,flags,UINT32_MAX);
		FIELD(item,pwrsts,UINT8_MAX);FIELD(item,en_rest_wait,15U);FIELD(item,en_few_wait,15U);
		FIELD(item,clk_dis_wait,15U);FIELD(item,bank,UINT8_MAX);FIELD(item,dummy_on,1U);
		value=UINT32_MAX;
		if((r=cell(tree,child,"parent",&value,UINT32_MAX,false)))goto fail;
		if(value!=UINT32_MAX&&value>=count){r=ERANGE;goto fail;}
		item->parent=(int32_t)value;
	);
	SLOTS("plls",pll_configs,64U,qcom_gcc_pll_config,
		if(item->type){r=EEXIST;goto fail;}
		FIELD(item,type,UINT8_MAX);FIELD(item,bank,UINT8_MAX);FIELD(item,offset,UINT32_MAX);
		if(!qcom_pll_layout_for(item->type)){r=EINVAL;goto fail;}
		FIELD(item,l,UINT32_MAX);FIELD(item,cal_l,UINT32_MAX);FIELD(item,alpha,UINT32_MAX);
		FIELD(item,config_ctl,UINT32_MAX);FIELD(item,config_ctl_hi,UINT32_MAX);
		FIELD(item,config_ctl_hi1,UINT32_MAX);FIELD(item,config_ctl_hi2,UINT32_MAX);
		FIELD(item,user_ctl,UINT32_MAX);FIELD(item,user_ctl_hi,UINT32_MAX);FIELD(item,user_ctl_hi1,UINT32_MAX);
		FIELD(item,test_ctl,UINT32_MAX);FIELD(item,test_ctl_hi,UINT32_MAX);FIELD(item,test_ctl_hi1,UINT32_MAX);
		FIELD(item,test_ctl_hi2,UINT32_MAX);FIELD(item,test_ctl_hi3,UINT32_MAX);
		FIELD(item,post_div,UINT32_MAX);FIELD(item,post_div_mask,UINT32_MAX);
	);
#undef SLOTS
#undef STR
#undef FIELD
#undef FIELD_NAME
	*result=loaded;
	return 0;
fail:
	qcom_gcc_profile_free(loaded);
	return r;
}
