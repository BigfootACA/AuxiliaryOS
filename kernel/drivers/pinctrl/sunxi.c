/*
 * Minimal Allwinner sunxi GPIO/pinctrl provider.
 *
 * The H3 uses the common sunxi GPIO register layout.  This driver keeps the
 * device-tree group/function model and GPIO ABI used by the rest of the
 * kernel, while intentionally omitting interrupt routing until a consumer
 * asks for GPIO IRQs.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/mmio.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/clock.h>
#include<kernel/gpio.h>
#include<kernel/pinctrl.h>

#define SUNXI_MAX_GROUPS 64
#define SUNXI_MAX_GROUP_PINS 16
#define SUNXI_MAIN_BANKS 8
#define SUNXI_R_BANKS 1
#define SUNXI_BANK_SIZE 0x24
#define SUNXI_MUX 0x00
#define SUNXI_DATA 0x10
#define SUNXI_DLEVEL 0x14
#define SUNXI_PULL 0x1c

static const char*const sunxi_functions[]={
	"gpio_in","gpio_out","uart0","uart1","uart2","uart3",
	"i2c0","i2c1","i2c2","spi0","spi1","mmc0","mmc1",
	"mmc2","emac","csi","spdif","i2s0","i2s1","i2s2",
	"s_i2c","s_uart","s_cir_rx","s_pwm","pwm","ir",
};

struct sunxi_pinctrl_data{
	uintn_t base;
	clk*clock;
	unsigned banks;
	bool rtc;
	gpio_chip chip;
	pinctrl_dev*pctldev;
	pinctrl_desc desc;
	pinctrl_pin_desc pins[SUNXI_MAIN_BANKS*32];
	char pin_names[SUNXI_MAIN_BANKS*32][8];
	unsigned group_pins[SUNXI_MAX_GROUPS][SUNXI_MAX_GROUP_PINS];
	unsigned group_count;
	unsigned group_sizes[SUNXI_MAX_GROUPS];
	char group_names[SUNXI_MAX_GROUPS][32];
	const char*group_name_ptrs[SUNXI_MAX_GROUPS];
};

static inline uint32_t sunxi_read(struct sunxi_pinctrl_data*d,unsigned off){
	return mmio_read32((void*)(d->base+off));
}

static inline void sunxi_write(struct sunxi_pinctrl_data*d,unsigned off,uint32_t v){
	mmio_write32((void*)(d->base+off),v);
}

static inline unsigned sunxi_bank(unsigned offset){return offset/32;}
static inline unsigned sunxi_pin(unsigned offset){return offset%32;}

static uint32_t sunxi_mux_read(struct sunxi_pinctrl_data*d,unsigned offset){
	unsigned pin=sunxi_pin(offset);
	return (sunxi_read(d,sunxi_bank(offset)*SUNXI_BANK_SIZE+SUNXI_MUX+
		(pin/8)*4)>>(4*(pin%8)))&0xf;
}

static void sunxi_mux_write(struct sunxi_pinctrl_data*d,unsigned offset,unsigned mux){
	unsigned pin=sunxi_pin(offset),off=sunxi_bank(offset)*SUNXI_BANK_SIZE+
		SUNXI_MUX+(pin/8)*4;
	uint32_t v=sunxi_read(d,off),shift=4*(pin%8);
	v=(v&~(0xf<<shift))|((mux&0xf)<<shift);
	sunxi_write(d,off,v);
}

static int sunxi_gpio_request(gpio_chip*chip,unsigned offset){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	return d&&offset<chip->ngpio?0:EINVAL;
}

static void sunxi_gpio_free(gpio_chip*chip,unsigned offset){(void)chip;(void)offset;}

static int sunxi_gpio_direction(gpio_chip*chip,unsigned offset){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	if(!d||offset>=chip->ngpio)return EINVAL;
	return sunxi_mux_read(d,offset)==1?GPIO_DIRECTION_OUTPUT:GPIO_DIRECTION_INPUT;
}

static int sunxi_gpio_input(gpio_chip*chip,unsigned offset){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	if(!d||offset>=chip->ngpio)return EINVAL;
	sunxi_mux_write(d,offset,0);
	return 0;
}

static int sunxi_gpio_output(gpio_chip*chip,unsigned offset,bool value){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	unsigned pin;
	uint32_t off,v;
	if(!d||offset>=chip->ngpio)return EINVAL;
	pin=sunxi_pin(offset);
	off=sunxi_bank(offset)*SUNXI_BANK_SIZE+SUNXI_DATA;
	v=sunxi_read(d,off);
	v=value?(v|BIT(pin)):(v&~BIT(pin));
	sunxi_write(d,off,v);
	sunxi_mux_write(d,offset,1);
	return 0;
}

static int sunxi_gpio_get(gpio_chip*chip,unsigned offset){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	if(!d||offset>=chip->ngpio)return EINVAL;
	return !!(sunxi_read(d,sunxi_bank(offset)*SUNXI_BANK_SIZE+SUNXI_DATA)&
		BIT(sunxi_pin(offset)));
}

static int sunxi_gpio_set(gpio_chip*chip,unsigned offset,bool value){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	unsigned pin;
	uint32_t off,v;
	if(!d||offset>=chip->ngpio)return EINVAL;
	pin=sunxi_pin(offset);
	off=sunxi_bank(offset)*SUNXI_BANK_SIZE+SUNXI_DATA;
	v=sunxi_read(d,off);
	v=value?(v|BIT(pin)):(v&~BIT(pin));
	sunxi_write(d,off,v);
	return 0;
}

static int sunxi_gpio_config(gpio_chip*chip,unsigned offset,unsigned flags){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	unsigned pin,shift,bank;
	uint32_t off,v,pull=0;
	if(!d||offset>=chip->ngpio)return EINVAL;
	if(flags&GPIO_PULL_UP)pull=1;
	else if(flags&GPIO_PULL_DOWN)pull=2;
	bank=sunxi_bank(offset),pin=sunxi_pin(offset);
	off=bank*SUNXI_BANK_SIZE+SUNXI_PULL+(pin/16)*4;
	shift=2*(pin%16);
	v=sunxi_read(d,off);
	v=(v&~(3<<shift))|(pull<<shift);
	sunxi_write(d,off,v);
	return 0;
}

static int sunxi_gpio_xlate(gpio_chip*chip,const uint32_t*args,unsigned count,
	unsigned*offset,unsigned*flags){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	if(!d||!args||count<2||!offset||!flags||args[0]>=d->banks||args[1]>=32)
		return EINVAL;
	*offset=args[0]*32+args[1];
	*flags=count>2?args[2]:0;
	return 0;
}

static const gpio_ops sunxi_gpio_ops={
	.request=sunxi_gpio_request,.free=sunxi_gpio_free,
	.get_direction=sunxi_gpio_direction,.direction_input=sunxi_gpio_input,
	.direction_output=sunxi_gpio_output,.get=sunxi_gpio_get,.set=sunxi_gpio_set,
	.set_config=sunxi_gpio_config,.of_xlate=sunxi_gpio_xlate,
};

static int sunxi_function_index(const char*name){
	unsigned i;
	if(!name)return -1;
	for(i=0;i<ARRAYLEN(sunxi_functions);i++)
		if(strcmp(name,sunxi_functions[i])==0)return (int)i;
	return -1;
}

static int sunxi_parse_pin(const char*name,bool rtc,unsigned*offset);

static unsigned sunxi_function_mux(const char*name,unsigned pin){
	unsigned bank=pin/32;
	if(!name)return 0;
	if(strcmp(name,"gpio_out")==0)return 1;
	if(strcmp(name,"gpio_in")==0)return 0;
	if(strncmp(name,"s_",2)==0)return 2;
	if(strcmp(name,"spi0")==0)return 3;
	if(strcmp(name,"spi1")==0)return 2;
	if(strcmp(name,"mmc2")==0)return 3;
	if(strcmp(name,"mmc0")==0||strcmp(name,"mmc1")==0)return 2;
	if(strcmp(name,"i2c1")==0||strcmp(name,"i2c2")==0)return 3;
	if(strcmp(name,"uart0")==0)return bank==5?3:2;
	if(strcmp(name,"uart3")==0)return 3;
	if(strcmp(name,"uart1")==0||strcmp(name,"uart2")==0)return 2;
	if(strcmp(name,"emac")==0||strcmp(name,"csi")==0)return 2;
	return 2;
}

static int sunxi_group_count(pinctrl_dev*p){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	return d?(int)d->group_count:EINVAL;
}

static const char*sunxi_group_name(pinctrl_dev*p,unsigned selector){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	return d&&selector<d->group_count?d->group_name_ptrs[selector]:NULL;
}

static int sunxi_group_pins(pinctrl_dev*p,unsigned selector,const unsigned**pins,unsigned*num){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	if(!d||selector>=d->group_count||!pins||!num)return EINVAL;
	*pins=d->group_pins[selector],*num=d->group_sizes[selector];
	return 0;
}

static int sunxi_function_count(pinctrl_dev*p){(void)p;return ARRAYLEN(sunxi_functions);}
static const char*sunxi_function_name(pinctrl_dev*p,unsigned selector){
	(void)p;
	return selector<ARRAYLEN(sunxi_functions)?sunxi_functions[selector]:NULL;
}
static int sunxi_function_groups(pinctrl_dev*p,unsigned selector,const char*const**groups,unsigned*num){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	if(!d||selector>=ARRAYLEN(sunxi_functions)||!groups||!num)return EINVAL;
	*groups=d->group_name_ptrs,*num=d->group_count;
	return 0;
}

static int sunxi_set_mux(pinctrl_dev*p,unsigned function,unsigned group){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	unsigned i;
	if(!d||function>=ARRAYLEN(sunxi_functions)||group>=d->group_count)return EINVAL;
	for(i=0;i<d->group_sizes[group];i++)
		sunxi_mux_write(d,d->group_pins[group][i],
			sunxi_function_mux(sunxi_functions[function],d->group_pins[group][i]));
	return 0;
}

static int sunxi_pin_config(pinctrl_dev*p,unsigned pin,enum pin_config_param param,uint32_t argument){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	unsigned shift,bank;
	uint32_t off,v,pull=0;
	if(!d||pin>=d->chip.ngpio)return EINVAL;
	if(param==PIN_CONFIG_OUTPUT){sunxi_gpio_output(&d->chip,pin,!!argument);return 0;}
	if(param==PIN_CONFIG_INPUT_ENABLE){sunxi_gpio_input(&d->chip,pin);return 0;}
	if(param==PIN_CONFIG_OUTPUT_ENABLE){sunxi_mux_write(d,pin,1);return 0;}
	if(param==PIN_CONFIG_BIAS_PULL_UP)pull=1;
	else if(param==PIN_CONFIG_BIAS_PULL_DOWN)pull=2;
	else if(param==PIN_CONFIG_BIAS_DISABLE)pull=0;
	else if(param==PIN_CONFIG_DRIVE_STRENGTH){
		unsigned level=argument>=40?3:argument>=30?2:argument>=20?1:0;
		bank=sunxi_bank(pin),shift=2*(sunxi_pin(pin)%16);
		off=bank*SUNXI_BANK_SIZE+SUNXI_DLEVEL+(sunxi_pin(pin)/16)*4;
		v=sunxi_read(d,off);
		v=(v&~(3<<shift))|(level<<shift);
		sunxi_write(d,off,v);
		return 0;
	}else if(param!=PIN_CONFIG_DRIVE_OPEN_DRAIN&&param!=PIN_CONFIG_DRIVE_OPEN_SOURCE)return ENOTSUP;
	bank=sunxi_bank(pin),shift=2*(sunxi_pin(pin)%16);
	off=bank*SUNXI_BANK_SIZE+SUNXI_PULL+(sunxi_pin(pin)/16)*4;
	v=sunxi_read(d,off);
	v=(v&~(3<<shift))|(pull<<shift);
	sunxi_write(d,off,v);
	return 0;
}

static int sunxi_dt_node_apply(pinctrl_dev*p,of_node*node){
	struct sunxi_pinctrl_data*d=pinctrl_get_drvdata(p);
	char*function;
	int fi,count,i,r=0;
	if(!d||!node)return EINVAL;
	function=of_read_string(node,"function",NULL);
	fi=sunxi_function_index(function);
	if(function)free(function);
	if(fi<0)return ENOENT;
	count=of_count_string(node,"pins");
	if(count<=0)return EINVAL;
	for(i=0;i<count;i++){
		char*name=of_read_string_index(node,"pins",i,NULL);
		unsigned pin;
		if(!name||sunxi_parse_pin(name,d->rtc,&pin)!=0){free(name);return EINVAL;}
		sunxi_mux_write(d,pin,sunxi_function_mux(sunxi_functions[fi],pin));
		free(name);
	}
	if(of_count_u8(node,"bias-disable")>=0)
		for(i=0;i<count;i++){
			char*name=of_read_string_index(node,"pins",i,NULL);unsigned pin;
			if(name&&sunxi_parse_pin(name,d->rtc,&pin)==0)r=sunxi_pin_config(p,pin,PIN_CONFIG_BIAS_DISABLE,0);
			free(name);if(r)break;
		}
	if(!r&&of_count_u8(node,"bias-pull-up")>=0)
		for(i=0;i<count;i++){
			char*name=of_read_string_index(node,"pins",i,NULL);unsigned pin;
			if(name&&sunxi_parse_pin(name,d->rtc,&pin)==0)r=sunxi_pin_config(p,pin,PIN_CONFIG_BIAS_PULL_UP,1);
			free(name);if(r)break;
		}
	if(!r&&of_count_u8(node,"bias-pull-down")>=0)
		for(i=0;i<count;i++){
			char*name=of_read_string_index(node,"pins",i,NULL);unsigned pin;
			if(name&&sunxi_parse_pin(name,d->rtc,&pin)==0)r=sunxi_pin_config(p,pin,PIN_CONFIG_BIAS_PULL_DOWN,1);
			free(name);if(r)break;
		}
	if(!r){
		uint32_t strength;
		if(!of_read_u32(node,"drive-strength",&strength))
			for(i=0;i<count;i++){
				char*name=of_read_string_index(node,"pins",i,NULL);unsigned pin;
				if(name&&sunxi_parse_pin(name,d->rtc,&pin)==0)
					r=sunxi_pin_config(p,pin,PIN_CONFIG_DRIVE_STRENGTH,strength);
				free(name);if(r)break;
			}
	}
	return r;
}

static const pinctrl_ops sunxi_pinctrl_ops={
	.get_groups_count=sunxi_group_count,.get_group_name=sunxi_group_name,
	.get_group_pins=sunxi_group_pins,.get_functions_count=sunxi_function_count,
	.get_function_name=sunxi_function_name,.get_function_groups=sunxi_function_groups,
	.set_mux=sunxi_set_mux,.pin_config_set=sunxi_pin_config,
	.dt_node_apply=sunxi_dt_node_apply,
};

static int sunxi_parse_pin(const char*name,bool rtc,unsigned*offset){
	unsigned bank,pin=0,i;
	if(!name||name[0]!='P'||name[1]<'A'||name[1]>'Z')return EINVAL;
	if(rtc){if(name[1]!='L')return EINVAL;i=2;bank=0;}
	else{i=2;bank=(unsigned)(name[1]-'A');if(bank>=SUNXI_MAIN_BANKS)return EINVAL;}
	if(!name[i])return EINVAL;
	for(;name[i]>='0'&&name[i]<='9';i++)pin=pin*10U+(unsigned)(name[i]-'0');
	if(name[i]||pin>=32)return EINVAL;
	*offset=bank*32+pin;
	return 0;
}

static int sunxi_parse_groups(struct sunxi_pinctrl_data*d,device*dev){
	fdt tree=of_node_get_fdt(&dev->of);
	int child;
	if(!tree)return ENODEV;
	child=fdt_first_subnode(tree,dev->of.node);
	while(child>=0){
		of_node node={.fdt=dev->of.fdt,.node=child};
		int count,i;
		char*group;
		if(d->group_count>=SUNXI_MAX_GROUPS){child=fdt_next_subnode(tree,child);continue;}
		count=of_count_string(&node,"pins");
		if(count<=0){child=fdt_next_subnode(tree,child);continue;}
		if(count>SUNXI_MAX_GROUP_PINS)count=SUNXI_MAX_GROUP_PINS;
		group=of_get_name(&node,NULL);
		if(!group)return ENOMEM;
		strlcpy(d->group_names[d->group_count],group,sizeof(d->group_names[0]));
		free(group);
		d->group_name_ptrs[d->group_count]=d->group_names[d->group_count];
		for(i=0;i<count;i++){
			char*pin_name=of_read_string_index(&node,"pins",i,&(size_t){0});
			unsigned offset;
			if(!pin_name||sunxi_parse_pin(pin_name,d->rtc,&offset)!=0){free(pin_name);continue;}
			d->group_pins[d->group_count][d->group_sizes[d->group_count]++]=offset;
			free(pin_name);
		}
		d->group_count++;
		child=fdt_next_subnode(tree,child);
	}
	return 0;
}

static int sunxi_probe(device*dev){
	struct sunxi_pinctrl_data*d;
	unsigned i,limit;
	int r;
	if(!dev||!(d=dev->data)||!dev->res||!dev->res->length)return EINVAL;
	d->base=dev->res->base;
	d->rtc=dev->of.match&&dev->of.match->compatible&&
		strcmp(dev->of.match->compatible,"allwinner,sun8i-h3-r-pinctrl")==0;
	d->banks=d->rtc?SUNXI_R_BANKS:SUNXI_MAIN_BANKS;
	/* PIO registers are behind the APB gate described by the DT.  Keep it
	 * enabled for GPIO consumers and pinctrl state changes. */
	d->clock=clk_get(dev,"apb");
	if(!d->clock)return errno?:EPROBE_DEFER;
	if((r=clk_prepare_enable(d->clock))!=0){
		clk_put(d->clock);
		d->clock=NULL;
		return r;
	}
	limit=d->banks*32;
	for(i=0;i<limit;i++){
		unsigned bank=i/32,pin=i%32;
		snprintf(d->pin_names[i],sizeof(d->pin_names[i]),"P%c%u",
			d->rtc?'L':(char)('A'+bank),pin);
		d->pins[i]=(pinctrl_pin_desc){.number=i,.name=d->pin_names[i]};
	}
	d->chip=(gpio_chip){.label=dev->id,.dev=dev,.ops=&sunxi_gpio_ops,
		.driver_data=d,.ngpio=limit,.base=-1};
	if(gpiochip_add(&d->chip))return errno?:EIO;
	if(sunxi_parse_groups(d,dev)!=0){gpiochip_remove(&d->chip);return errno?:EIO;}
	d->desc=(pinctrl_desc){.name=dev->id,.pins=d->pins,.npins=limit,.ops=&sunxi_pinctrl_ops};
	if(!(d->pctldev=pinctrl_register(&d->desc,dev,d))){gpiochip_remove(&d->chip);return errno?:EIO;}
	return 0;
}

static of_match sunxi_pinctrl_of_match[]={
	{"allwinner,sun8i-h3-pinctrl",NULL},
	{"allwinner,sun8i-h3-r-pinctrl",NULL},
	{NULL,NULL},
};

static driver sunxi_pinctrl_driver={
	.id="sunxi-pinctrl",.name="Allwinner sunxi GPIO and pin controller",
	.type=DRIVER_PINCTRL,.data_size=sizeof(struct sunxi_pinctrl_data),
	.probe=sunxi_probe,.features={.mmio=true,.translatable=true},
	.of=sunxi_pinctrl_of_match,
};

REGISTER_DRIVER(sunxi_pinctrl_driver);
