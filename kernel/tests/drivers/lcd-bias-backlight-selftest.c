/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Downstream LCD bias and backlight nodes ("bias", "i2c-backlight") name no
 * chip: the vendor display driver tells its candidates apart by an id. On an
 * I2C register model, the chip with the expected id binds and is programmed,
 * any other chip at such a node is left unbound and unwritten.
 */
#define TAG "lcd-bias-backlight-test"
#include"../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/power/regulator.h>
#include<kernel/interaction/display/backlight.h>
#include<kernel/interaction/display/display-frame.h>
#include<kernel/task/task.h>
#include<kernel/firmware/acpi-dt.h>
#include<kernel/tests/selftest.h>

#define CHIPS 5U
#define BIAS 0U
#define OTHER_BIAS 1U
#define BACKLIGHT 2U
#define OTHER_BACKLIGHT 3U
#define WAITING_BIAS 4U

static const uint16_t chip_addrs[CHIPS]={0x3e,0x3f,0x76,0x11,0x41};
static const char*const chip_names[CHIPS]={"bias@3e","bias@3f","bl@76","bl@11","bias@41"};
static const char*const chip_compatibles[CHIPS]={"bias","bias","i2c-backlight","i2c-backlight","bias"};

/* Pin state events share the write log under this chip number. */
#define PINS 0xffU
#define PIN_ENP_ACTIVE 0U
#define PIN_ENN_ACTIVE 1U
static const char*const pin_states[]={"enp_active","enn_active","enp_sleep","enn_sleep"};
/* The backlight's default state raises HWEN; the chip loads its defaults a moment later. */
#define PIN_HWEN_ACTIVE 8U
#define HWEN_PHANDLE 30U
#define HWEN_LOAD_NS 2000000U

typedef struct write_entry{
	uint8_t chip;
	uint8_t reg;
	uint8_t val;
}write_entry;

typedef struct bias_fixture{
	uint32_t storage[1024];
	fdt tree;
	i2c_adapter adapter;
	i2c_adapter empty_adapter;
	device bus_dev;
	device empty_bus_dev;
	device pins_dev;
	pinctrl_dev*pins;
	i2c_client clients[CHIPS];
	i2c_client absent_bl;
	i2c_client absent_aw;
	i2c_client late;
	i2c_client probing;
	uint8_t regs[CHIPS][256];
	uint8_t positions[CHIPS];
	write_entry log[64];
	unsigned logged;
	bool hwen;
	uint64_t hwen_rose_ns;
	/* an always-on bias stays bound, and with it the bus and pins */
	bool kept;
	int empty_err;
}bias_fixture;

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
}

static int model_chip(uint16_t addr){
	for(unsigned i=0;i<CHIPS;i++)
		if(chip_addrs[i]==addr)return (int)i;
	return -1;
}

/* The AW99706 takes writes at once, but loads its defaults over them when it has powered up. */
static void backlight_power_up(bias_fixture*f){
	static const uint8_t defaults[][2]={{0x04,0x00},{0x05,0x00},{0x06,0xa9},{0x07,0x04},{0x0c,0x6c},{0x0d,0x7e}};
	if(!f->hwen_rose_ns||display_frame_now_ns()-f->hwen_rose_ns<HWEN_LOAD_NS)return;
	f->hwen_rose_ns=0;
	for(size_t i=0;i<ARRAY_SIZE(defaults);i++)f->regs[BACKLIGHT][defaults[i][0]]=defaults[i][1];
}

static int model_transfer(i2c_adapter*adapter,i2c_msg*messages,int count,int*done){
	bias_fixture*f=adapter->algo_data;
	*done=0;
	backlight_power_up(f);
	for(int i=0;i<count;i++){
		i2c_msg*m=&messages[i];
		int chip=model_chip(m->addr);
		if(chip<0)return ENXIO;
		if(m->flags&I2C_M_RD){
			for(unsigned j=0;j<m->len;j++)
				m->buf[j]=f->regs[chip][f->positions[chip]++];
			continue;
		}
		if(!m->len)continue;
		f->positions[chip]=m->buf[0];
		for(unsigned j=1;j<m->len;j++){
			uint8_t reg=f->positions[chip]++;
			f->regs[chip][reg]=m->buf[j];
			if(f->logged<ARRAY_SIZE(f->log))
				f->log[f->logged++]=(write_entry){(uint8_t)chip,reg,m->buf[j]};
		}
	}
	*done=count;
	return 0;
}

