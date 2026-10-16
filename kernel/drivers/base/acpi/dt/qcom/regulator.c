/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Always-on GPIO fixed regulators, raised from \_SB._INI. */

#include"../acpi-dt.h"

#define DT_GPIO_ACTIVE_LOW (1U<<0)
#define REGULATOR_MAX 16
#define REGULATOR_REGION_NAME "GPIR"

typedef struct gpio_controller_layout{
	const char*compatible;
	uint32_t pin_stride;
	uint32_t config_offset;
	uint32_t level_offset;
	uint32_t function_mask;
	uint32_t function_gpio;
	uint32_t output_enable;
	uint32_t output_level;
}gpio_controller_layout;

typedef struct regulator_rail{
	int node;
	const gpio_controller_layout*layout;
	uint64_t controller_base;
	uint64_t controller_size;
	uint32_t pin;
	uint32_t level;
	uint64_t delay_ms;
	char config_field[5];
	char level_field[5];
}regulator_rail;

static const gpio_controller_layout gpio_layouts[]={
	{
		.compatible="tlmm",
		.pin_stride=0x1000,
		.config_offset=0x0,
		.level_offset=0x4,
		.function_mask=0xfU<<2,
		.function_gpio=0,
		.output_enable=1U<<9,
		.output_level=1U<<1,
	},
};

static regulator_rail regulator_rails[REGULATOR_MAX];
static size_t regulator_count;

static const gpio_controller_layout*regulator_layout(const void*fdt,int controller){
	for(size_t i=0;i<ARRAY_SIZE(gpio_layouts);i++)
		if(acpi_dt_compatible_contains(fdt,controller,gpio_layouts[i].compatible))return &gpio_layouts[i];
	return NULL;
}

static bool regulator_read(const void*fdt,int node,size_t ordinal,regulator_rail*rail){
	uint64_t cells,delay;
	int length;
	if(!acpi_dt_is_compatible(fdt,node,"regulator-fixed"))return false;
	if(!fdt_getprop(fdt,node,"regulator-always-on",NULL)&&!fdt_getprop(fdt,node,"regulator-boot-on",NULL))return false;
	const uint32_t*gpio=fdt_getprop(fdt,node,"gpio",&length);
	if(!gpio)return false;
	int controller=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(gpio[0]));
	if(controller<0)return false;
	if(acpi_dt_get_integer(fdt,controller,"#gpio-cells",&cells)||cells!=2||length<(int)(3*sizeof(uint32_t))){
		acpi_dt_warn("%s: gpio specifier is not two cells",fdt_get_name(fdt,node,NULL));
		return false;
	}
	if(!(rail->layout=regulator_layout(fdt,controller))){
		acpi_dt_warn(
			"%s hangs off %s, whose registers this does not know",
			fdt_get_name(fdt,node,NULL),fdt_get_name(fdt,controller,NULL)
		);
		return false;
	}
	if(acpi_dt_get_reg(fdt,controller,0,&rail->controller_base,&rail->controller_size))return false;
	rail->node=node;
	rail->pin=fdt32_to_cpu(gpio[1]);
	rail->level=fdt_getprop(fdt,node,"enable-active-high",NULL)?1:0;
	if(fdt32_to_cpu(gpio[2])&DT_GPIO_ACTIVE_LOW)rail->level^=1;
	rail->delay_ms=0;
	if(!acpi_dt_get_integer(fdt,node,"startup-delay-us",&delay))rail->delay_ms=(delay+999)/1000;
	return dsdt_device_name(rail->config_field,"RGC","RC",ordinal)&&dsdt_device_name(rail->level_field,"RGL","RL",ordinal);
}

static bool regulator_supply_pending(const void*fdt,int node,const regulator_rail*rails,const bool*written,size_t count){
	const uint32_t*supply=fdt_getprop(fdt,node,"vin-supply",NULL);
	if(!supply)return false;
	int parent=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(supply[0]));
	if(parent<0)return false;
	for(size_t i=0;i<count;i++)if(rails[i].node==parent&&!written[i])return true;
	return false;
}

