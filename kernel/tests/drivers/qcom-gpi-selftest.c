/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../../drivers/soc/dma/qcom-gpi/qcom-gpi.h"
#include<kernel/tests/selftest.h>

typedef struct gpi_callback_test{
	completion done;
	gpi_instance*instance;
	bool unlocked,reentered;
	int terminate;
}gpi_callback_test;

typedef struct gpi_reset_test{
	gpi_instance*instance;
	unsigned commands;
	bool serialized;
}gpi_reset_test;

static void gpi_test_reset_command(const gpi_device*gpi,unsigned offset,uint32_t command,void*data){
	gpi_reset_test*test=data;
	gpi_instance*instance=test->instance;
	if(offset!=GPI_CH_COMMAND(instance->id)||!instance->command_waiting||instance->command_is_event||
		command!=((uint32_t)instance->command_opcode<<24|instance->command_chid))return;
	uintn_t flags=spinlock_lock_irqsave(&instance->event_lock.lock);
	if(!instance->event_lock.held)test->serialized=false;
	spinlock_unlock_irqrestore(&instance->event_lock.lock,flags);
	unsigned chid=instance->command_chid;
	gpi_write(gpi,GPI_CH_CONTEXT(instance->id,chid),(uint32_t)instance->command_expected<<20);
	instance->channel_state[chid]=instance->command_expected;
	instance->command_observed=true;
	test->commands++;
	complete(&instance->command_completion);
}

static int gpi_test_set_type(irq_data*data,irq_type type){
	(void)data;
	(void)type;
	return 0;
}

static irq_chip gpi_test_chip={
	.name="gpi-test-intc",
	.set_type=gpi_test_set_type,
};

static int gpi_test_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	(void)domain;
	if(!spec||!hwirq||!type||spec->param_count!=2)return EINVAL;
	*hwirq=spec->param[0];
	*type=(irq_type)spec->param[1];
	return *hwirq<64?0:ERANGE;
}

static const irq_domain_ops gpi_test_irq_ops={
	.translate=gpi_test_translate,
};

/* A GPI node for two GPIIs, GPII 1 public; with_irqs gives both an interrupt. */
static int gpi_test_node(fdt tree,const char*name,bool with_irqs){
	fdt32_t irqs[]={cpu_to_fdt32(10),cpu_to_fdt32(4),cpu_to_fdt32(11),cpu_to_fdt32(4)};
	int node=fdt_add_subnode(tree,0,name);
	if(node<0)return node;
	if(fdt_setprop_string(tree,node,"compatible","qcom,sm8750-gpi-dma")||
		fdt_setprop_u32(tree,node,"dma-channels",2)||fdt_setprop_u32(tree,node,"dma-channel-mask",2))return -1;
	if(with_irqs&&(fdt_setprop_u32(tree,node,"interrupt-parent",1)||
		fdt_setprop(tree,node,"interrupts",irqs,sizeof(irqs))))return -1;
	return node;
}

/*
 * Probe and remove touch no GPI register, read or write: after a kexec the
 * QUP wrapper's clocks can be off until a client engine turns them on. One
 * node probes fully through a test interrupt controller and is removed; one
 * without interrupts fails at the first GPII and takes the release path.
 */
static void gpi_probe_mmio_test(unsigned*passed,unsigned*failed){
	const size_t window=0x18000,tree_size=1024;
	fdt tree=malloc(tree_size);
	device*probed=zalloc(sizeof(*probed));
	device*failing=zalloc(sizeof(*failing));
	gpi_device*fresh=zalloc(sizeof(*fresh));
	device_mem*mem=zalloc(sizeof(*mem));
	uint8_t*registers=malloc(window);
	irq_domain*domain=NULL;
	bool untouched=true;
	unsigned before;
	int intc=-1,node=-1,bare=-1,probe_r=EINVAL,remove_r=EINVAL;
	#define check(test,message) do{ \
		if(test)(*passed)++; \
		else{(*failed)++;log_error("GPI self test: %s",message);} \
	}while(0)
	if(!tree||!probed||!failing||!fresh||!mem||!registers){
		check(false,"allocate the probe fixture");
		goto out;
	}
	memset(registers,0xa5,window);
	if(!fdt_create_empty_tree(tree,tree_size)&&(intc=fdt_add_subnode(tree,0,"intc"))>=0&&
		(fdt_setprop_string(tree,intc,"compatible","test,intc")||
		fdt_setprop(tree,intc,"interrupt-controller",NULL,0)||
		fdt_setprop_u32(tree,intc,"#interrupt-cells",2)||fdt_setprop_u32(tree,intc,"phandle",1)))intc=-1;
	if(intc>=0&&(gpi_test_node(tree,"dma-controller@0",true)<0||
		gpi_test_node(tree,"dma-controller@1",false)<0))intc=-1;
	/* Adding nodes moves offsets: look every node up again. */
	if(intc>=0){
		intc=fdt_path_offset(tree,"/intc");
		node=fdt_path_offset(tree,"/dma-controller@0");
		bare=fdt_path_offset(tree,"/dma-controller@1");
	}
	if(intc>=0)domain=irq_domain_create("gpi-test-intc",tree,intc,64,&gpi_test_chip,&gpi_test_irq_ops,NULL,NULL,0);
	mem->base=mem->real=(uintptr_t)registers;
	mem->length=window;
	strlcpy(probed->id,"gpi-probe-test",sizeof(probed->id));
	probed->of.fdt=&tree;
	probed->of.node=node;
	probed->res=mem;
	probed->data=fresh;
	before=__atomic_load_n(&gpi_test_mmio,__ATOMIC_ACQUIRE);
	if(domain&&node>=0)probe_r=gpi_test_probe(probed,"qcom,sm8750-gpi-dma");
	if(!probe_r)remove_r=gpi_test_remove(probed);
	check(domain&&!probe_r&&!remove_r,"probe and remove a GPI with its interrupts");
	check(__atomic_load_n(&gpi_test_mmio,__ATOMIC_ACQUIRE)==before,
		"probe and remove make no GPI register access");
	memzero(fresh,sizeof(*fresh));
	strlcpy(failing->id,"gpi-probe-fail",sizeof(failing->id));
	failing->of.fdt=&tree;
	failing->of.node=bare;
	failing->res=mem;
	failing->data=fresh;
	before=__atomic_load_n(&gpi_test_mmio,__ATOMIC_ACQUIRE);
	check(bare>=0&&gpi_test_probe(failing,"qcom,sm8750-gpi-dma")!=0,
		"probe without the GPII's interrupt fails");
	check(__atomic_load_n(&gpi_test_mmio,__ATOMIC_ACQUIRE)==before,
		"a failed probe and its release make no GPI register access");
	for(size_t at=0;at<window;at++)if(registers[at]!=0xa5)untouched=false;
	check(untouched,"the register window is unchanged");
	out:
	if(domain)irq_domain_remove(domain);
	free(registers);
	free(mem);
	free(fresh);
	free(failing);
	free(probed);
	free(tree);
	#undef check
}

