/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"

#define PM_PROFILE_DESKTOP 1
#define PM_PROFILE_MOBILE 2
#define PM_PROFILE_SERVER 4
#define PM_PROFILE_TABLET 8

/* Copy an upper-case alphanumeric prefix, padded with spaces. */
static size_t identity_field(char*field,size_t size,const char*text,size_t length){
	size_t used=0;
	memset(field,' ',size);
	while(used<size&&used<length){
		char c=text[used];
		if(c>='a'&&c<='z')c-='a'-'A';
		else if(!(c>='A'&&c<='Z')&&!(c>='0'&&c<='9'))break;
		field[used++]=c;
	}
	return used;
}

/* The part's trailing digits read as hex, so sm8750 gives 0x8750. */
static uint32_t part_revision(const char*model){
	uint32_t revision=0;
	for(;*model;model++){
		if(*model<'0'||*model>'9'){
			revision=0;
			continue;
		}
		revision=(revision<<4)|(uint32_t)(*model-'0');
	}
	return revision;
}

static uint8_t pm_profile(fdt tree,int root){
	const char*chassis=fdt_getprop(tree,root,"chassis-type",NULL);
	if(chassis&&!strcmp(chassis,"desktop"))return PM_PROFILE_DESKTOP;
	if(chassis&&(!strcmp(chassis,"laptop")||!strcmp(chassis,"convertible")))return PM_PROFILE_MOBILE;
	if(chassis&&!strcmp(chassis,"server"))return PM_PROFILE_SERVER;
	return PM_PROFILE_TABLET;
}

/*
 * Like firmware that derives table headers from the SoC, use the root's
 * last compatible ("vendor,soc"): some OS drivers key quirks on it. A
 * machine described by a tree idles in S0; PSCI offers no sleep states.
 */
static int describe_machine(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	(void)context;
	fdt tree=of_node_get_fdt(&dev->of);
	if(!tree)return 0;
	int count=fdt_stringlist_count(tree,dev->of.node,"compatible");
	if(count<=0)return 0;
	const char*soc=fdt_stringlist_get(tree,dev->of.node,"compatible",count-1,NULL);
	const char*model=soc?strchr(soc,','):NULL;
	if(!model)return 0;
	acpi_object_description object={.kind=ACPI_OBJECT_MACHINE};
	size_t vendor=model-soc;
	model++;
	if(
		identity_field(object.machine.oem_id,sizeof(object.machine.oem_id),soc,vendor)!=vendor||
		!identity_field(object.machine.oem_table_id,sizeof(object.machine.oem_table_id),model,strlen(model))
	)return 0;
	object.machine.oem_revision=part_revision(model);
	object.machine.pm_profile=pm_profile(tree,dev->of.node);
	object.machine.low_power_idle=true;
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
}

static const driver_acpi_ops machine_ops={.describe=describe_machine};
REGISTER_DRIVER_ACPI(machine_description,"system",&machine_ops);