static void regulator_emit_enable(aml_bytes*body,const regulator_rail*rail){
	aml_bytes field,mask,value,expression;
	const gpio_controller_layout*layout=rail->layout;
	aml_bytes_init(&field);
	aml_bytes_init(&mask);
	aml_bytes_init(&expression);
	aml_gen_name_ref(&field,rail->level_field);
	if(rail->level){
		aml_gen_integer(&mask,layout->output_level);
		aml_gen_or(&expression,&field,&mask,&field);
	}else{
		aml_gen_integer(&mask,~(uint64_t)layout->output_level&UINT32_MAX);
		aml_gen_and(&expression,&field,&mask,&field);
	}
	aml_bytes_append_bytes(body,&expression);
	aml_bytes_free(&expression);
	aml_bytes_free(&mask);
	aml_bytes_free(&field);
	aml_bytes_init(&field);
	aml_bytes_init(&mask);
	aml_bytes_init(&value);
	aml_bytes_init(&expression);
	aml_gen_name_ref(&field,rail->config_field);
	aml_gen_integer(&mask,~(uint64_t)layout->function_mask&UINT32_MAX);
	aml_gen_and(&expression,&field,&mask,&field);
	aml_bytes_append_bytes(body,&expression);
	aml_bytes_free(&expression);
	aml_bytes_init(&expression);
	aml_gen_integer(&value,layout->output_enable|(layout->function_gpio<<2));
	aml_gen_or(&expression,&field,&value,&field);
	aml_bytes_append_bytes(body,&expression);
	aml_bytes_free(&expression);
	aml_bytes_free(&value);
	aml_bytes_free(&mask);
	aml_bytes_free(&field);
	if(rail->delay_ms)aml_gen_sleep(body,rail->delay_ms);
}

static void regulator_begin(aml_bytes*scope,acpi_dt_context*context){
	regulator_count=0;
}

static void regulator_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	if(regulator_count>=REGULATOR_MAX)return;
	if(regulator_read(context->fdt,node,regulator_count,&regulator_rails[regulator_count]))regulator_count++;
}

static void regulator_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	const void*fdt=context->fdt;
	bool written[REGULATOR_MAX];
	aml_field_entry fields[REGULATOR_MAX*2];
	aml_bytes body;
	size_t field_count=0,done=0;
	const regulator_rail*rails=regulator_rails;
	size_t count=regulator_count;
	if(!count)return;
	uint64_t base=rails[0].controller_base,size=rails[0].controller_size;
	for(size_t i=0;i<count;i++){
		if(rails[i].controller_base!=base){
			acpi_dt_warn("%s is on a second GPIO controller; not raised",fdt_get_name(fdt,rails[i].node,NULL));
			written[i]=true;
			continue;
		}
		written[i]=false;
		uint32_t at=rails[i].pin*rails[i].layout->pin_stride;
		fields[field_count++]=(aml_field_entry){rails[i].config_field,at+rails[i].layout->config_offset};
		fields[field_count++]=(aml_field_entry){rails[i].level_field,at+rails[i].layout->level_offset};
	}
	if(!field_count)return;
	/* Field units must be laid out in ascending offset. */
	for(size_t i=1;i<field_count;i++){
		aml_field_entry entry=fields[i];
		size_t above=i;
		for(;above>0&&fields[above-1].byte_offset>entry.byte_offset;above--)fields[above]=fields[above-1];
		fields[above]=entry;
	}
	aml_gen_operation_region(scope,REGULATOR_REGION_NAME,0,base,(uint32_t)size);
	aml_gen_field(scope,REGULATOR_REGION_NAME,fields,field_count);
	aml_bytes_init(&body);
	/* A rail waits for its vin-supply rail to be raised first. */
	for(size_t pass=0;pass<count&&done<count;pass++){
		bool progress=false;
		for(size_t i=0;i<count;i++){
			if(written[i]||regulator_supply_pending(fdt,rails[i].node,rails,written,count))continue;
			regulator_emit_enable(&body,&rails[i]);
			written[i]=true;
			progress=true;
			done++;
			acpi_dt_info("%s on gpio %u, driven %u",fdt_get_name(fdt,rails[i].node,NULL),rails[i].pin,rails[i].level);
		}
		if(!progress)break;
	}
	for(size_t i=0;i<count;i++)
		if(!written[i])acpi_dt_warn("%s is in a vin-supply cycle; not raised",fdt_get_name(fdt,rails[i].node,NULL));
	aml_bytes_append_bytes(&context->system_init,&body);
	aml_bytes_free(&body);
	acpi_dt_info("%u of %u fixed regulators raised in \\_SB._INI",(unsigned)done,(unsigned)claimed);
}

static const char*const regulator_compatible[]={"regulator-fixed",NULL};

const acpi_dt_driver acpi_dt_driver_regulator={
	.name="regulators",
	.compatible=regulator_compatible,
	.begin=regulator_begin,
	.add=regulator_add,
	.end=regulator_end,
};