static uint32_t model_functions(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|I2C_FUNC_SMBUS_BYTE_DATA;
}

static int empty_transfer(i2c_adapter*adapter,i2c_msg*messages,int count,int*done){
	bias_fixture*f=adapter->algo_data;
	(void)messages;
	(void)count;
	*done=0;
	return f&&f->empty_err?f->empty_err:ENXIO;
}

static const i2c_algorithm empty_ops={
	.master_xfer=empty_transfer,
	.functionality=model_functions,
};

static int declining_bl_probe(i2c_client*client,const i2c_device_id*id){
	(void)client;
	(void)id;
	return ENOTSUP;
}

static const of_match declining_bl_matches[]={
	{"i2c-backlight",NULL},
	{NULL,NULL},
};

static i2c_driver declining_bl_driver={
	.name="lcd-bias-model-declining-bl",
	.of_match_table=declining_bl_matches,
	.probe=declining_bl_probe,
};

static const i2c_algorithm model_ops={
	.master_xfer=model_transfer,
	.functionality=model_functions,
};

static int pin_state_apply(pinctrl_dev*pins,of_node*node){
	bias_fixture*f=pinctrl_get_drvdata(pins);
	uint32_t id;
	int r=of_read_u32(node,"test-state",&id);
	if(r)return r;
	if(id==PIN_HWEN_ACTIVE&&!f->hwen){
		f->hwen=true;
		f->hwen_rose_ns=display_frame_now_ns();
	}
	if(f->logged<ARRAY_SIZE(f->log))
		f->log[f->logged++]=(write_entry){PINS,(uint8_t)id,0};
	return 0;
}

static const pinctrl_ops pin_ops={.dt_node_apply=pin_state_apply};
static const pinctrl_desc pin_desc={.name="lcd-bias-model-pins",.ops=&pin_ops};

/* The enp/enn states a downstream bias names, as children of a pin controller. */
static int pins_build(fdt tree,const char*name,uint32_t first_phandle){
	int pins=fdt_add_subnode(tree,0,name);
	if(pins<0)return EIO;
	for(unsigned i=0;i<ARRAY_SIZE(pin_states);i++){
		int state=fdt_add_subnode(tree,pins,pin_states[i]);
		if(state<0||fdt_setprop_u32(tree,state,"phandle",first_phandle+i))return EIO;
		if(fdt_setprop_u32(tree,state,"test-state",i))return EIO;
	}
	return 0;
}

static int name_pin_states(fdt tree,int node,uint32_t first_phandle){
	const char names[]="enp_active\0enn_active\0enp_sleep\0enn_sleep";
	if(fdt_setprop(tree,node,"pinctrl-names",names,sizeof(names)))return EIO;
	for(unsigned i=0;i<ARRAY_SIZE(pin_states);i++){
		char property[16];
		snprintf(property,sizeof(property),"pinctrl-%u",i);
		if(fdt_setprop_u32(tree,node,property,first_phandle+i))return EIO;
	}
	return 0;
}

static unsigned writes_to(bias_fixture*f,unsigned chip){
	unsigned count=0;
	for(unsigned i=0;i<f->logged;i++)
		if(f->log[i].chip==chip)count++;
	return count;
}