/*
 * A GPII as a previous OS left it: commands move the state the way the
 * hardware does and raise their source, unless the opcode is refused.
 */
typedef struct gpi_leftover_model{
	gpi_instance*instance;
	uint8_t log[16];
	unsigned count;
	int refuse;
}gpi_leftover_model;

#define GPI_TEST_EVENT 0x80U

static void gpi_test_set_state(const gpi_device*gpi,unsigned config,uint8_t state){
	uint32_t value=gpi_read(gpi,config)&~(uint32_t)GPI_CH_STATE_MASK;
	gpi_write(gpi,config,value|(uint32_t)state<<20);
}

static uint8_t gpi_test_next_state(uint8_t opcode){
	if(opcode==GPI_CH_CMD_STOP)return GPI_STATE_STOPPED;
	if(opcode==GPI_CH_CMD_RESET)return GPI_STATE_ALLOCATED;
	return GPI_STATE_NOT_ALLOCATED;
}

static void gpi_test_leftover_write(const gpi_device*gpi,unsigned offset,uint32_t value,void*data){
	gpi_leftover_model*model=data;
	unsigned id=model->instance->id;
	uint8_t opcode=(uint8_t)(value>>24);
	if(offset==GPI_CH_IRQ_CLEAR(id)){
		gpi_write(gpi,GPI_CH_IRQ_SOURCE(id),gpi_read(gpi,GPI_CH_IRQ_SOURCE(id))&~value);
		return;
	}
	if(offset==GPI_EV_IRQ_CLEAR(id)){
		gpi_write(gpi,GPI_EV_IRQ_SOURCE(id),gpi_read(gpi,GPI_EV_IRQ_SOURCE(id))&~value);
		return;
	}
	if(offset==GPI_CH_COMMAND(id)){
		unsigned chid=value&0xffU;
		if(model->count<ARRAYLEN(model->log))model->log[model->count++]=(uint8_t)(opcode|chid<<4);
		if((int)opcode==model->refuse)return;
		gpi_test_set_state(gpi,GPI_CH_CONTEXT(id,chid)+GPI_CONTEXT_CONFIG,gpi_test_next_state(opcode));
		gpi_write(gpi,GPI_CH_IRQ_SOURCE(id),gpi_read(gpi,GPI_CH_IRQ_SOURCE(id))|BIT(chid));
		return;
	}
	if(offset==GPI_EV_COMMAND(id)){
		if(model->count<ARRAYLEN(model->log))model->log[model->count++]=(uint8_t)(opcode|GPI_TEST_EVENT);
		if((int)(opcode|GPI_TEST_EVENT)==model->refuse)return;
		gpi_test_set_state(gpi,GPI_EV_CONTEXT(id)+GPI_CONTEXT_CONFIG,GPI_STATE_NOT_ALLOCATED);
		gpi_write(gpi,GPI_EV_IRQ_SOURCE(id),gpi_read(gpi,GPI_EV_IRQ_SOURCE(id))|BIT(0));
	}
}

/* Seed the two channels and the event ring, free them, return the result. */
static int gpi_leftover_case(gpi_instance*instance,gpi_leftover_model*model,
	uint8_t tx,uint8_t rx,uint8_t event,int refuse){
	gpi_device*gpi=instance->gpi;
	memzero(gpi->base,gpi->size);
	model->count=0;
	model->refuse=refuse;
	gpi->test_write=NULL;
	gpi_test_set_state(gpi,GPI_CH_CONTEXT(instance->id,GPI_TX_CHANNEL)+GPI_CONTEXT_CONFIG,tx);
	gpi_test_set_state(gpi,GPI_CH_CONTEXT(instance->id,GPI_RX_CHANNEL)+GPI_CONTEXT_CONFIG,rx);
	gpi_test_set_state(gpi,GPI_EV_CONTEXT(instance->id)+GPI_CONTEXT_CONFIG,event);
	gpi->test_data=model;
	gpi->test_write=gpi_test_leftover_write;
	int r=gpi_test_free_leftover(instance);
	gpi->test_write=NULL;
	gpi->test_data=NULL;
	return r;
}

static bool gpi_leftover_freed(gpi_instance*instance){
	return gpi_channel_hw_state(instance,GPI_TX_CHANNEL)==GPI_STATE_NOT_ALLOCATED&&
		gpi_channel_hw_state(instance,GPI_RX_CHANNEL)==GPI_STATE_NOT_ALLOCATED&&
		gpi_event_hw_state(instance)==GPI_STATE_NOT_ALLOCATED;
}

