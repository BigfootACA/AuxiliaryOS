/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Switch the pins published serial engines use to their functions, from \_SB._INI. */

#include<kernel/firmware/acpi-dt.h>
#include<kernel/soc/qcom/acpi.h>
#include"acpi.h"
#include<stdio.h>
#include<stdlib.h>

#define PINCTRL_MAX_PINS 256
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

static bool pinctrl_mux_named(const acpi_pin_controller*table,const char*function,size_t length,uint32_t pin,uint32_t*mux){
	for(size_t i=0;i<table->count;i++){
		const acpi_pin_function*entry=table->functions+i;
		if(pin<entry->first||pin>entry->last||strlen(entry->function)!=length||strncmp(entry->function,function,length))continue;
		*mux=entry->mux;
		return true;
	}
	return false;
}

static bool pinctrl_all_digits(const char*text){
	if(!*text)return false;
	while(*text>='0'&&*text<='9')text++;
	return !*text;
}

/*
 * Downstream trees name each lane, mirror and instance of a function on its
 * own (qup1_se6_l1, sdc4_clk_mira, cci_timer3) where the table has one
 * function at the same mux position; the pin still has to carry it.
 */
static bool pinctrl_mux(const acpi_pin_controller*table,const char*function,uint32_t pin,uint32_t*mux){
	size_t length=strlen(function);
	const char*suffix;
	if(pinctrl_mux_named(table,function,length,pin,mux))return true;
	if((suffix=strrchr(function,'_'))){
		bool lane=suffix[1]=='l'&&pinctrl_all_digits(suffix+2);
		bool mirror=!strncmp(suffix+1,"mir",3)&&suffix[4]&&!suffix[5];
		if((lane||mirror)&&pinctrl_mux_named(table,function,(size_t)(suffix-function),pin,mux))return true;
	}
	while(length&&function[length-1]>='0'&&function[length-1]<='9')length--;
	return length&&length<strlen(function)&&pinctrl_mux_named(table,function,length,pin,mux);
}

/* The mux value that selects @function on @pin of the pin controller at @controller. */
bool acpi_pin_function_mux(const void*fdt,int controller,const char*function,uint32_t pin,uint32_t*mux){
	for(size_t i=0;i<acpi_pin_controller_count;i++)
		if(acpi_dt_is_compatible(fdt,controller,acpi_pin_controllers[i]->compatible))
			return pinctrl_mux(acpi_pin_controllers[i],function,pin,mux);
	return false;
}

/* How many pins the controller at @controller has: its table's plain GPIO function spans them all. */
uint32_t acpi_pin_count(const void*fdt,int controller){
	uint32_t pins=0;
	for(size_t i=0;i<acpi_pin_controller_count;i++){
		const acpi_pin_controller*table=acpi_pin_controllers[i];
		if(!acpi_dt_is_compatible(fdt,controller,table->compatible))continue;
		for(size_t entry=0;entry<table->count;entry++)
			if(!strcmp(table->functions[entry].function,PINCTRL_GPIO_PREFIX)&&table->functions[entry].last+1U>pins)
				pins=table->functions[entry].last+1U;
		break;
	}
	return pins;
}

#ifdef DSDT_CAMERA_POWER
static bool tlmm_reserved(const void*fdt,int controller,uint32_t pin){
	int length;
	const uint32_t*cells=fdt_getprop(fdt,controller,"qcom,gpios-reserved",&length);
	if(cells){
		if(length%sizeof(*cells))return true;
		for(size_t i=0;i<(size_t)length/sizeof(*cells);i++)
			if(fdt32_to_cpu(cells[i])==pin)return true;
	}
	cells=fdt_getprop(fdt,controller,"gpio-reserved-ranges",&length);
	if(!cells)return false;
	if(length%(2*sizeof(*cells)))return true;
	for(size_t i=0;i<(size_t)length/sizeof(*cells);i+=2){
		uint32_t base=fdt32_to_cpu(cells[i]);
		if(pin>=base&&pin-base<fdt32_to_cpu(cells[i+1]))return true;
	}
	return false;
}

/* Both flat bindings and split mux/config nodes describe a pin by name.
 * Collect only alternate functions here. GPIO consumers own their levels. */
