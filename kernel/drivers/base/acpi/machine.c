/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"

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

/*
 * Like firmware that derives table headers from the SoC, use the root's
 * last compatible ("vendor,soc"): some OS drivers key quirks on it.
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
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
}

static const driver_acpi_ops machine_ops={.describe=describe_machine};
REGISTER_DRIVER_ACPI(machine_description,"system",&machine_ops);