static void gpi_leftover_test(unsigned*passed,unsigned*failed){
	/* the GPI structures are too large for the stack */
	struct{device dev;gpi_device gpi;gpi_instance instance;}*fixture=zalloc(sizeof(*fixture));
	device*dev=fixture?&fixture->dev:NULL;
	gpi_device*gpi=fixture?&fixture->gpi:NULL;
	gpi_instance*instance=fixture?&fixture->instance:NULL;
	gpi_leftover_model model={.instance=instance};
	#define tx(_chid,_opcode) (uint8_t)((_opcode)|(_chid)<<4)
	#define check(test,message) do{ \
		if(test)(*passed)++; \
		else{(*failed)++;log_error("GPI self test: %s",message);} \
	}while(0)
	if(!fixture||!(fixture->gpi.base=zalloc(0x28000U))){
		check(false,"allocate the leftover fixture");
		free(fixture);
		return;
	}
	gpi->dev=dev;
	gpi->size=0x28000U;
	instance->gpi=gpi;
	instance->id=1;
	strlcpy(dev->id,"gpi-leftover",sizeof(dev->id));
	completion_init(&instance->command_completion,"gpi-leftover-command");
	spinlock_init(&instance->irq_lock);
	for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++){
		instance->channels[i].instance=instance;
		instance->channels[i].chid=i;
	}
	check(!gpi_leftover_case(instance,&model,GPI_STATE_NOT_ALLOCATED,GPI_STATE_NOT_ALLOCATED,
		GPI_STATE_NOT_ALLOCATED,-1)&&model.count==0,
		"a GPII nobody left behind takes no command");
	check(!gpi_leftover_case(instance,&model,GPI_STATE_STARTED,GPI_STATE_STOPPED,
		GPI_STATE_ALLOCATED,-1)&&gpi_leftover_freed(instance)&&model.count==6&&
		model.log[0]==tx(0,GPI_CH_CMD_STOP)&&model.log[1]==tx(0,GPI_CH_CMD_RESET)&&
		model.log[2]==tx(0,GPI_CH_CMD_DEALLOCATE)&&model.log[3]==tx(1,GPI_CH_CMD_RESET)&&
		model.log[4]==tx(1,GPI_CH_CMD_DEALLOCATE)&&
		model.log[5]==(GPI_EV_CMD_DEALLOCATE|GPI_TEST_EVENT),
		"stop a started channel, reset and free both, then free the event ring");
	check(!gpi_leftover_case(instance,&model,GPI_STATE_NOT_ALLOCATED,GPI_STATE_NOT_ALLOCATED,
		GPI_STATE_ALLOCATED,-1)&&gpi_leftover_freed(instance)&&model.count==1,
		"an event ring left alone is freed alone");
	check(gpi_leftover_case(instance,&model,GPI_STATE_ALLOCATED,GPI_STATE_ALLOCATED,
		GPI_STATE_ALLOCATED,GPI_CH_CMD_RESET)==ETIMEDOUT&&model.count==1&&
		gpi_event_hw_state(instance)==GPI_STATE_ALLOCATED,
		"a reset that never completes stops the clean-up before the event ring");
	check(gpi_leftover_case(instance,&model,GPI_STATE_ALLOCATED,GPI_STATE_ALLOCATED,
		GPI_STATE_ALLOCATED,GPI_EV_CMD_DEALLOCATE|GPI_TEST_EVENT)==ETIMEDOUT&&model.count==5&&
		gpi_channel_hw_state(instance,GPI_TX_CHANNEL)==GPI_STATE_NOT_ALLOCATED&&
		gpi_channel_hw_state(instance,GPI_RX_CHANNEL)==GPI_STATE_NOT_ALLOCATED,
		"a partial clean-up reports the event ring it could not free");
	#undef check
	#undef tx
	free(gpi->base);
	free(fixture);
}

static void gpi_test_callback(void*arg){
	gpi_callback_test*test=arg;
	uintn_t flags=gpi_irq_lock(test->instance);
	test->unlocked=true;
	gpi_irq_unlock(test->instance,flags);
	gpi_write(test->instance->gpi,GPI_IRQ_TYPE(test->instance->id),0);
	test->reentered=!gpi_poll_irq(test->instance);
	test->terminate=gpi_terminate(test->instance->channels[0].chan);
	complete(&test->done);
}

static void gpi_test_cleanup(device *dev, gpi_device *gpi, gpi_instance *instance)
{
	free(instance);
	free(gpi);
	free(dev);
}

