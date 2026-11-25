/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SPMI PMIC identification, based on Linux qcom-spmi-pmic.c. */

#define TAG "qcom-spmi-pmic"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>
#include<kernel/soc/qcom/pmic.h>

#define PMIC_REV2       0x0101U
#define PMIC_REV3       0x0102U
#define PMIC_REV4       0x0103U
#define PMIC_TYPE       0x0104U
#define PMIC_SUBTYPE    0x0105U
#define PMIC_FAB_ID     0x01f2U
#define PMIC_TYPE_VALUE 0x51U
#define PMIC_REV4_V2    0x02U

typedef struct qcom_spmi_pmic_dev{
	device*dev;
	spmi_device spmi;
	qcom_spmi_pmic revision;
	unsigned usids;
	bool metadata;
}qcom_spmi_pmic_dev;

static const uint8_t one_usid=1;
static const uint8_t two_usids=2;

#define PMIC_MATCH(_compatible) {_compatible,&two_usids}
static of_match pmic_matches[]={
	PMIC_MATCH("qcom,pm660"),
	PMIC_MATCH("qcom,pm660l"),
	PMIC_MATCH("qcom,pm8004"),
	PMIC_MATCH("qcom,pm8005"),
	PMIC_MATCH("qcom,pm8019"),
	PMIC_MATCH("qcom,pm8028"),
	PMIC_MATCH("qcom,pm8110"),
	PMIC_MATCH("qcom,pm8150"),
	PMIC_MATCH("qcom,pm8150b"),
	PMIC_MATCH("qcom,pm8150c"),
	PMIC_MATCH("qcom,pm8150l"),
	PMIC_MATCH("qcom,pm8226"),
	PMIC_MATCH("qcom,pm8841"),
	PMIC_MATCH("qcom,pm8901"),
	PMIC_MATCH("qcom,pm8909"),
	PMIC_MATCH("qcom,pm8916"),
	PMIC_MATCH("qcom,pm8937"),
	PMIC_MATCH("qcom,pm8941"),
	PMIC_MATCH("qcom,pm8950"),
	PMIC_MATCH("qcom,pm8994"),
	PMIC_MATCH("qcom,pm8998"),
	PMIC_MATCH("qcom,pma8084"),
	PMIC_MATCH("qcom,pmd9635"),
	PMIC_MATCH("qcom,pmi8950"),
	PMIC_MATCH("qcom,pmi8962"),
	PMIC_MATCH("qcom,pmi8994"),
	PMIC_MATCH("qcom,pmi8998"),
	PMIC_MATCH("qcom,pmk8002"),
	PMIC_MATCH("qcom,pmp8074"),
	PMIC_MATCH("qcom,smb2351"),
	{"qcom,spmi-pmic",&one_usid},
	{NULL,NULL},
};
#undef PMIC_MATCH

static int pmic_read_byte(qcom_spmi_pmic_dev*pmic,uint16_t address,unsigned*value){
	uint8_t byte;
	int r=spmi_read(&pmic->spmi,address,&byte,1);
	if(!r)*value=byte;
	return r;
}

static int pmic_load_revision(qcom_spmi_pmic_dev*pmic){
	qcom_spmi_pmic*revision=&pmic->revision;
	fdt tree=of_node_get_fdt(&pmic->dev->of);
	int r;
	/*
	 * No slave answering the first read at this SID: a PMIC the shared DT
	 * lists but this board does not fit.
	 */
	if((r=pmic_read_byte(pmic,PMIC_TYPE,&revision->type))!=0)
		return r==EIO?ENODEV:r;
	if(revision->type!=PMIC_TYPE_VALUE)return 0;
	if((r=pmic_read_byte(pmic,PMIC_SUBTYPE,&revision->subtype))!=0)return r;
	if((r=pmic_read_byte(pmic,PMIC_REV2,&revision->rev2))!=0)return r;
	if((r=pmic_read_byte(pmic,PMIC_REV3,&revision->minor))!=0)return r;
	if((r=pmic_read_byte(pmic,PMIC_REV4,&revision->major))!=0)return r;
	if((revision->subtype==PMI8998_SUBTYPE||revision->subtype==PM660_SUBTYPE)&&(r=pmic_read_byte(pmic,PMIC_FAB_ID,&revision->fab_id))!=0)return r;
	if((revision->subtype==PM8941_SUBTYPE||revision->subtype==PM8226_SUBTYPE)&&revision->major<PMIC_REV4_V2)
		revision->major++;
	if(revision->subtype==PM8110_SUBTYPE)revision->minor=revision->rev2;
	revision->name=tree?fdt_stringlist_get(tree,pmic->dev->of.node,"compatible",0,NULL):NULL;
	revision->valid=true;
	return 0;
}

static int pmic_copy_base_revision(qcom_spmi_pmic_dev*pmic){
	fdt tree=of_node_get_fdt(&pmic->dev->of);
	uint32_t base_sid=(uint32_t)pmic->spmi.sid-(pmic->usids-1U),sid;
	int parent,child;
	if(unlikely(!tree||(parent=fdt_parent_offset(tree,pmic->dev->of.node))<0))return EINVAL;
	fdt_for_each_subnode(child,tree,parent){
		device*base;
		qcom_spmi_pmic_dev*base_pmic;
		if(fdt_getprop_u32(tree,child,"reg",0,&sid)<0||sid!=base_sid)continue;
		base=device_find_by_node(tree,child);
		/* The base SID of a PMIC that is not fitted takes its other SIDs with it. */
		if(base&&base->absent)return ENODEV;
		if(!base||base->status!=DEVICE_STARTED||!base->driver||strcmp(base->driver->id,"qcom-spmi-pmic")||!base->data)return EPROBE_DEFER;
		base_pmic=base->data;
		pmic->revision=base_pmic->revision;
		return 0;
	}
	return ENODEV;
}

