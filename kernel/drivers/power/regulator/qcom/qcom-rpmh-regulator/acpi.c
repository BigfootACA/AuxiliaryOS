/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/soc/qcom/acpi.h>

static uint32_t rpmh_rail_number(const char*name){
	uint32_t value=0;
	if(!*name)return 0;
	for(;*name>='0'&&*name<='9';name++)value=value*10+(uint32_t)(*name-'0');
	return *name?0:value;
}

static const struct{
	const char*resource;
	const char*kind;
}rpmh_rail_kinds[]={
	{"smp","smps"},
	{"ldo","ldo"},
	{"bob","bob"},
};

/* Downstream rails carry a cmd-db resource name instead of qcom,pmic-id. */
bool dsdt_rpmh_rail(const void*fdt,int regulator,dsdt_rpmh_rail_id*rail){
	int parent=acpi_dt_parent(fdt,regulator),length;
	const char*name;
	if(parent<0||!acpi_dt_is_enabled(fdt,parent))return false;
	if(acpi_dt_compatible_contains(fdt,parent,"-rpmh-regulators")){
		const char*pmic=fdt_getprop(fdt,parent,"qcom,pmic-id",&length);
		if(!pmic||length!=2||!(name=fdt_get_name(fdt,regulator,NULL)))return false;
		for(size_t i=0;i<ARRAY_SIZE(rpmh_rail_kinds);i++){
			size_t prefix=strlen(rpmh_rail_kinds[i].kind);
			if(strncmp(name,rpmh_rail_kinds[i].kind,prefix)||!(rail->index=rpmh_rail_number(name+prefix)))continue;
			rail->pmic=pmic[0];
			rail->kind=rpmh_rail_kinds[i].kind;
			return true;
		}
		return false;
	}
	if(!(name=fdt_getprop(fdt,parent,"qcom,resource-name",&length))||length<6||name[length-1])return false;
	for(size_t i=0;i<ARRAY_SIZE(rpmh_rail_kinds);i++){
		size_t prefix=strlen(rpmh_rail_kinds[i].resource);
		if(strncmp(name,rpmh_rail_kinds[i].resource,prefix)||name[prefix]<'a'||name[prefix]>'z')continue;
		if(!(rail->index=rpmh_rail_number(name+prefix+1)))return false;
		rail->pmic=name[prefix];
		rail->kind=rpmh_rail_kinds[i].kind;
		return true;
	}
	return false;
}

bool dsdt_rpmh_initial_mode(const void*fdt,int regulator,uint64_t*mode){
	if(!acpi_dt_get_integer(fdt,regulator,"regulator-initial-mode",mode))return true;
	if(acpi_dt_get_integer(fdt,regulator,"qcom,init-mode",mode)||!*mode)return false;
	(*mode)--;
	return true;
}
