/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Switch the pins published serial engines use to their functions, from \_SB._INI. */

#include"../acpi-dt.h"
#include"pinctrl.h"
#include<stdlib.h>

#define PINCTRL_MAX_PINS 64
#define PINCTRL_NAME_LENGTH 5
#define PINCTRL_REGION "PINC"
#define PINCTRL_PIN_STRIDE 0x1000
#define PINCTRL_PULL_MASK 0x3
#define PINCTRL_PULL_NONE 0x0
#define PINCTRL_PULL_DOWN 0x1
#define PINCTRL_PULL_UP 0x3
#define PINCTRL_MUX_SHIFT 2
#define PINCTRL_MUX_MASK (0xfU<<PINCTRL_MUX_SHIFT)
#define PINCTRL_DRIVE_SHIFT 6
#define PINCTRL_DRIVE_MASK (0x7U<<PINCTRL_DRIVE_SHIFT)
#define PINCTRL_GPIO_PREFIX "gpio"

static const char*const pinctrl_devices[]={
	"qcom,geni-i2c",
	"qcom,geni-i2c-master-hub",
	"qcom,geni-spi",
	"qcom,geni-uart",
	"gpio-keys",
};

static const char*const pinctrl_cards[]={"qcom,sm8750-sndcard"};

typedef struct pinctrl_pin{
	uint32_t pin;
	uint32_t mask;
	uint32_t value;
	char field[PINCTRL_NAME_LENGTH];
}pinctrl_pin;

typedef struct pinctrl_state{
	pinctrl_pin pins[PINCTRL_MAX_PINS];
	size_t pin_count;
	int controller;
	const acpi_pin_controller*table;
	aml_field_entry fields[PINCTRL_MAX_PINS];
}pinctrl_state;

static void pinctrl_name(char*name,uint32_t pin){
	static const char hex[]="0123456789ABCDEF";
	name[0]='P';
	name[1]=hex[(pin>>8)&0xf];
	name[2]=hex[(pin>>4)&0xf];
	name[3]=hex[pin&0xf];
	name[4]=0;
}

/* Every pin must sit on the one controller the first group found. */
static bool pinctrl_controller_for(pinctrl_state*state,const void*fdt,int group){
	for(int node=acpi_dt_parent(fdt,group);node>=0;node=acpi_dt_parent(fdt,node))
		for(size_t i=0;i<acpi_pin_controller_count;i++){
			if(!acpi_dt_is_compatible(fdt,node,acpi_pin_controllers[i]->compatible))continue;
			if(state->controller>=0&&state->controller!=node)return false;
			state->controller=node;
			state->table=acpi_pin_controllers[i];
			return true;
		}
	return false;
}

/* PMIC pins sit behind SPMI, which _INI cannot reach; firmware has set them up. */
static bool pinctrl_on_mmio(const void*fdt,int group){
	for(int node=acpi_dt_parent(fdt,group);node>=0;node=acpi_dt_parent(fdt,node))
		if(fdt_getprop(fdt,node,"gpio-controller",NULL))return acpi_dt_is_mmio(fdt,node);
	return true;
}

static bool pinctrl_mux(const pinctrl_state*state,const char*function,uint32_t pin,uint32_t*mux){
	for(size_t i=0;i<state->table->count;i++){
		const acpi_pin_function*entry=state->table->functions+i;
		if(pin<entry->first||pin>entry->last||strcmp(entry->function,function))continue;
		*mux=entry->mux;
		return true;
	}
	return false;
}

static void pinctrl_record(pinctrl_state*state,const void*fdt,int device,uint32_t pin,uint32_t mask,uint32_t value){
	for(size_t i=0;i<state->pin_count;i++){
		if(state->pins[i].pin!=pin)continue;
		if(state->pins[i].mask!=mask||state->pins[i].value!=value)
			acpi_dt_warn("%s sets gpio%u differently from an earlier device; the first one stands",fdt_get_name(fdt,device,NULL),pin);
		return;
	}
	if(state->pin_count>=PINCTRL_MAX_PINS)return;
	pinctrl_pin*entry=state->pins+state->pin_count++;
	entry->pin=pin;
	entry->mask=mask;
	entry->value=value;
	pinctrl_name(entry->field,pin);
}