static bool pmic_is_debug_node(device*dev){
	fdt tree;
	int node;
	if(unlikely(!dev||(tree=of_node_get_fdt(&dev->of))==NULL))return false;
	for(node=dev->of.node;node>=0;node=fdt_parent_offset(tree,node))
		/* Both the arbiter debug overlay and the glink log debug tree carry
		 * PMIC nodes that describe metadata, not a reachable SPMI slave. */
		if(fdt_node_check_compatible(tree,node,"qcom,spmi-pmic-arb-debug")==0||
		   fdt_node_check_compatible(tree,node,"qcom,pmic-glink-debug")==0)
			return true;
	return false;
}

static bool pmic_node_model_equal(fdt tree,int first,int second){
	const char*first_name,*second_name;
	size_t first_model=0,second_model=0;
	int first_length,second_length;
	first_name=fdt_get_name(tree,first,&first_length);
	second_name=fdt_get_name(tree,second,&second_length);
	if(!first_name||!second_name||first_length<=0||second_length<=0)return false;
	while(first_model<(size_t)first_length&&first_name[first_model]!='@')first_model++;
	while(second_model<(size_t)second_length&&second_name[second_model]!='@')second_model++;
	return first_model==second_model&&!memcmp(first_name,second_name,first_model);
}

static unsigned pmic_infer_usids(qcom_spmi_pmic_dev*pmic){
	fdt tree=of_node_get_fdt(&pmic->dev->of);
	uint32_t paired_sid=(uint32_t)pmic->spmi.sid^1U,sid;
	int parent,child;
	if(!tree||(parent=fdt_parent_offset(tree,pmic->dev->of.node))<0)return 1U;
	fdt_for_each_subnode(child,tree,parent){
		if(!fdt_is_enabled(tree,child))continue;
		if(fdt_getprop_u32(tree,child,"reg",0,&sid)<0||sid!=paired_sid)continue;
		if(pmic_node_model_equal(tree,pmic->dev->of.node,child))return 2U;
	}
	return 1U;
}

const qcom_spmi_pmic*qcom_pmic_get(device*consumer){
	fdt tree;
	int node;
	if(unlikely(!consumer||(tree=device_get_fdt(consumer))==NULL))EPRET(EINVAL);
	for(node=consumer->of.node;node>=0;node=fdt_parent_offset(tree,node)){
		device*dev=device_find_by_node(tree,node);
		qcom_spmi_pmic_dev*pmic;
		if(!dev||!dev->driver||strcmp(dev->driver->id,"qcom-spmi-pmic"))continue;
		if(dev->status!=DEVICE_STARTED||!(pmic=dev->data))EPRET(EPROBE_DEFER);
		if(pmic->metadata)EPRET(ENODEV);
		return &pmic->revision;
	}
	EPRET(ENODEV);
}

static void pmic_log_pon_reason(qcom_spmi_pmic_dev*pmic){
	fdt tree=of_node_get_fdt(&pmic->dev->of);
	int node,index,r;
	uint32_t base;
	uint8_t subtype,reasons[12];
	if(!tree)return;
	fdt_for_each_subnode(node,tree,pmic->dev->of.node){
		if(fdt_node_check_compatible(tree,node,"qcom,pmk8350-pon"))continue;
		index=fdt_stringlist_search(tree,node,"reg-names","pbs");
		if(index<0)continue;
		if(fdt_getprop_u32(tree,node,"reg",(unsigned)index,&base)||base>UINT16_MAX-0xcbU)continue;
		r=spmi_read(&pmic->spmi,(uint16_t)(base+5U),&subtype,1);
		if(r||subtype!=8U)continue;
		r=spmi_read(&pmic->spmi,(uint16_t)(base+0xc0U),reasons,sizeof(reasons));
		if(r){
			dev_warn(pmic->dev,"PON reason read unavailable: %s",strerror(r));
			continue;
		}
		dev_debug(pmic->dev,"PON SID %u PBS %#x: on %#x warm %#x off %#x fault %#x/%#x soft %#x",
			pmic->spmi.sid,base,reasons[0],reasons[2],reasons[5],reasons[8],reasons[9],reasons[11]);
	}
}

static int pmic_probe(device*dev){
	qcom_spmi_pmic_dev*pmic;
	const uint8_t*usids;
	int r;
	if(unlikely(!dev||!(pmic=dev->data)||!dev->of.match||!(usids=dev->of.match->data)||!*usids))RET(EINVAL);
	if(pmic_is_debug_node(dev)){
		pmic->dev=dev;
		pmic->metadata=true;
		return 0;
	}
	pmic->dev=dev;
	pmic->usids=*usids;
	if((r=spmi_device_init(dev,&pmic->spmi))!=0)return r;
	if(pmic->usids==1U)pmic->usids=pmic_infer_usids(pmic);
	if(pmic->spmi.sid%pmic->usids)r=pmic_copy_base_revision(pmic);
	else r=pmic_load_revision(pmic);
	if(r)return r;
	if(pmic->revision.valid){
		dev_info(
			dev,
			"%s subtype %#x revision %u.%u",
			pmic->revision.name?:"Qualcomm PMIC",
			pmic->revision.subtype,
			pmic->revision.major,
			pmic->revision.minor
		);
	}
	else dev_info(dev,"Qualcomm SPMI PMIC at SID %u",pmic->spmi.sid);
	pmic_log_pon_reason(pmic);
	return 0;
}

static driver pmic_driver={
	.id="qcom-spmi-pmic",
	.name="Qualcomm SPMI PMIC",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_spmi_pmic_dev),
	.probe=pmic_probe,
	.of=pmic_matches,
};
REGISTER_DRIVER(pmic_driver);