/* A downstream display, its controller and its panel, as qcom-dsi resolves them. */
static int dsi_fixture_build(fdt tree){
	int soc;
	int node;
	int timing;
	soc=fdt_add_subnode(tree,0,"soc");
	if(soc<0)return EIO;
	node=fdt_add_subnode(tree,soc,"controller@0");
	if(node<0||fdt_setprop_string(tree,node,"compatible","qcom,dsi-ctrl-hw-v2.2"))return EIO;
	if(fdt_setprop_u32(tree,node,"phandle",3)||fdt_setprop_u32(tree,node,"cell-index",0))return EIO;
	node=fdt_add_subnode(tree,soc,"panel");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",2))return EIO;
	if(fdt_setprop_string(tree,node,"qcom,mdss-dsi-panel-type","dsi_video_mode"))return EIO;
	timing=fdt_add_subnode(tree,node,"qcom,mdss-dsi-display-timings");
	if(timing<0||(timing=fdt_add_subnode(tree,timing,"timing@0"))<0)return EIO;
	if(fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-panel-width",1080))return EIO;
	if(fdt_setprop_u32(tree,timing,"qcom,mdss-dsi-panel-height",2400))return EIO;
	node=fdt_add_subnode(tree,soc,"display");
	if(node<0||fdt_setprop_string(tree,node,"compatible","qcom,dsi-display"))return EIO;
	if(fdt_setprop(tree,node,"qcom,dsi-display-active",NULL,0))return EIO;
	if(fdt_setprop_u32(tree,node,"qcom,dsi-ctrl",3)||fdt_setprop_u32(tree,node,"qcom,dsi-panel",2))return EIO;
	return 0;
}

/* What a client sees of itself from inside its own probe. */
static int probe_saw=EINVAL;

static int self_check_probe(i2c_client*client,const i2c_device_id*id){
	(void)id;
	probe_saw=i2c_client_probe_settled(&client->of_node);
	return ENODEV;
}

static const of_match self_check_matches[]={
	{"lcd-bias-model,self-check",NULL},
	{NULL,NULL},
};

static i2c_driver self_check_driver={
	.name="lcd-bias-model-self-check",
	.of_match_table=self_check_matches,
	.probe=self_check_probe,
};

/*
 * Status values of one size: the cases switch a bias in place, since growing
 * or shrinking the tree would move the nodes the registered clients cached.
 */
#define STATUS_OKAY "okay\0\0\0\0"
#define STATUS_DISABLED "disabled"

static int set_status(fdt tree,int node,const char*status){
	return fdt_setprop(tree,node,"status",status,sizeof(STATUS_DISABLED));
}

static int switch_status(fdt tree,const char*path,const char*status){
	int node=fdt_path_offset(tree,path);
	if(node<0)return EIO;
	return fdt_setprop_inplace(tree,node,"status",status,sizeof(STATUS_DISABLED))?EIO:0;
}

static int fixture_init(bias_fixture*f){
	int bus;
	int node;
	int r;
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage)))return EIO;
	/*
	 * Root nodes first: libfdt adds a subnode ahead of its siblings, so a
	 * root node added after /bus would move it under the cached offset.
	 */
	if(pins_build(f->tree,"pins",10))return EIO;
	node=fdt_add_subnode(f->tree,fdt_path_offset(f->tree,"/pins"),"hwen_active");
	if(node<0||fdt_setprop_u32(f->tree,node,"phandle",HWEN_PHANDLE)||fdt_setprop_u32(f->tree,node,"test-state",PIN_HWEN_ACTIVE))return EIO;
	if(pins_build(f->tree,"pins-late",20))return EIO;
	bus=fdt_add_subnode(f->tree,0,"bus");
	if(bus<0)return EIO;
	/* An I2C bus: one address cell, no size, as the address-qualified ACPI aliases expect. */
	if(fdt_setprop_u32(f->tree,bus,"#address-cells",1)||fdt_setprop_u32(f->tree,bus,"#size-cells",0))return EIO;
	for(unsigned i=0;i<CHIPS;i++){
		node=fdt_add_subnode(f->tree,bus,chip_names[i]);
		if(node<0||fdt_setprop_string(f->tree,node,"compatible",chip_compatibles[i]))return EIO;
		if(fdt_setprop_u32(f->tree,node,"reg",chip_addrs[i]))return EIO;
		if(i==BACKLIGHT&&(fdt_setprop_string(f->tree,node,"pinctrl-names","default")||
			fdt_setprop_u32(f->tree,node,"pinctrl-0",HWEN_PHANDLE)))return EIO;
		if(strcmp(chip_compatibles[i],"bias"))continue;
		/* The waiting bias names states of a pin controller that never registers. */
		if(name_pin_states(f->tree,node,i==WAITING_BIAS?20:10))return EIO;
		if(i==WAITING_BIAS&&set_status(f->tree,node,STATUS_OKAY))return EIO;
	}
	node=fdt_add_subnode(f->tree,bus,"self-check@42");
	if(node<0||fdt_setprop_string(f->tree,node,"compatible","lcd-bias-model,self-check"))return EIO;
	/* A bias whose client is not there yet: its adapter has not probed. */
	node=fdt_add_subnode(f->tree,bus,"bias@40");
	if(node<0||fdt_setprop_string(f->tree,node,"compatible","bias"))return EIO;
	if(fdt_setprop_u32(f->tree,node,"reg",0x40))return EIO;
	if(set_status(f->tree,node,STATUS_OKAY))return EIO;
	node=fdt_add_subnode(f->tree,bus,"absent-bl@11");
	if(node<0||fdt_setprop_string(f->tree,node,"compatible","i2c-backlight"))return EIO;
	if(fdt_setprop_u32(f->tree,node,"reg",0x11))return EIO;
	node=fdt_add_subnode(f->tree,bus,"absent-bl@76");
	if(node<0||fdt_setprop_string(f->tree,node,"compatible","i2c-backlight"))return EIO;
	if(fdt_setprop_u32(f->tree,node,"reg",0x76))return EIO;
	r=dsi_fixture_build(f->tree);
	if(r)return r;
	f->regs[BIAS][0x04]=0x01;
	f->regs[OTHER_BIAS][0x04]=0x02;
	f->regs[OTHER_BIAS][0x02]=0xf1;
	f->regs[WAITING_BIAS][0x04]=0x01;
	f->regs[BACKLIGHT][0x11]=0x07;
	f->regs[OTHER_BACKLIGHT][0x11]=0x20;
	f->regs[OTHER_BACKLIGHT][0x01]=0x20;
	f->adapter=(i2c_adapter){.nr=-1,.algo=&model_ops,.algo_data=f,.dev=&f->bus_dev};
	strlcpy(f->adapter.name,"lcd-bias-model-i2c",sizeof(f->adapter.name));
	r=i2c_add_adapter(&f->adapter);
	if(r)return r;
	f->empty_adapter=(i2c_adapter){.nr=-1,.algo=&empty_ops,.algo_data=f,.dev=&f->empty_bus_dev};
	strlcpy(f->empty_adapter.name,"lcd-bias-model-empty-i2c",sizeof(f->empty_adapter.name));
	r=i2c_add_adapter(&f->empty_adapter);
	if(r)return r;
	f->pins_dev=(device){.of={.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/pins")}};
	strlcpy(f->pins_dev.id,"lcd-bias-model-pins",sizeof(f->pins_dev.id));
	f->pins=pinctrl_register_node(&pin_desc,&f->pins_dev,f,&f->pins_dev.of);
	if(!f->pins)return errno?:EIO;
	for(unsigned i=0;i<CHIPS;i++){
		i2c_client*client=&f->clients[i];
		char path[32];
		snprintf(path,sizeof(path),"/bus/%s",chip_names[i]);
		client->adapter=&f->adapter;
		client->addr=chip_addrs[i];
		client->of_node=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,path)};
		snprintf(client->name,sizeof(client->name),"lcd-bias-model%u",i);
		r=i2c_register_client(client);
		if(r)return r;
	}
	f->absent_bl.adapter=&f->empty_adapter;
	f->absent_bl.addr=0x11;
	f->absent_bl.of_node=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/bus/absent-bl@11")};
	strlcpy(f->absent_bl.name,"lcd-bias-model-absent-bl",sizeof(f->absent_bl.name));
	r=i2c_register_client(&f->absent_bl);
	if(r)return r;
	f->absent_aw.adapter=&f->empty_adapter;
	f->absent_aw.addr=0x76;
	f->absent_aw.of_node=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/bus/absent-bl@76")};
	strlcpy(f->absent_aw.name,"lcd-bias-model-absent-aw",sizeof(f->absent_aw.name));
	r=i2c_register_client(&f->absent_aw);
	if(r)return r;
	return 0;
}