static void pinctrl_read_group(pinctrl_state*state,const void*fdt,int device,int group){
	const char*function,*pin;
	uint32_t mask,value,mux,number;
	uint64_t drive;
	int count,length;
	function=fdt_getprop(fdt,group,"function",&length);
	count=fdt_stringlist_count(fdt,group,"pins");
	if(!function||count<=0)return;
	if(!pinctrl_on_mmio(fdt,group))return;
	if(!pinctrl_controller_for(state,fdt,group)){
		acpi_dt_warn("%s uses a pin controller this build has no selectors for",fdt_get_name(fdt,device,NULL));
		return;
	}
	mask=PINCTRL_MUX_MASK;
	value=0;
	if(!acpi_dt_get_integer(fdt,group,"drive-strength",&drive)&&drive>=2&&drive<=16&&!(drive&1)){
		mask|=PINCTRL_DRIVE_MASK;
		value|=((uint32_t)(drive/2)-1)<<PINCTRL_DRIVE_SHIFT;
	}
	if(fdt_getprop(fdt,group,"bias-pull-up",NULL)){
		mask|=PINCTRL_PULL_MASK;
		value|=PINCTRL_PULL_UP;
	}else if(fdt_getprop(fdt,group,"bias-pull-down",NULL)){
		mask|=PINCTRL_PULL_MASK;
		value|=PINCTRL_PULL_DOWN;
	}else if(fdt_getprop(fdt,group,"bias-disable",NULL)){
		mask|=PINCTRL_PULL_MASK;
		value|=PINCTRL_PULL_NONE;
	}
	for(int index=0;index<count;index++){
		pin=fdt_stringlist_get(fdt,group,"pins",index,NULL);
		if(!pin||strncmp(pin,PINCTRL_GPIO_PREFIX,strlen(PINCTRL_GPIO_PREFIX)))continue;
		number=0;
		for(const char*digit=pin+strlen(PINCTRL_GPIO_PREFIX);*digit>='0'&&*digit<='9';digit++)
			number=number*10+(uint32_t)(*digit-'0');
		if(!pinctrl_mux(state,function,number,&mux)){
			acpi_dt_warn("%s wants %s on %s, which this table does not map",fdt_get_name(fdt,device,NULL),function,pin);
			continue;
		}
		pinctrl_record(state,fdt,device,number,mask,value|(mux<<PINCTRL_MUX_SHIFT));
	}
}

static void pinctrl_read_device(pinctrl_state*state,const void*fdt,int node){
	const uint32_t*states;
	int length,pin_state,group;
	states=fdt_getprop(fdt,node,"pinctrl-0",&length);
	if(!states||length<=0)return;
	for(int index=0;index<length/(int)sizeof(uint32_t);index++){
		pin_state=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(states[index]));
		if(pin_state<0)continue;
		if(fdt_getprop(fdt,pin_state,"pins",NULL)){
			pinctrl_read_group(state,fdt,node,pin_state);
			continue;
		}
		fdt_for_each_subnode(group,fdt,pin_state)pinctrl_read_group(state,fdt,node,group);
	}
}

static bool pinctrl_wanted(const void*fdt,int node){
	for(size_t i=0;i<ARRAY_SIZE(pinctrl_devices);i++)if(acpi_dt_is_compatible(fdt,node,pinctrl_devices[i]))return true;
	return false;
}

static void pinctrl_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_field_entry entry;
	aml_bytes field,mask,value,expression;
	uint64_t base,size;
	size_t above;
	int node;
	pinctrl_state*state=calloc(1,sizeof(*state));
	if(!state){
		scope->error=ENOMEM;
		return;
	}
	state->controller=-1;
	for(size_t i=0;i<context->namespace.count;i++){
		node=context->namespace.entries[i].node;
		if(pinctrl_wanted(context->fdt,node))pinctrl_read_device(state,context->fdt,node);
	}
	for(size_t i=0;i<ARRAY_SIZE(pinctrl_cards);i++){
		node=acpi_dt_find_compatible(context->fdt,pinctrl_cards[i]);
		if(node>=0&&acpi_dt_is_enabled(context->fdt,node))pinctrl_read_device(state,context->fdt,node);
	}
	if(!state->pin_count||acpi_dt_get_reg(context->fdt,state->controller,0,&base,&size)){
		free(state);
		return;
	}
	for(size_t i=0;i<state->pin_count;i++){
		state->fields[i].name=state->pins[i].field;
		state->fields[i].byte_offset=state->pins[i].pin*PINCTRL_PIN_STRIDE;
	}
	for(size_t i=1;i<state->pin_count;i++){
		entry=state->fields[i];
		for(above=i;above>0&&state->fields[above-1].byte_offset>entry.byte_offset;above--)state->fields[above]=state->fields[above-1];
		state->fields[above]=entry;
	}
	aml_gen_operation_region(scope,PINCTRL_REGION,0,base,(uint32_t)size);
	aml_gen_field(scope,PINCTRL_REGION,state->fields,state->pin_count);
	for(size_t i=0;i<state->pin_count;i++){
		const pinctrl_pin*pin=state->pins+i;
		aml_bytes_init(&field);
		aml_bytes_init(&mask);
		aml_bytes_init(&value);
		aml_bytes_init(&expression);
		aml_gen_name_ref(&field,pin->field);
		aml_gen_integer(&mask,(uint32_t)~pin->mask);
		aml_gen_integer(&value,pin->value);
		aml_gen_and(&expression,&field,&mask,&field);
		aml_gen_or(&expression,&field,&value,&field);
		aml_bytes_append_bytes(&context->system_init,&expression);
		aml_bytes_free(&expression);
		aml_bytes_free(&value);
		aml_bytes_free(&mask);
		aml_bytes_free(&field);
		acpi_dt_info("gpio%u takes 0x%x under mask 0x%x",pin->pin,pin->value,pin->mask);
	}
	acpi_dt_info("%u pins switched to their serial engines in \\_SB._INI",(unsigned)state->pin_count);
	free(state);
}

const acpi_dt_driver acpi_dt_driver_pinctrl={
	.name="pinctrl",
	.end=pinctrl_end,
};
