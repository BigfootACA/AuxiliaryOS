/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/soc/qcom/acpi.h>

static bool add_supply_check(aml_bytes*body,const void*fdt,int node,const char*property)
{
	aml_bytes call,masked,mask,predicate,value,statement,target;
	const uint32_t*phandle;
	dsdt_rpmh_rail_id rail;
	uint64_t mode;
	uint32_t expect;
	int length;
	phandle=acpi_dt_getprop(fdt,node,property,&length);
	if(!phandle||length!=(int)sizeof(uint32_t))return false;
	int regulator=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(phandle[0]));
	if(regulator<0||!dsdt_rpmh_rail(fdt,regulator,&rail)||strcmp(rail.kind,"ldo"))return false;
	if(rail.pmic<'a'||rail.pmic>'n'||rail.index>0x3f)return false;
	expect=0x80;
	if(dsdt_rpmh_initial_mode(fdt,regulator,&mode)&&mode==3)expect|=0x03;
	uint32_t sid=(uint32_t)(rail.pmic-'a'),address=0xc000+rail.index*0x100+0x08;
	aml_bytes_init(&call);
	aml_gen_name_ref(&call,SPMI_REGISTER_READ_PATH);
	aml_gen_integer(&call,sid);
	aml_gen_integer(&call,address);
	aml_bytes_init(&mask);
	aml_gen_integer(&mask,expect);
	aml_bytes_init(&target);
	aml_gen_integer(&target,0);
	aml_bytes_init(&masked);
	aml_gen_and(&masked,&call,&mask,&target);
	aml_bytes_init(&predicate);
	aml_gen_not_equal(&predicate,&masked,&mask);
	aml_bytes_init(&value);
	aml_gen_integer(&value,0);
	aml_bytes_init(&statement);
	aml_gen_return(&statement,&value);
	aml_gen_if_else(body,&predicate,&statement,NULL);
	aml_bytes_free(&statement);
	aml_bytes_free(&value);
	aml_bytes_free(&predicate);
	aml_bytes_free(&masked);
	aml_bytes_free(&target);
	aml_bytes_free(&mask);
	aml_bytes_free(&call);
	acpi_dt_info("%s is SID %u 0x%04x, expecting 0x%02x",property,(unsigned)sid,(unsigned)address,(unsigned)expect);
	return true;
}

bool dsdt_add_supply_ready(aml_bytes*device,const void*fdt,int node,const char*const*supplies,size_t count)
{
	aml_bytes body,value;
	aml_bytes_init(&body);
	for(size_t supply=0;supply<count;supply++)if(!add_supply_check(&body,fdt,node,supplies[supply])){
		/* A vendor binding may leave a rail to another device, a TDDI's to its panel. */
		if(!acpi_dt_getprop(fdt,node,supplies[supply],NULL))
			acpi_dt_info("%s names no %s; PWRD not published",fdt_get_name(fdt,node,NULL),supplies[supply]);
		else acpi_dt_warn("%s is not a PMIC LDO; PWRD not published",supplies[supply]);
		aml_bytes_free(&body);
		return false;
	}
	aml_bytes_init(&value);
	aml_gen_integer(&value,1);
	aml_gen_return(&body,&value);
	aml_bytes_free(&value);
	aml_gen_method(device,"PWRD",0,true,&body);
	aml_bytes_free(&body);
	return true;
}