static bool output_on(bias_fixture*f,const char*output){
	char name[48];
	regulator*rail;
	bool on;
	snprintf(name,sizeof(name),"aw37503-%d-3e-%s",f->adapter.nr,output);
	rail=regulator_get(NULL,name);
	if(!rail)return false;
	on=regulator_is_enabled(rail)>0;
	regulator_put(rail);
	return on;
}

static void bias_cases(bias_fixture*f){
	static const write_entry table[]={
		{BIAS,0x00,0x15},{BIAS,0x01,0x12},{BIAS,0x03,0x43},{BIAS,0x04,0x09},
	};
	unsigned at=0;
	bool ordered=true;
	check(f->clients[BIAS].driver!=NULL,"a downstream bias whose id field matches binds");
	for(unsigned i=0;i<f->logged&&at<ARRAY_SIZE(table);i++){
		if(f->log[i].chip!=BIAS)continue;
		if(f->log[i].reg!=table[at].reg||f->log[i].val!=table[at].val)ordered=false;
		at++;
	}
	check(ordered&&at==ARRAY_SIZE(table)&&writes_to(f,BIAS)==ARRAY_SIZE(table),"the bias gets the vendor voltage table, in order");
	{
		unsigned table_end=0;
		unsigned enp=UINT_MAX;
		unsigned enn=UINT_MAX;
		for(unsigned i=0;i<f->logged;i++){
			if(f->log[i].chip==BIAS)table_end=i;
			else if(f->log[i].chip==PINS&&f->log[i].reg==PIN_ENP_ACTIVE&&enp==UINT_MAX)enp=i;
			else if(f->log[i].chip==PINS&&f->log[i].reg==PIN_ENN_ACTIVE&&enn==UINT_MAX)enn=i;
		}
		check(enp!=UINT_MAX&&enn!=UINT_MAX&&table_end<enp&&enp<enn,"the outputs turn on after the table, positive before negative");
	}
	check(output_on(f,"outp")&&output_on(f,"outn"),"both bias outputs are registered and on");
	check(f->clients[OTHER_BIAS].driver==NULL&&!writes_to(f,OTHER_BIAS),"another chip at a bias node is left unbound and unwritten");
}