static int qcom_gpi_selftest(void){
	unsigned passed=0,failed=0;
	device*dev=zalloc(sizeof(*dev));
	gpi_device*gpi=zalloc(sizeof(*gpi));
	gpi_instance*instance=zalloc(sizeof(*instance));
	gpi_channel*channel;
	gpi_ring ring={.dma=0x120000000ULL,.length=1024,.elements=64};
	unsigned index=0;
	int r=0;
	if (!dev || !gpi || !instance) {
		gpi_test_cleanup(dev, gpi, instance);
		return ENOMEM;
	}
	gpi->dev=dev;
	instance->gpi=gpi;
	instance->id=1;
	channel=&instance->channels[0];
	#define check(test,message) do{ \
		if(test)passed++; \
		else{failed++;log_error("GPI self test: %s",message);} \
	}while(0)
	check(gpi_i2c_status_error(0x40)==ENXIO,"decode the observed NACK status");
	check(gpi_i2c_status_error(0x100)==EPROTO,"distinguish a protocol error");
	check(gpi_i2c_status_error(0x200)==EAGAIN,"distinguish arbitration loss");
	check(gpi_i2c_status_error(0x140)==EPROTO,"do not hide a protocol error behind NACK");
	check(gpi_i2c_status_error(0)==EIO,"an unspecified hardware error stays generic");
	for(unsigned combination=0;combination<8;combination++){
		uint16_t status=(combination&1?BIT(6):0)|(combination&2?BIT(8):0)|(combination&4?BIT(9):0);
		int error=combination&2?EPROTO:combination&4?EAGAIN:combination&1?ENXIO:EIO;
		check(gpi_i2c_status_error(status)==error,"known status combinations preserve error precedence");
		for(unsigned bit=0;bit<16;bit++){
			if(bit==6||bit==8||bit==9)continue;
			check(gpi_i2c_status_error(status|BIT(bit))==EIO,"unknown status bits cannot request an arbitration retry");
		}
	}
	strlcpy(dev->id,"gpi-test",sizeof(dev->id));
	completion_init(&instance->command_completion,"gpi-test-command");
	spinlock_init(&instance->irq_lock);
	mutex_init(&instance->event_lock,"gpi-test-events");
	mutex_init(&instance->control_lock,"gpi-test-control");
	INIT_WORK(&instance->event_work,gpi_event_work);
	for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++){
		instance->channels[i].instance=instance;
		instance->channels[i].chid=i;
		spinlock_init(&instance->channels[i].lock);
		INIT_WORK(&instance->channels[i].retire_work,gpi_retire_work);
	}
	check(!gpi_ring_index_from_low(&ring,0x200003f0U,&index)&&index==63,
		"decode a completion with a ring above 4 GiB");
	check(gpi_ring_index_from_low(&ring,0x20000400U,&index)==EINVAL,
		"reject a completion outside the ring");
	check(gpi_ring_index_from_low(&ring,0x20000001U,&index)==EINVAL,
		"reject an unaligned completion");
	check(!qcom_gpi_probe_prep_nop(NULL)&&errno==EINVAL,
		"reject a NOP probe without a GPI channel");
	check(!qcom_gpi_channels_paired(NULL,NULL),"unrelated DMA channels cannot share GPI recovery");
	{
		gpi_device xlate={
			.max_instances=4,.instance_mask=0x0f,.dynamic_instance_mask=0x0b,
			.static_instance_mask=0x04,.downstream=true,
		};
		gpi_device upstream=xlate;
		gpi_instance *xinstances;
		dma_chan xchans[4][GPI_CHANNELS_PER_INSTANCE];
		gpi_request request;
		gpi_channel*selected=NULL;
		const uint32_t cells3[]={0,1,QCOM_GPI_I2C};
		const uint32_t sun[]={0,1,QCOM_GPI_I2C,64,0};
		const uint32_t priority[]={0,1,QCOM_GPI_I2C,64,1};
		const uint32_t unknown[]={0,1,QCOM_GPI_I2C,64,0x20};
		const uint32_t static_bad[]={0,1,QCOM_GPI_I2C,64,2};
		const uint32_t static_ok[]={0,1,QCOM_GPI_I2C,64,6};
		const uint32_t wildcard[]={UINT32_MAX,1,QCOM_GPI_I2C,64,0};
		const uint32_t chid_bad[]={2,1,QCOM_GPI_I2C,64,0};
		const uint32_t seid_bad[]={0,8,QCOM_GPI_I2C,64,0};
		const uint32_t proto_bad[]={0,1,QCOM_GPI_I2C+1,64,0};
		const uint32_t zero_tres[]={0,1,QCOM_GPI_I2C,0,0};
		const uint32_t odd_tres[]={0,1,QCOM_GPI_I2C,48,0};
		const uint32_t large_tres[]={0,1,QCOM_GPI_I2C,128,0};
		const uint32_t tx1[]={0,1,QCOM_GPI_I2C,64,0};
		const uint32_t rx1[]={1,1,QCOM_GPI_I2C,64,0};
		const uint32_t rx3[]={1,3,QCOM_GPI_I2C,64,0};
		const uint32_t rx2_spi[]={1,2,QCOM_GPI_SPI,64,0};
		const uint32_t tx5[]={0,5,QCOM_GPI_I2C,64,0};
		#define reset_channels() do{ \
			for(unsigned i=0;i<4;i++)for(unsigned c=0;c<GPI_CHANNELS_PER_INSTANCE;c++) \
				xinstances[i].channels[c].chan->allocated=false; \
		}while(0)
		xinstances=zalloc(4U*sizeof(*xinstances));
		if(!xinstances)return ENOMEM;
		memzero(xchans,sizeof(xchans));
		xlate.instances=xinstances;
		upstream.downstream=false;
		for(unsigned i=0;i<4;i++){
			xinstances[i].gpi=&xlate;
			xinstances[i].id=i;
			xinstances[i].enabled=!!(xlate.instance_mask&BIT(i));
			for(unsigned chid=0;chid<GPI_CHANNELS_PER_INSTANCE;chid++){
				xinstances[i].channels[chid].instance=&xinstances[i];
				xinstances[i].channels[chid].chid=chid;
				xinstances[i].channels[chid].chan=&xchans[i][chid];
				xchans[i][chid].private=&xinstances[i].channels[chid];
			}
		}
		check(!gpi_request_parse(&upstream,cells3,3,&request)&&
			request.tres==GPI_TRANSFER_ELEMENTS&&!request.priority&&
			!request.static_selector,
			"normalize a 3-cell upstream request");
		check(gpi_request_parse(&xlate,cells3,3,&request)==EINVAL,
			"reject 3-cell requests on a downstream controller");
		check(gpi_request_parse(&upstream,sun,5,&request)==EINVAL,
			"reject 5-cell requests on an upstream controller");
		check(!gpi_request_parse(&xlate,sun,5,&request)&&request.tres==64&&
			!request.priority&&!request.static_selector,
			"accept the sun 64-TRE flags-0 request");
		check(!gpi_request_parse(&xlate,priority,5,&request)&&request.priority,
			"decode the downstream event priority bit");
		check(gpi_request_parse(&xlate,unknown,5,&request)==EINVAL,
			"reject unknown request flag bits instead of ignoring them");
		check(gpi_request_parse(&xlate,static_bad,5,&request)==EINVAL,
			"reject a static selector outside the static instance mask");
		check(!gpi_request_parse(&xlate,static_ok,5,&request)&&request.static_selector==3,
			"decode a valid one-based static selector");
		check(!gpi_request_parse(&xlate,wildcard,5,&request)&&request.chid==UINT32_MAX,
			"keep a wildcard channel id for selection");
		check(gpi_request_parse(&xlate,chid_bad,5,&request)==EINVAL,
			"reject a channel id beyond a GPII");
		check(gpi_request_parse(&xlate,seid_bad,5,&request)==EINVAL,
			"reject a serial engine id beyond the GPI range");
		check(gpi_request_parse(&xlate,proto_bad,5,&request)==EINVAL,
			"reject an unknown protocol");
		check(gpi_request_parse(&xlate,zero_tres,5,&request)==EINVAL&&
			gpi_request_parse(&xlate,odd_tres,5,&request)==EINVAL,
			"require a nonzero power-of-two TRE count");
		check(gpi_request_parse(&xlate,large_tres,5,&request)==E2BIG,
			"reject a TRE count above the fixed ring instead of truncating it");
		gpi_device tight=xlate;
		tight.event_factor=3;
		check(gpi_request_parse(&tight,sun,5,&request)==E2BIG,
			"reject a TRE count whose event ring would overflow");
		check(!gpi_request_parse(&xlate,tx1,5,&request)&&
			!gpi_request_select(&xlate,&request,&selected)&&
			selected==&xinstances[0].channels[0],
			"place a dynamic TX request on the first enabled instance");
		xinstances[0].channels[0].chan->allocated=true;
		check(!gpi_request_parse(&xlate,rx1,5,&request)&&
			!gpi_request_select(&xlate,&request,&selected)&&
			selected==&xinstances[0].channels[1]&&selected->seid==1&&
			selected->requested_tres==64&&!selected->priority&&
			selected->protocol==QCOM_GPI_I2C,
			"pair RX with the instance, SE and protocol of its TX");
		xinstances[0].channels[1].chan->allocated=true;
		check(!gpi_request_parse(&xlate,tx1,5,&request)&&
			gpi_request_select(&xlate,&request,&selected)==EBUSY,
			"refuse to allocate the same channel twice");
		xinstances[1].channels[0].chan->allocated=true;
		xinstances[1].channels[0].seid=2;
		xinstances[1].channels[0].protocol=QCOM_GPI_I2C;
		check(!gpi_request_parse(&xlate,rx3,5,&request)&&
			gpi_request_select(&xlate,&request,&selected)==EINVAL,
			"refuse to pair RX with a TX bound to another SE");
		check(!gpi_request_parse(&xlate,rx2_spi,5,&request)&&
			gpi_request_select(&xlate,&request,&selected)==EINVAL,
			"refuse to pair RX with another protocol on the same SE");
		reset_channels();
		xinstances[1].channels[0].seid=0;
		xinstances[1].channels[0].protocol=0;
		for(unsigned i=0;i<4;i++){
			if(i==2)continue;
			for(unsigned chid=0;chid<GPI_CHANNELS_PER_INSTANCE;chid++)
				xinstances[i].channels[chid].chan->allocated=true;
		}
		check(!gpi_request_parse(&xlate,tx5,5,&request)&&
			gpi_request_select(&xlate,&request,&selected)==ENODEV,
			"never fall back to a static or masked-out instance");
		check(!gpi_request_parse(&xlate,static_ok,5,&request)&&
			!gpi_request_select(&xlate,&request,&selected)&&
			selected==&xinstances[2].channels[0],
			"allocate a reserved instance only through its static selector");
		free(xinstances);
	}
	dma_chan core={.private=channel};
	channel->chan=&core;
	channel->resources=true;
	channel->protocol=QCOM_GPI_I2C;
	gpi_i2c_config peripheral={.set_config=true,.pack_enable=3,.cycle_count=22,
		.high_count=5,.low_count=11,.clk_div=2,.addr=0x49,.stretch=true,.rx_len=1,.op=I2C_WRITE};
	dma_slave_config config={.peripheral_config=&peripheral,.peripheral_size=sizeof(peripheral)};
	if(gpi_config(&core,&config))return ENOMEM;
	dma_sg sg={.addr=0x1fc59e000ULL,.len=1};
	gpi_desc*write=(gpi_desc*)gpi_prep_slave_sg(&core,&sg,1,DMA_MEM_TO_DEV,DMA_PREP_INTERRUPT);
	/* Linux's three little-endian TREs for a 400 kHz one-byte write. */
	const uint32_t expected[]={0x0316050bU,0,2,0x00220001U,
		0x04004901U,0,1,0x00200001U,0xfc59e000U,1,1,0x00100200U};
	check(write&&write->tre_count==3&&!memcmp(write->tres,expected,sizeof(expected)),
		"match Linux CONFIG0/GO/DMA words for the first stretched one-byte write");
	free(write);
	free(channel->peripheral_config);
	channel->peripheral_config=NULL;
	for(unsigned variant=0;variant<2;variant++){
		gpi->ee_offset=variant?0x10000U:0;
		gpi->size=0x28000U-gpi->ee_offset;
		gpi->base = zalloc(gpi->size);
		if (!gpi->base) {
			gpi_test_cleanup(dev, gpi, instance);
			return ENOMEM;
		}
		check(gpi_offset_valid(gpi,GPI_CH_CONTEXT(1,0))&&
			!gpi_offset_valid(gpi,gpi->ee_offset+(unsigned)gpi->size),
			"validate both EE register windows");
		channel->ring=ring;
		channel->seid=6,channel->protocol=QCOM_GPI_I2C;
		gpi_program_channel(channel);
		check(gpi_read(gpi,GPI_CH_CONTEXT(1,0))==0x1000000aU&&
			gpi_read(gpi,GPI_CH_CONTEXT(1,0)+GPI_CONTEXT_BASE_MSB)==1&&
			gpi_read(gpi,GPI_CH_DOORBELL(1,0)+4)==1&&
			gpi_read(gpi,GPI_CH_SCRATCH(1,0,0))==0x10036U,
			"program ring address, direction, pair, protocol and SE in either EE");
		gpi_write(gpi,GPI_CH_CONTEXT(1,0),GPI_STATE_ALLOCATED<<20);
		check(gpi_channel_command(instance,channel,GPI_CH_CMD_RESET,GPI_STATE_ALLOCATED,false)==ETIMEDOUT,
			"unchanged state cannot complete a command without a cause");
		for(unsigned state=GPI_STATE_STARTED;state<=GPI_STATE_ERROR;state++){
			if(state!=GPI_STATE_STARTED&&state!=GPI_STATE_STOPPING&&state!=GPI_STATE_ERROR)continue;
			completion_reinit(&instance->command_completion);
			instance->state=GPI_SW_PREPARE;
			instance->command_waiting=true;
			instance->command_is_event=false;
			instance->command_chid=0;
			instance->command_opcode=GPI_CH_CMD_STOP;
			instance->command_expected=GPI_STATE_STOPPED;
			instance->command_observed=false;
			gpi_write(gpi,GPI_CH_CONTEXT(1,0),state<<20);
			gpi_write(gpi,GPI_CH_IRQ_SOURCE(1),BIT(0));
			gpi_write(gpi,GPI_IRQ_TYPE(1),GPI_IRQ_CH_CTRL);
			gpi_write(gpi,GPI_IRQ_TYPE_MASK(1),GPI_IRQ_ALL);
			check(gpi_irq(0,instance),"claim the channel control interrupt");
			(void)flush_work(&instance->event_work);
			check(instance->command_observed==(state!=GPI_STATE_STOPPING),
				"wake on final or error state, wait on STOP_IN_PROC");
			/* RAM leaves W1C status asserted, exercising the stuck IRQ limit. */
			check(
				(!gpi_read(gpi, GPI_IRQ_TYPE_MASK(1))) &
					(instance->state == GPI_SW_FAULTED),
				"mask a stuck cause before returning from the interrupt");
		}
		gpi_write(gpi,GPI_GLOBAL_IRQ_STATUS(1),1);
		gpi_write(gpi,GPI_ERROR_LOG(1),0x1234);
		uint32_t error_log = 0;

		check(gpi_process_global_error(instance,&error_log)==1&&
			error_log==0x1234&&instance->irq_error_log==0x1234&&
			!gpi_read(gpi,GPI_ERROR_LOG(1)),
			"consume a global status and retain its log without faulting");
		gpi_write(gpi,GPI_GENERAL_IRQ_STATUS(1),0xf);
		check(gpi_process_general_error(instance)==0xf,
			"consume general controller status without stopping DMA");
		gpi_write(gpi,GPI_GENERAL_IRQ_STATUS(1),0);
		instance->command_waiting=false;
		if(!variant)check(!instance->trace_irq_count,"boot command IRQs cannot consume a transfer trace budget");
		gpi_ring submitted={.length=1024,.elements=64};
		submitted.base=dma_alloc_coherent(dev,submitted.length,&submitted.dma);
		if (!submitted.base) {
			free(gpi->base);
			gpi_test_cleanup(dev, gpi, instance);
			return ENOMEM;
		}
		channel->ring=submitted;
		channel->ring.configured=true;
		gpi_program_channel(channel);
		unsigned sequence=instance->transfer_sequence;
		instance->probe_armed=false;
		instance->probe_doorbell=0;
		check(!gpi_probe_prep_nop(channel)&&errno==EINVAL,
			"refuse a NOP on an unarmed channel");
		for(unsigned transfer=0;transfer<2;transfer++){
			channel->failed=false;
			instance->state=GPI_SW_ACTIVE;
			instance->probe_armed=!!transfer;
			gpi_desc*issued=transfer?(gpi_desc*)gpi_probe_prep_nop(channel):
				zalloc(sizeof(*issued)+sizeof(gpi_tre));
			if (!issued) {
				dma_free_coherent(
					dev, submitted.length, submitted.base, submitted.dma
				);
				free(gpi->base);
				gpi_test_cleanup(dev, gpi, instance);
				return ENOMEM;
			}
			if(transfer){
				const uint32_t nop[]={0,0,0,0x00010100U};
				check(issued->tx.chan==&core&&issued->tre_count==1&&!issued->length&&
					!memcmp(issued->tres,nop,sizeof(nop)),
					"emit only a NOP with IEOB and no serial command or buffer");
			}else{
				issued->tre_count=1;
				issued->tres[0].word[3]=gpi_le32(GPI_TRE_TYPE(GPI_TRE_DMA));
			}
			channel->pending_head=channel->pending_tail=issued;
			if(transfer)check(!gpi_probe_prep_nop(channel)&&errno==EBUSY,
				"refuse a NOP while a descriptor is pending");
			gpi_write(gpi,GPI_IRQ_TYPE(1),0);
			gpi_write(gpi,GPI_IRQ_TYPE_MASK(1),GPI_IRQ_ALL);
			gpi_issue_pending(&core);
			if(transfer)check(!gpi_probe_prep_nop(channel)&&errno==EBUSY,
				"refuse a NOP while a descriptor is active");
			check(instance->probe_doorbell==(transfer?sequence+transfer+1U:0U),
				"publish a returned doorbell only for an armed probe");
			check(instance->transfer_sequence==sequence+transfer+1&&!instance->trace_irq_count&&!instance->trace_poll_count,
				"each submitted ring batch opens a fresh IRQ trace budget");
			(void)gpi_irq(0,instance);
			check(
				instance->trace_irq_count == transfer &&
					(!spinlock_locked(&instance->irq_lock)) &
						(instance->irq_lock.cpu == UINTN_MAX),
				"trace the transfer IRQ and release its lock and owner");
			(void)gpi_poll_irq(instance);
			check((instance->trace_irq_count==transfer) & (instance->trace_poll_count==transfer),
				"polling cannot consume the hardware IRQ's trace budget");
			free(channel->active_head);
			channel->active_head=channel->active_tail=NULL;
			channel->ring.read=channel->ring.write;
		}
		channel->chid=GPI_RX_CHANNEL;
		check(!gpi_probe_prep_nop(channel)&&errno==EINVAL,
			"refuse a NOP on the receive channel");
		channel->chid=GPI_TX_CHANNEL;
		instance->state=GPI_SW_PAUSED;
		check(!gpi_probe_prep_nop(channel)&&errno==EBUSY,
			"refuse a NOP while the instance is paused");
		instance->state=GPI_SW_ACTIVE;
		gpi_i2c_config isolated=peripheral;
		isolated.rx_len=0,isolated.stretch=false;
		for(unsigned go=0;go<2;go++){
			gpi_desc*control=(gpi_desc*)gpi_probe_prep_i2c(channel,&isolated,!!go);
			const uint32_t config_words[]={0x0316050bU,0,2,go?0x00220001U:0x00220100U};
			const uint32_t go_words[]={0x00004901U,0,0,0x00200100U};
			check(control&&control->tre_count==go+1U&&!control->length&&
				!memcmp(control->tres,config_words,sizeof(config_words))&&
				(!go||!memcmp(&control->tres[1],go_words,sizeof(go_words)))&&
				!channel->peripheral_config,
				"emit CONFIG0 or CONFIG0/zero-length GO with terminal IEOB and no DMA");
			if(control)(void)gpi_free_descriptor(&control->tx);
		}
		isolated.rx_len=1;
		check(!gpi_probe_prep_i2c(channel,&isolated,true)&&errno==EINVAL,
			"reject a GO needing data in a no-DMA probe");
		isolated.rx_len=0,isolated.stretch=true;
		check(!gpi_probe_prep_i2c(channel,&isolated,true)&&errno==EINVAL,
			"reject a zero-length GO that holds the bus");
		isolated.stretch=false;
		channel->protocol=QCOM_GPI_SPI;
		check(!gpi_probe_prep_i2c(channel,&isolated,false)&&errno==EINVAL,
			"reject an I2C control probe on another protocol");
		channel->protocol=QCOM_GPI_I2C;
		instance->probe_armed=false;
		check(!gpi_probe_prep_i2c(channel,&isolated,false)&&errno==EINVAL,
			"reject an unarmed I2C control probe");
		instance->probe_armed=true;
		channel->ring.configured=true;
		instance->channels[1].instance=instance;
		instance->channels[1].chid=1;
		instance->channels[1].ring=channel->ring;
		gpi_program_channel(&instance->channels[1]);
		instance->event_ring=channel->ring;
		gpi_write(gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_LENGTH,submitted.length);
		gpi_write(gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_BASE_LSB,(uint32_t)submitted.dma);
		gpi_write(gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_BASE_MSB,(uint32_t)(submitted.dma>>32));
		check(!gpi_probe_snapshot(instance,"test"),"verify coherent ring backing and RAM contexts in both EE layouts");
		gpi_write(gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_LENGTH,0);
		check(gpi_probe_snapshot(instance,"test")==EIO,"reject an incorrect hardware ring length");
		gpi_write(gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_LENGTH,submitted.length);
		instance->event_ring.base++;
		check(gpi_probe_snapshot(instance,"test")==EFAULT,"reject a DMA address that resolves to a different ring byte");
		memzero(&instance->event_ring,sizeof(instance->event_ring));
		memzero(&instance->channels[1].ring,sizeof(instance->channels[1].ring));
		dma_free_coherent(dev,submitted.length,submitted.base,submitted.dma);
		channel->ring=ring;
		gpi_program_channel(channel);
		gpi_callback_test callback={.instance=instance};
		completion_init(&callback.done,"gpi-test-callback");
		gpi_ring*events=&instance->event_ring;
		events->length=64,events->elements=4;
		events->base=dma_alloc_coherent(dev,events->length,&events->dma);
		gpi_desc*desc=zalloc(sizeof(*desc));
		if(!events->base||!desc){
			if(events->base)dma_free_coherent(dev,events->length,events->base,events->dma);
			free(desc);
			free(gpi->base);
			gpi_test_cleanup(dev, gpi, instance);
			return ENOMEM;
		}
		events->configured=true,events->read=0,events->write=3;
		uint32_t*event=(uint32_t*)events->base;
		event[0]=gpi_le32(gpi_ring_dma_low(&ring,variant?0:2));
		event[2]=gpi_le32((variant?GPI_COMPLETION_EOB:GPI_COMPLETION_SUCCESS)<<24);
		event[3]=gpi_le32(GPI_EVENT_XFER_COMPLETE<<16);
		dma_sync_single_for_device(dev,events->dma,events->length,DMA_BIDIRECTIONAL);
		desc->tx.cookie=123,desc->tx.callback=gpi_test_callback,desc->tx.callback_param=&callback;
		desc->tre_count=variant?1:3;
		channel->ring=ring;
		channel->ring.read=0,channel->ring.write=desc->tre_count;
		channel->failed=false;
		channel->completed_cookie=0;
		channel->active_head=channel->active_tail=desc;
		instance->state=GPI_SW_ACTIVE;
		unsigned calls=instance->irq_calls;
		gpi_write(gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_RP_LSB,gpi_ring_dma_low(events,1));
		gpi_write(gpi,GPI_IRQ_TYPE(1),GPI_IRQ_IEOB);
		gpi_write(gpi,GPI_IRQ_TYPE_MASK(1),GPI_IRQ_ALL);
		check(!mutex_lock(&instance->event_lock),"hold event processing while dispatching the interrupt");
		uintn_t irq_flags=irq_save();
		check(gpi_poll_irq(instance),"drain IEOB during recovery without a delivered IRQ");
		check(channel->completed_cookie==0&&!(gpi_read(gpi,GPI_IRQ_TYPE_MASK(1))&GPI_IRQ_IEOB),
			"IRQ only masks IEOB and queues work while its consumer is busy");
		irq_restore(irq_flags);
		instance->irq_line_enabled=true;
		check(!gpi_poll_irq(instance),"command polling returns while the event worker waits for its mutex");
		instance->irq_line_enabled=false;
		mutex_unlock(&instance->event_lock);
		(void)flush_work(&instance->event_work);
		(void)flush_work(&channel->retire_work);
		check(channel->completed_cookie==123&&callback.done.done==1,
			"polled event retires the descriptor and completes through its worker");
		if(variant)check(gpi_tx_status(&core,123,NULL)==DMA_TX_COMPLETE,
			"a single TRE EOB event completes a NOP cookie");
		check(callback.unlocked&&callback.reentered,"a descriptor callback reenters polling with the IRQ lock released");
		check(instance->irq_calls==calls,"distinguish recovery polling from IRQ delivery");
		(void)flush_work(&instance->event_work);
		gpi_write(gpi,GPI_IRQ_TYPE(1),0);
		check(gpi_irq(0,instance),"claim a late interrupt for the polled event");
		check(!gpi_irq(0,instance),"a polled event only accounts for one late interrupt");
		gpi_write(gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_RP_LSB,gpi_ring_dma_low(events,events->elements));
		check(gpi_mark_stale_events(channel)==EINVAL,
			"propagate an invalid event RP before descriptors can be freed");
		gpi_write(gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_RP_LSB,gpi_ring_dma_low(events,events->read));
		check(!gpi_mark_stale_events(channel),"release the event lock after a stale-ring error");
		instance->probe_armed=false;
		instance->trace_irq_count=instance->trace_poll_count=0;
		desc=zalloc(sizeof(*desc));
		if (!desc) {
			free(gpi->base);
			gpi_test_cleanup(dev, gpi, instance);
			return ENOMEM;
		}
		desc->tx.cookie=124,desc->tx.callback=gpi_test_callback,desc->tx.callback_param=&callback;
		desc->tre_count=1;
		channel->active_head=channel->active_tail=desc;
		channel->ring.read=0,channel->ring.write=1;
		event=(uint32_t*)(events->base+(size_t)events->read*GPI_ELEMENT_SIZE);
		event[0]=gpi_le32(gpi_ring_dma_low(&ring,0));
		event[1]=0;
		event[2]=gpi_le32(GPI_COMPLETION_ERROR<<24);
		event[3]=gpi_le32((GPI_EVENT_XFER_COMPLETE<<16)|BIT(6));
		dma_sync_single_for_device(dev,events->dma,events->length,DMA_BIDIRECTIONAL);
		gpi_write(gpi,GPI_EV_CONTEXT(1)+GPI_CONTEXT_RP_LSB,
			gpi_ring_dma_low(events,(events->read+1U)&(events->elements-1U)));
		gpi_write(gpi,GPI_IRQ_TYPE(1),GPI_IRQ_IEOB);
		gpi_write(gpi,GPI_IRQ_TYPE_MASK(1),GPI_IRQ_ALL);
		uint64_t nack_start=timer_read_milliseconds();
		gpi_reset_test reset={.instance=instance,.serialized=true};
		instance->irq_line_enabled=true;
		instance->state=GPI_SW_ACTIVE;
		gpi_write(gpi,GPI_CH_CONTEXT(1,0),GPI_STATE_ERROR<<20);
		gpi_write(gpi,GPI_CH_COMMAND(1),UINT32_MAX);
		gpi->test_data=&reset,gpi->test_write=gpi_test_reset_command;
		(void)gpi_poll_irq(instance);
		(void)flush_work(&instance->event_work);
		check(instance->recovery_needed||
			__atomic_load_n(&reset.commands,__ATOMIC_ACQUIRE)==3,
			"a hardware NACK requests controller recovery");
		if(__atomic_load_n(&reset.commands,__ATOMIC_ACQUIRE)!=3&&!instance->quiescing)
			(void)gpi_reset(&core,true);
		gpi->test_write=NULL;
		(void)flush_work(&channel->retire_work);
		dma_tx_state result={0};
		check(gpi_tx_status(&core,124,&result)==DMA_TX_ERROR&&result.error==ENXIO,
			"a hardware NACK event preserves its errno through DMA status");
		check(gpi_tx_status(&core,123,&result)==DMA_TX_COMPLETE&&!result.error,
			"an older successful cookie cannot inherit the next transfer's NACK");
		check(!instance->trace_irq_count&&!instance->trace_poll_count,
			"ordinary errors do not enable synchronous IRQ diagnostics");
		check(reset.commands==3&&instance->state==GPI_SW_ACTIVE,
			"stop, reset and restart before declaring the pair recovered");
		check(callback.terminate==EBUSY,"callback reentry cannot synchronously cancel its own worker");
		check(__atomic_load_n(&reset.serialized,__ATOMIC_ACQUIRE),
			"exclude event consumption across every recovery command");
		uint64_t nack_ms=timer_read_milliseconds()-nack_start;
		check(reset.commands==3&&instance->command_observed&&!instance->command_waiting,
			"NACK completion and recovery consume every command completion");
		log_debug("GPI NACK recovery: %"FMT_U64" ms, diagnostics off",nack_ms);
		gpi_desc*later=zalloc(sizeof(*later));
		desc=zalloc(sizeof(*desc));
		if (!desc || !later) {
			free(desc);
			free(later);
			free(gpi->base);
			gpi_test_cleanup(dev, gpi, instance);
			return ENOMEM;
		}
		desc->tx.cookie=125,desc->tre_count=1,desc->next=later;
		later->tx.cookie=126,later->tre_count=1;
		channel->active_head=desc,channel->active_tail=later;
		channel->ring.read=0,channel->ring.write=2;
		channel->result_cookie=125,channel->result=EPROTO,channel->failed=true;
		instance->state=GPI_SW_FAULTED,instance->irq_line_enabled=false;
		gpi_write(gpi,GPI_CH_CONTEXT(1,0),GPI_STATE_ERROR<<20);
		gpi_write(gpi,GPI_CH_IRQ_SOURCE(1),0);
		check(gpi_reset(&core,true)!=0&&channel->active_head==desc&&desc->next==later&&
			(!channel->retired_head) & (gpi_tx_status(&core,126,NULL)==DMA_TX_IN_PROGRESS),
			"failed reset retains hardware-owned descriptors and withholds callbacks");
		reset=(gpi_reset_test){.instance=instance,.serialized=true};
		instance->irq_line_enabled=true;
		gpi_write(gpi,GPI_CH_COMMAND(1),UINT32_MAX);
		gpi->test_data=&reset,gpi->test_write=gpi_test_reset_command;
		int retried=gpi_reset(&core,true);
		gpi->test_write=NULL;
		(void)flush_work(&channel->retire_work);
		check(!retried&&!channel->active_head&&reset.commands==3,
			"a later successful reset safely retires the retained descriptors");
		check(gpi_tx_status(&core,125,&result)==DMA_TX_ERROR&&result.error==EPROTO&&
			gpi_tx_status(&core,126,&result)==DMA_TX_ERROR&&result.error==EIO&&
			gpi_tx_status(&core,123,&result)==DMA_TX_COMPLETE&&!result.error,
			"preserve per-cookie protocol errors and earlier successful completion");
		(void)flush_work(&instance->event_work);
		int event_unlocked=mutex_trylock(&instance->event_lock);
		check(!event_unlocked,"release event exclusion after recovery");
		if(!event_unlocked)mutex_unlock(&instance->event_lock);
		instance->irq_line_enabled=false;
		for(unsigned i=0;i<GPI_CHANNELS_PER_INSTANCE;i++)
			(void)flush_work(&instance->channels[i].retire_work);
		dma_free_coherent(dev,events->length,events->base,events->dma);
		memzero(events,sizeof(*events));
		free(gpi->base);
	}
	gpi_probe_mmio_test(&passed,&failed);
	gpi_leftover_test(&passed,&failed);
	r=failed?EIO:0;
	log_info("=== Qualcomm GPI self test: %u passed, %u failed ===",passed,failed);
	gpi_test_cleanup(dev, gpi, instance);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_gpi,"qcom-gpi","Qualcomm GPI self test",qcom_gpi_selftest,SELFTEST_DEFAULT);