static bool tlmm_merge_group(const void*fdt,int controller,int group,bool config,
                             dsdt_tlmm_pin*pins,size_t capacity,size_t*count){
	int length;
	const char*function=fdt_getprop(fdt,group,"function",&length);
	if(!config&&(!function||!length||function[length-1]||!strcmp(function,"gpio")))return true;
	int n=fdt_stringlist_count(fdt,group,"pins");
	if(n<0)return false;
	for(int i=0;i<n;i++){
		const char*name=fdt_stringlist_get(fdt,group,"pins",i,NULL);
		if(!name||strncmp(name,"gpio",4)||!pinctrl_all_digits(name+4))return false;
		uint32_t pin=0;
		for(const char*s=name+4;*s;s++){
			pin=pin*10+(uint32_t)(*s-'0');
			if(pin>UINT16_MAX)return false;
		}
		size_t slot=0;
		while(slot<*count&&pins[slot].number!=pin)slot++;
		if(!config){
			uint32_t mux;
			if(slot!=*count||slot==capacity||tlmm_reserved(fdt,controller,pin)||
			   !acpi_pin_function_mux(fdt,controller,function,pin,&mux)||!mux||mux>15)return false;
			pins[slot]=(dsdt_tlmm_pin){function,(uint16_t)pin,(uint8_t)mux,0,0};
			(*count)++;
		}else if(slot<*count){
			uint64_t ma;
			if(fdt_getprop(fdt,group,"drive-strength",NULL)){
				if(acpi_dt_get_integer(fdt,group,"drive-strength",&ma)||ma<2||ma>16||(ma&1))return false;
				pins[slot].drive=(uint8_t)(ma/2-1);
			}
			bool up=fdt_getprop(fdt,group,"bias-pull-up",NULL)!=NULL;
			bool down=fdt_getprop(fdt,group,"bias-pull-down",NULL)!=NULL;
			bool none=fdt_getprop(fdt,group,"bias-disable",NULL)!=NULL;
			if(up+down+none>1)return false;
			if(up||down||none)pins[slot].pull=up?PINCTRL_PULL_UP:down?PINCTRL_PULL_DOWN:PINCTRL_PULL_NONE;
		}
	}
	return true;
}

int dsdt_tlmm_state(const void*fdt,int node,const char*name,dsdt_tlmm_pin*pins,size_t capacity){
	char property[32];
	int len,controller=-1;
	int index=fdt_stringlist_search(fdt,node,"pinctrl-names",name);
	if(index<0)return -ENOENT;
	snprintf(property,sizeof(property),"pinctrl-%d",index);
	const uint32_t*states=fdt_getprop(fdt,node,property,&len);
	if(!states||len<=0||len%sizeof(*states))return -EINVAL;
	size_t count=0;
	for(unsigned pass=0;pass<2;pass++)for(size_t i=0;i<(size_t)len/sizeof(*states);i++){
		int state=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(states[i])),group;
		if(state<0||!acpi_dt_is_enabled(fdt,state))return -EINVAL;
		int owner=acpi_dt_parent(fdt,state);
		while(owner>0&&!fdt_getprop(fdt,owner,"gpio-controller",NULL))owner=acpi_dt_parent(fdt,owner);
		if(owner<=0||!acpi_dt_is_mmio(fdt,owner)||!acpi_pin_count(fdt,owner)||
		   (controller>=0&&controller!=owner))return -EINVAL;
		controller=owner;
		if(fdt_getprop(fdt,state,"pins",NULL)){
			if(!tlmm_merge_group(fdt,owner,state,pass!=0,pins,capacity,&count))return -EINVAL;
		}else fdt_for_each_subnode(group,fdt,state){
			if(!acpi_dt_is_enabled(fdt,group))continue;
			if(!tlmm_merge_group(fdt,owner,group,pass!=0,pins,capacity,&count))return -EINVAL;
		}
	}
	return (int)count;
}
#endif

static void pinctrl_record(pinctrl_state*state,const void*fdt,int device,uint32_t pin,uint32_t mask,uint32_t value){
	for(size_t i=0;i<state->pin_count;i++){
		if(state->pins[i].pin!=pin)continue;
		if(state->pins[i].mask!=mask||state->pins[i].value!=value)
			acpi_dt_warn("%s sets gpio%u differently from an earlier device; the first one stands",fdt_get_name(fdt,device,NULL),pin);
		return;
	}
	if(state->pin_count>=PINCTRL_MAX_PINS){
		acpi_dt_warn("%s's gpio%u is one more pin than fits; it is not set up",fdt_get_name(fdt,device,NULL),pin);
		return;
	}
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
		if(!pinctrl_mux(state->table,function,number,&mux)){
			acpi_dt_warn("%s wants %s on %s, which this table does not map",fdt_get_name(fdt,device,NULL),function,pin);
			continue;
		}
		pinctrl_record(state,fdt,device,number,mask,value|(mux<<PINCTRL_MUX_SHIFT));
	}
}

static void pinctrl_read_device(pinctrl_state*state,const void*fdt,int node){
	const uint32_t*states;
	char name[32];
	int length,pin_state,group;
	// a vendor tree's default leaves the pins as GPIOs until the port is opened
	int active=fdt_stringlist_search(fdt,node,"pinctrl-names","active");
	snprintf(name,sizeof(name),"pinctrl-%d",active>0?active:0);
	states=fdt_getprop(fdt,node,name,&length);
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

const driver_acpi_ops qcom_pinctrl_acpi={
	.dt_order=ACPI_DT_PINCTRL,
	.dt_end=pinctrl_end,
};