static bool test_i2c_node_absent(void*ctx,int node){
	fdt*tree=ctx;
	of_node of={.fdt=tree,.node=node};
	return i2c_of_node_absent(&of);
}

static bool aml_contains(const aml_bytes*aml,const char*needle){
	size_t n=strlen(needle);
	if(!aml->data||aml->size<n)return false;
	for(size_t i=0;i+n<=aml->size;i++)
		if(!memcmp(aml->data+i,needle,n))return true;
	return false;
}

static void ktz8866_acpi_cases(bias_fixture*f){
	extern const driver_acpi_ops ktz8866_acpi;
	extern const driver_acpi_ops aw99706_acpi;
	acpi_dt_context*ctx=zalloc(sizeof(*ctx));
	int bus=fdt_path_offset(f->tree,"/bus");
	if(!ctx||bus<0){
		check(false,"setup ktz8866 ACPI context");
		free(ctx);
		return;
	}
	ctx->fdt=f->tree;
	acpi_namespace_init(&ctx->namespace);
	(void)acpi_namespace_record(&ctx->namespace,bus,DSDT_SYSTEM_BUS,"I2C0");
	ctx->services.absent=test_i2c_node_absent;
	ctx->services.context=&f->tree;

	/*
	 * The registered drivers include the real AW99706 driver, which matches
	 * i2c-backlight and has no ACPI ops. Dispatch must still hand each
	 * generic backlight to the description its fixed address names.
	 */
	{
		int aw=-FDT_ERR_NOTFOUND,ktz=-FDT_ERR_NOTFOUND,length=0;
		const fdt32_t*reg;
		if(!acpi_dt_index_build(f->tree)&&!acpi_dt_collect_owners(&ctx->owners,&ctx->owner_count)){
			aw=acpi_dt_next_matching(ctx,&aw99706_acpi,-1);
			ktz=acpi_dt_next_matching(ctx,&ktz8866_acpi,-1);
		}
		reg=aw>=0?fdt_getprop(f->tree,aw,"reg",&length):NULL;
		check(reg&&length==(int)sizeof(*reg)&&fdt32_to_cpu(*reg)==0x76,
			"a probe-only backlight match at 0x76 goes to the AW99706 description");
		reg=ktz>=0?fdt_getprop(f->tree,ktz,"reg",&length):NULL;
		check(reg&&length==(int)sizeof(*reg)&&fdt32_to_cpu(*reg)==0x11,
			"a probe-only backlight match at 0x11 goes to the KTZ8866 description");
		free(ctx->owners);
		ctx->owners=NULL;
		ctx->owner_count=0;
		acpi_dt_index_release();
	}

	/* Both generic backlight probes are registered on the empty bus. */
	{
		acpi_dt_claim claim={.node=f->absent_aw.of_node.node,.ops=&aw99706_acpi};
		aml_bytes scope;
		check(!f->absent_aw.driver&&i2c_of_node_absent(&f->absent_aw.of_node),
			"an unrelated presence probe does not mask a NACK at 0x76");
		aml_bytes_init(&scope);
		ctx->claims=&claim;
		ctx->claim_count=1;
		aw99706_acpi.dt_end(&scope,ctx,1);
		check(!scope.size&&!aml_contains(&scope,"CLFN0008"),"absent 0x76 has no ACPI device");
		aml_bytes_free(&scope);
	}

	/* Absent generic backlight at 0x11: ktz8866_acpi.dt_end must omit CLFN0006. */
	{
		acpi_dt_claim claim={.node=f->absent_bl.of_node.node,.ops=&ktz8866_acpi};
		aml_bytes scope;
		aml_bytes_init(&scope);
		ctx->claims=&claim;
		ctx->claim_count=1;
		ktz8866_acpi.dt_end(&scope,ctx,1);
		check(scope.size==0&&!aml_contains(&scope,"CLFN0006"),
			"ktz8866 ACPI omits CLFN0006 when i2c_of_node_absent is true");
		aml_bytes_free(&scope);
	}
	/* Responding generic backlight at 0x11: ktz8866_acpi.dt_end must publish CLFN0006. */
	{
		acpi_dt_claim claim={.node=f->clients[OTHER_BACKLIGHT].of_node.node,.ops=&ktz8866_acpi};
		aml_bytes scope;
		aml_bytes_init(&scope);
		ctx->claims=&claim;
		ctx->claim_count=1;
		ktz8866_acpi.dt_end(&scope,ctx,1);
		check(scope.size>0&&aml_contains(&scope,"CLFN0006"),
			"ktz8866 ACPI publishes CLFN0006 when i2c_of_node_absent is false");
		aml_bytes_free(&scope);
	}
	acpi_namespace_free(&ctx->namespace);
	free(ctx);
}

static void backlight_cases(bias_fixture*f){
	uint8_t*regs=f->regs[BACKLIGHT];
	backlight_device*backlight=backlight_find_by_node(&f->clients[BACKLIGHT].of_node);
	check(f->clients[BACKLIGHT].driver!=NULL&&backlight!=NULL,"a downstream backlight whose chip id matches binds and registers");
	check(backlight&&backlight->max_brightness==4095,"the backlight spans the chip's 12-bit level");
	/* whatever the driver wrote too early is gone by now */
	msleep(5);
	backlight_power_up(f);
	check(f->hwen&&!f->hwen_rose_ns,"the backlight's default pins raise HWEN and the chip powers up");
	check(regs[0x0c]==0x48&&regs[0x06]==0x99&&regs[0x07]==0x05,"the backlight gets the vendor boost and dimming table");
	check(regs[0x0d]==0xf8&&regs[0x04]==0x07&&regs[0x05]==0xff,"the backlight is lit at half level with its strings enabled");
	check(f->clients[OTHER_BACKLIGHT].driver==NULL&&!writes_to(f,OTHER_BACKLIGHT),"another chip at a backlight node is left unbound and unwritten");
	check(!i2c_of_node_absent(&f->clients[BACKLIGHT].of_node),"a bound backlight is not marked absent");
	check(!i2c_of_node_absent(&f->clients[OTHER_BACKLIGHT].of_node),"a responding non-AW99706 backlight at 0x11 is not marked absent");
	check(f->absent_bl.driver==NULL&&i2c_of_node_absent(&f->absent_bl.of_node),"a generic backlight at 0x11 that NACKs is marked absent");
	/* A transient I2C bus error (EIO) must not mark a generic backlight absent. */
	if(!i2c_unregister_client(&f->absent_bl)){
		i2c_client err_bl={
			.adapter=&f->empty_adapter,
			.addr=0x11,
			.name="lcd-bias-model-err-bl",
			.of_node=f->absent_bl.of_node,
		};
		f->empty_err=EIO;
		int r=i2c_register_client(&err_bl);
		check(!r&&err_bl.driver==NULL&&!i2c_of_node_absent(&err_bl.of_node),
			"a generic backlight bus error (EIO) does not mark the node absent");
		if(err_bl.registered)(void)i2c_unregister_client(&err_bl);
		f->empty_err=ENXIO;
		f->absent_bl.adapter=&f->empty_adapter;
		f->absent_bl.addr=0x11;
		(void)i2c_register_client(&f->absent_bl);
	}
	{
		i2c_client second_bl={
			.adapter=&f->adapter,
			.addr=0x76,
			.name="lcd-bias-model-order-bl",
			.of_node=f->clients[BACKLIGHT].of_node,
		};
		/* Re-bind bl@76 with an ENOTSUP i2c-backlight driver registered ahead of aw99706. */
		int r=i2c_register_driver(&declining_bl_driver);
		check(!r,"register declining i2c-backlight driver ahead of aw99706");
		if(!r&&!i2c_unregister_client(&f->clients[BACKLIGHT])){
			r=i2c_register_client(&second_bl);
			check(!r&&second_bl.driver!=NULL&&!i2c_of_node_absent(&second_bl.of_node),
				"aw99706 still binds behind a declining i2c-backlight driver");
			if(second_bl.registered)(void)i2c_unregister_client(&second_bl);
			f->clients[BACKLIGHT].adapter=&f->adapter;
			f->clients[BACKLIGHT].addr=chip_addrs[BACKLIGHT];
			(void)i2c_register_client(&f->clients[BACKLIGHT]);
		}
		if(declining_bl_driver.registered)(void)i2c_unregister_driver(&declining_bl_driver);
	}
}

static of_node late_node(bias_fixture*f){
	return (of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/bus/bias@40")};
}

static int register_late(bias_fixture*f){
	f->late.adapter=&f->adapter;
	f->late.addr=0x40;
	f->late.of_node=late_node(f);
	strlcpy(f->late.name,"lcd-bias-model-late",sizeof(f->late.name));
	return i2c_register_client(&f->late);
}

/*
 * New API: green only. A client is published and bound under separate holds
 * of the core lock; it counts as settling from the first until its bind
 * attempt is over, so no caller can see it settled before its probe ran.
 */
static void settled_cases(bias_fixture*f){
	of_node node=late_node(f);
	int r;
	probe_saw=EINVAL;
	r=i2c_register_driver(&self_check_driver);
	f->probing.adapter=&f->adapter;
	f->probing.addr=0x42;
	f->probing.of_node=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/bus/self-check@42")};
	strlcpy(f->probing.name,"lcd-bias-model-self-check",sizeof(f->probing.name));
	if(!r)r=i2c_register_client(&f->probing);
	check(!r&&probe_saw==EPROBE_DEFER,"a client inside its own probe has not settled");
	check(!r&&!i2c_client_probe_settled(&f->probing.of_node),"after its bind attempt the client has settled");
	check(i2c_client_probe_settled(&node)==EPROBE_DEFER,"a node without a client has not settled");
	check(!i2c_client_probe_settled(&f->clients[BIAS].of_node),"a bound client has settled");
	check(!i2c_client_probe_settled(&f->clients[OTHER_BIAS].of_node),"a client its driver declined has settled");
}

static bool rail_registered(bias_fixture*f,uint16_t addr,const char*output){
	char name[48];
	regulator*rail;
	snprintf(name,sizeof(name),"aw37503-%d-%02x-%s",f->adapter.nr,addr,output);
	rail=regulator_get(NULL,name);
	if(!rail)return false;
	regulator_put(rail);
	return true;
}

/*
 * Until its enp/enn pins can be switched, a bias has not turned its outputs
 * on: it must not count as settled, or the panel would start without it.
 */
static void waiting_bias_cases(bias_fixture*f){
	check(i2c_client_probe_settled(&f->clients[WAITING_BIAS].of_node)==EPROBE_DEFER,"a bias whose pins cannot switch yet has not settled");
	check(!rail_registered(f,0x41,"outp")&&!rail_registered(f,0x41,"outn"),"a bias whose pins cannot switch yet publishes no output");
}

static int dsi_resolve(bias_fixture*f){
	qcom_dsi*d=zalloc(sizeof(*d));
	device*dev=zalloc(sizeof(*dev));
	int r=ENOMEM;
	if(d&&dev){
		dev->of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/soc/controller@0")};
		strlcpy(dev->id,"lcd-bias-model-dsi",sizeof(dev->id));
		d->dev=dev;
		r=dsi_downstream_resolve(d);
	}
	free(dev);
	free(d);
	return r;
}

static void dsi_cases(bias_fixture*f){
	if(switch_status(f->tree,"/bus/bias@41",STATUS_DISABLED)){
		check(false,"set the waiting bias aside");
		return;
	}
	check(dsi_resolve(f)==EPROBE_DEFER,"the downstream panel waits for a bias that has not probed");
	if(switch_status(f->tree,"/bus/bias@40",STATUS_DISABLED)){
		check(false,"disable the late bias");
		return;
	}
	check(dsi_resolve(f)!=EPROBE_DEFER,"a disabled bias is not waited for");
	if(switch_status(f->tree,"/bus/bias@40",STATUS_OKAY)||register_late(f)){
		check(false,"register the late bias");
		return;
	}
	check(dsi_resolve(f)!=EPROBE_DEFER,"once the bias has probed, the panel goes on");
}

/*
 * Removal must keep what a user or an always-on rail still holds: the chip
 * data those point into would otherwise be freed under them.
 */
static void teardown_cases(bias_fixture*f){
	backlight_device*held=backlight_get_by_node(&f->clients[BACKLIGHT].of_node);
	check(held&&i2c_unregister_client(&f->clients[BACKLIGHT])==EBUSY&&
		f->clients[BACKLIGHT].registered&&f->clients[BACKLIGHT].data,
		"a backlight a user holds is not removed");
	check(held&&!backlight_put(held)&&!i2c_unregister_client(&f->clients[BACKLIGHT]),
		"once its user lets go the backlight is removed");
	check(i2c_unregister_client(&f->clients[BIAS])==EBUSY&&
		f->clients[BIAS].registered&&f->clients[BIAS].data,
		"an always-on bias stays bound with its rails");
}

/* An always-on bias refuses removal by design: keep it and what it sits on. */
static int unregister_or_keep(bias_fixture*f,i2c_client*client,bool always_on){
	int r=i2c_unregister_client(client);
	if(r==EBUSY&&always_on){
		f->kept=true;
		return 0;
	}
	return r;
}

static int fixture_cleanup(bias_fixture*f){
	int r;
	if(f->absent_aw.registered){
		r=i2c_unregister_client(&f->absent_aw);
		if(r)return r;
	}
	if(f->absent_bl.registered){
		r=i2c_unregister_client(&f->absent_bl);
		if(r)return r;
	}
	if(f->empty_adapter.registered){
		r=i2c_del_adapter(&f->empty_adapter);
		if(r)return r;
	}
	if(f->probing.registered){
		r=i2c_unregister_client(&f->probing);
		if(r)return r;
	}
	if(self_check_driver.registered){
		r=i2c_unregister_driver(&self_check_driver);
		if(r)return r;
	}
	if(f->late.registered){
		r=unregister_or_keep(f,&f->late,true);
		if(r)return r;
	}
	for(unsigned i=CHIPS;i;i--){
		if(!f->clients[i-1].registered)continue;
		r=unregister_or_keep(f,&f->clients[i-1],i-1==BIAS);
		if(r)return r;
	}
	if(f->kept)return 0;
	if(f->adapter.registered){
		r=i2c_del_adapter(&f->adapter);
		if(r)return r;
	}
	if(f->pins){
		r=pinctrl_unregister(f->pins);
		if(r)return r;
		f->pins=NULL;
	}
	return 0;
}

static bias_fixture*retained;

static int lcd_bias_backlight_selftest(void){
	bias_fixture*f;
	int r;
	int cleanup;
	if(retained)return EBUSY;
	f=zalloc(sizeof(*f));
	if(!f)return ENOMEM;
	passed=failed=0;
	r=fixture_init(f);
	if(!r){
		bias_cases(f);
		ktz8866_acpi_cases(f);
		backlight_cases(f);
		settled_cases(f);
		waiting_bias_cases(f);
		dsi_cases(f);
		teardown_cases(f);
	}else log_error("LCD bias fixture setup returned %s",strerror(r));
	cleanup=fixture_cleanup(f);
	if(cleanup){
		retained=f;
		return cleanup;
	}
	if(f->kept)retained=f;
	else free(f);
	log_info("LCD bias and backlight self test done: %u passed, %u failed",passed,failed);
	return r?r:(failed?EIO:0);
}

REGISTER_DRIVER_SELFTEST(lcd_bias_backlight,"lcd-bias-backlight","Downstream LCD bias and backlight chips",lcd_bias_backlight_selftest,SELFTEST_DEFAULT);
