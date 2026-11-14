// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-spmi-arb-test"
#include"../../drivers/soc/spmi/qcom-spmi-pmic-arb/qcom-spmi-pmic-arb.h"
#include<kernel/core/of.h>
#include"qcom-pmic-fixture.h"
#include<kernel/tests/selftest.h>

typedef struct arb_case{
	device dev;
	pmic_arb arb;
	pmic_arb_bus bus;
	irq_domain domain;
	uint8_t*core;
	uint8_t*cnfg;
	uint8_t*apid_map;
	uint8_t*apid_owner;
	uint8_t*rd;
	uint8_t*wr;
	size_t core_size;
	size_t cnfg_size;
	size_t apid_map_size;
	size_t apid_owner_size;
	size_t rd_size;
	size_t wr_size;
}arb_case;

static void arb_set_status(arb_case*f,size_t offset,uint32_t status){
	arb_write(f->rd,offset+PMIC_ARB_STATUS,status);
}

static int arb_case_init(arb_case*f,enum pmic_arb_revision revision,uint16_t base_apid,uint16_t apid_count,size_t rd_size,size_t wr_size){
	memzero(f,sizeof(*f));
	f->core_size=0x1000;
	f->cnfg_size=0x1000;
	f->apid_map_size=PMIC_ARB_MAX_PERIPHS_V8*sizeof(uint32_t);
	f->apid_owner_size=PMIC_ARB_MAX_PERIPHS_V8*sizeof(uint32_t);
	f->rd_size=rd_size;
	f->wr_size=wr_size;
	f->core=qcom_pmic_fixture_mmio(f->core_size);
	f->cnfg=qcom_pmic_fixture_mmio(f->cnfg_size);
	f->apid_map=qcom_pmic_fixture_mmio(f->apid_map_size);
	f->apid_owner=qcom_pmic_fixture_mmio(f->apid_owner_size);
	f->rd=qcom_pmic_fixture_mmio(f->rd_size);
	f->wr=qcom_pmic_fixture_mmio(f->wr_size);
	if(!f->core||!f->cnfg||!f->apid_map||!f->apid_owner||!f->rd||!f->wr)return ENOMEM;
	snprintf(f->dev.id,sizeof(f->dev.id),"qcom-spmi-arb-test");
	f->arb=(pmic_arb){
		.dev=&f->dev,
		.core=f->core,
		.core_size=f->core_size,
		.rd_base=f->rd,
		.rd_size=f->rd_size,
		.wr_base=f->wr,
		.wr_size=f->wr_size,
		.apid_map=f->apid_map,
		.apid_map_size=f->apid_map_size,
		.revision=revision,
		.version=revision==PMIC_ARB_V8P5?PMIC_ARB_VERSION_V8P5_MIN:PMIC_ARB_VERSION_V8_MIN,
		.ee=0,
		.max_periphs=PMIC_ARB_MAX_PERIPHS_V8,
	};
	f->bus=(pmic_arb_bus){
		.arb=&f->arb,
		.intr=f->cnfg,
		.cnfg=f->cnfg,
		.intr_size=f->cnfg_size,
		.cnfg_size=f->cnfg_size,
		.apid_owner=f->apid_owner,
		.apid_owner_size=f->apid_owner_size,
		.base_apid=base_apid,
		.apid_count=apid_count,
		.min_apid=base_apid,
		.max_apid=base_apid,
	};
	spinlock_init(&f->bus.hw_lock);
	f->bus.controller.private=&f->bus;
	f->bus.controller.max_transfer=8;
	f->domain.host_data=&f->bus;
	f->bus.ppid_to_apid=zalloc(PMIC_ARB_MAX_PPID*sizeof(*f->bus.ppid_to_apid));
	f->bus.apids=zalloc(f->arb.max_periphs*sizeof(*f->bus.apids));
	if(!f->bus.ppid_to_apid||!f->bus.apids)return ENOMEM;
	return 0;
}

static void arb_case_free(arb_case*f){
	free(f->bus.ppid_to_apid);
	free(f->bus.apids);
	free(f->core);
	free(f->cnfg);
	free(f->apid_map);
	free(f->apid_owner);
	free(f->rd);
	free(f->wr);
	memzero(f,sizeof(*f));
}

static int arb_map(pmic_arb_bus*bus,uint16_t ppid,uint16_t apid,uint8_t owner){
	pmic_arb*arb=bus->arb;
	uint32_t value;
	if(apid>=arb->max_periphs||ppid>=PMIC_ARB_MAX_PPID)return ERANGE;
	bus->apids[apid]=(struct pmic_arb_apid){
		.ppid=ppid,
		.write_ee=owner,
		.irq_ee=owner,
		.valid=true,
	};
	bus->ppid_to_apid[ppid]=apid|PMIC_ARB_APID_VALID;
	if(apid<bus->min_apid)bus->min_apid=apid;
	if(apid>bus->max_apid)bus->max_apid=apid;
	if(pmic_arb_is_v8(arb->revision)){
		value=(uint32_t)(ppid&0x1fffU)|PMIC_ARB_IRQ_OWNER_V8;
		arb_write(arb->apid_map,4U*apid,value);
		arb_write(bus->apid_owner,4U*(apid-bus->base_apid),owner);
	}
	return 0;
}

static int arb_version_test(void){
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	check(pmic_arb_version_revision(0)==PMIC_ARB_V1);
	check(pmic_arb_version_revision(PMIC_ARB_VERSION_V2_MIN-1U)==PMIC_ARB_V1);
	check(pmic_arb_version_revision(PMIC_ARB_VERSION_V2_MIN)==PMIC_ARB_V2);
	check(pmic_arb_version_revision(PMIC_ARB_VERSION_V3_MIN-1U)==PMIC_ARB_V2);
	check(pmic_arb_version_revision(PMIC_ARB_VERSION_V3_MIN)==PMIC_ARB_V3);
	check(pmic_arb_version_revision(PMIC_ARB_VERSION_V5_MIN-1U)==PMIC_ARB_V3);
	check(pmic_arb_version_revision(PMIC_ARB_VERSION_V5_MIN)==PMIC_ARB_V5);
	check(pmic_arb_version_revision(PMIC_ARB_VERSION_V7_MIN-1U)==PMIC_ARB_V5);
	check(pmic_arb_version_revision(PMIC_ARB_VERSION_V7_MIN)==PMIC_ARB_V7);
	check(pmic_arb_version_revision(PMIC_ARB_VERSION_V8_MIN-1U)==PMIC_ARB_V7);
	check(pmic_arb_version_revision(PMIC_ARB_VERSION_V8_MIN)==PMIC_ARB_V8);
	check(pmic_arb_version_revision(PMIC_ARB_VERSION_V8P5_MIN-1U)==PMIC_ARB_V8);
	check(pmic_arb_version_revision(PMIC_ARB_VERSION_V8P5_MIN)==PMIC_ARB_V8P5);
	check(pmic_arb_is_v8(PMIC_ARB_V8)&&pmic_arb_is_v8(PMIC_ARB_V8P5)&&!pmic_arb_is_v8(PMIC_ARB_V7));
	check(!strcmp(pmic_arb_revision_name(PMIC_ARB_V8),"v8"));
	check(!strcmp(pmic_arb_revision_name(PMIC_ARB_V8P5),"v8.5"));
	#undef check
	log_info("Qualcomm SPMI arbiter revisions: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int arb_probe_rollback_test(void){
	return pmic_arb_probe_rollback_error(EINVAL,0)==EINVAL&&
		pmic_arb_probe_rollback_error(EINVAL,EBUSY)==EBUSY?0:EIO;
}

static int arb_status_round(arb_case*f,uint32_t status,int expected){
	uint8_t value=0;
	arb_set_status(f,0,status);
	arb_write(f->rd,PMIC_ARB_RDATA0,0xa5);
	return pmic_arb_controller_read(&f->bus.controller,SPMI_CMD_EXT_READL,0,0,&value,1)==expected;
}

static int arb_status_test(void){
	static arb_case legacy,current;
	unsigned passed=0,failed=0;
	int r;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if((r=arb_case_init(&legacy,PMIC_ARB_V8,0,1,0x100,0x100)))goto out;
	if((r=arb_case_init(&current,PMIC_ARB_V8P5,0,1,0x100,0x100)))goto out;
	if((r=arb_map(&legacy.bus,0,0,0)))goto out;
	if((r=arb_map(&current.bus,0,0,0)))goto out;
	check(arb_status_round(&legacy,PMIC_ARB_STATUS_DONE,0));
	check(arb_status_round(&legacy,PMIC_ARB_STATUS_DONE|PMIC_ARB_STATUS_FAILURE,EIO));
	check(arb_status_round(&legacy,PMIC_ARB_STATUS_DONE|PMIC_ARB_STATUS_DENIED,EPERM));
	check(arb_status_round(&legacy,PMIC_ARB_STATUS_DONE|PMIC_ARB_STATUS_DROPPED,EIO));
	check(arb_status_round(&current,PMIC_ARB_STATUS_DONE,0));
	check(arb_status_round(&current,PMIC_ARB_STATUS_DONE|PMIC_ARB_STATUS_FAILURE,EIO));
	check(arb_status_round(&current,PMIC_ARB_STATUS_DONE|PMIC_ARB_STATUS_V8P5_CRC,EIO));
	check(arb_status_round(&current,PMIC_ARB_STATUS_DONE|PMIC_ARB_STATUS_V8P5_PARITY,EIO));
	check(arb_status_round(&current,PMIC_ARB_STATUS_DONE|PMIC_ARB_STATUS_V8P5_NACK,EIO));
	check(arb_status_round(&current,PMIC_ARB_STATUS_DONE|PMIC_ARB_STATUS_V8P5_DENIED,EPERM));
	check(arb_status_round(&current,PMIC_ARB_STATUS_DONE|PMIC_ARB_STATUS_V8P5_DROPPED,EIO));
	check(arb_status_round(&current,0,ETIMEDOUT));
	check(arb_status_round(&current,PMIC_ARB_STATUS_DONE|BIT(7),0));
	r=failed?EIO:0;
out:
	arb_case_free(&current);
	arb_case_free(&legacy);
	#undef check
	log_debug("Qualcomm SPMI arbiter status: %u passed, %u failed",passed,failed);
	return r;
}

typedef struct arb_irq_sink{
	arb_case*fixture;
	unsigned calls;
	bool acknowledged;
}arb_irq_sink;

static bool arb_irq_reassert(unsigned irq,void*arg){
	arb_irq_sink*sink=arg;
	arb_case*f=sink->fixture;
	(void)irq;
	sink->calls++;
	sink->acknowledged=arb_read(f->wr,0x108)==BIT(0)&&
		*(uint8_t*)(f->wr+PMIC_ARB_WDATA0)==BIT(0);
	/* A completed conversion may wake the next requester on another CPU. */
	arb_write(f->wr,0x108,0);
	arb_write(f->wr,PMIC_ARB_WDATA0,0);
	return true;
}

static void arb_irq_late_ack(irq_data*data,uint64_t token){
	(void)token;
	pmic_arb_irq_ack(data);
}

static int arb_irq_test(void){
	static const struct{
		irq_type type;
		uint8_t set_type;
		uint8_t high;
		uint8_t low;
	}triggers[]={
		{IRQ_TYPE_EDGE_RISING,1,1,0},
		{IRQ_TYPE_EDGE_FALLING,1,0,1},
		{IRQ_TYPE_EDGE_BOTH,1,1,1},
		{IRQ_TYPE_LEVEL_HIGH,0,1,0},
		{IRQ_TYPE_LEVEL_LOW,0,0,1},
	};
	static const uint8_t bits[]={BIT(0),BIT(7)};
	static arb_case f;
	irq_domain*domain=NULL;
	arb_irq_sink sink={.fixture=&f};
	unsigned irq=IRQ_COUNT;
	unsigned passed=0,failed=0;
	int r;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if((r=arb_case_init(&f,PMIC_ARB_V8P5,0,1,0x100,0x1000)))goto out;
	if((r=arb_map(&f.bus,0,0,0)))goto out;
	arb_set_status(&f,0,PMIC_ARB_STATUS_DONE);
	arb_write(f.wr,PMIC_ARB_STATUS,PMIC_ARB_STATUS_DONE);
	for(unsigned i=0;i<ARRAY_SIZE(bits);i++){
		for(unsigned t=0;t<ARRAY_SIZE(triggers);t++){
			uint8_t expected[3]={(uint8_t)(0x5a&~bits[i]),0x5a,0x5a};
			irq_data data={
				.chip_data=&f.bus,
				.hwirq=(uint64_t)(i?(7U<<13):0),
			};
			if(triggers[t].set_type)expected[0]|=bits[i];
			if(triggers[t].high)expected[1]|=bits[i];
			if(triggers[t].low)expected[2]|=bits[i];
			memset(f.wr,0,f.wr_size);
			arb_write(f.wr,PMIC_ARB_STATUS,PMIC_ARB_STATUS_DONE);
			arb_write(f.rd,PMIC_ARB_RDATA0,0x5a5a5a);
			check(pmic_arb_irq_set_type(&data,triggers[t].type)==0);
			check(!memcmp(f.wr+PMIC_ARB_WDATA0,expected,sizeof(expected)));
			check(arb_read(f.wr,PMIC_ARB_CMD)!=0);
		}
	}
	for(unsigned i=0;i<ARRAY_SIZE(bits);i++){
		irq_data data={
			.chip_data=&f.bus,.hwirq=(uint64_t)(i?(7U<<13):0),
			.type=IRQ_TYPE_EDGE_RISING,
		};
		memset(f.wr,0,f.wr_size);
		arb_write(f.wr,PMIC_ARB_STATUS,PMIC_ARB_STATUS_DONE);
		pmic_arb_irq_ack(&data);
		check(arb_read(f.wr,0x108)==bits[i]);
		check(*(uint8_t*)(f.wr+PMIC_ARB_WDATA0)==bits[i]);
		memset(f.wr,0,f.wr_size);
		arb_write(f.wr,PMIC_ARB_STATUS,PMIC_ARB_STATUS_DONE);
		pmic_arb_irq_disable(&data);
		check(*(uint8_t*)(f.wr+PMIC_ARB_WDATA0)==bits[i]);
		check(arb_read(f.wr,0x108)==0);
		memset(f.wr,0,f.wr_size);
		arb_write(f.wr,PMIC_ARB_STATUS,PMIC_ARB_STATUS_DONE);
		arb_write(f.rd,PMIC_ARB_RDATA0,0);
		pmic_arb_irq_enable(&data);
		check(arb_read(f.wr,0x100)==PMIC_ARB_ACC_ENABLE);
		check(((uint8_t*)(f.wr+PMIC_ARB_WDATA0))[0]==bits[i]);
		check(((uint8_t*)(f.wr+PMIC_ARB_WDATA0))[1]==bits[i]);
	}
	{
		irq_data data={.chip_data=&f.bus,.hwirq=0};
		memset(f.wr,0,f.wr_size);
		check(pmic_arb_irq_set_type(&data,IRQ_TYPE_NONE)==EINVAL);
		check(arb_read(f.wr,PMIC_ARB_CMD)==0);
	}
	f.bus.chip=(irq_chip){
		.name="spmi-ack-test",.eoi=arb_irq_late_ack,
		.set_type=pmic_arb_irq_set_type,
	};
	arb_write(f.wr,PMIC_ARB_STATUS,PMIC_ARB_STATUS_DONE);
	domain=irq_domain_create("spmi-ack-test",NULL,-1,1,&f.bus.chip,
		&pmic_arb_domain_ops,&f.bus,NULL,0);
	if(!domain){r=ENOMEM;goto out;}
	if((r=irq_domain_create_mapping(domain,0,IRQ_TYPE_EDGE_RISING,&irq)))goto out;
	if((r=irq_register(irq,arb_irq_reassert,&sink,"spmi-ack-test")))goto out;
	irq_enable(irq);
	arb_write(f.wr,0x108,0);
	arb_write(f.wr,PMIC_ARB_WDATA0,0);
	check(irq_dispatch_domain(domain,0,0)&&sink.calls==1);
	check(!sink.acknowledged&&arb_read(f.wr,0x108)==BIT(0)&&
		arb_read(f.wr,PMIC_ARB_WDATA0)==BIT(0));
	f.bus.chip.ack_irq=pmic_arb_irq_ack;
	f.bus.chip.eoi=pmic_arb_irq_eoi;
	arb_write(f.wr,0x108,0);
	arb_write(f.wr,PMIC_ARB_WDATA0,0);
	check(irq_dispatch_domain(domain,0,0)&&sink.calls==2);
	check(sink.acknowledged);
	check(arb_read(f.wr,0x108)==0);
	check(arb_read(f.wr,PMIC_ARB_WDATA0)==0);
	check(irq_set_type(irq,IRQ_TYPE_LEVEL_HIGH)==0);
	arb_write(f.wr,0x108,0);
	arb_write(f.wr,PMIC_ARB_WDATA0,0);
	check(irq_dispatch_domain(domain,0,0)&&sink.calls==3);
	check(!sink.acknowledged&&arb_read(f.wr,0x108)==BIT(0)&&
		arb_read(f.wr,PMIC_ARB_WDATA0)==BIT(0));
	r=failed?EIO:0;
out:
	if(irq<IRQ_COUNT){
		int cleanup=irq_unregister(irq);
		if(!r)r=cleanup;
	}
	if(domain){
		int cleanup=irq_domain_dispose_mappings(domain);
		if(!cleanup)cleanup=irq_domain_remove(domain);
		if(!r)r=cleanup;
	}
	arb_case_free(&f);
	#undef check
	log_info("Qualcomm SPMI arbiter IRQ: %u passed, %u failed",passed,failed);
	return r;
}

static int arb_dual_bus_test(void){
	static arb_case f;
	pmic_arb_bus second={0};
	uint8_t cnfg[0x200]={0};
	uint8_t owner[16]={0};
	uint8_t first_value=0,second_value=0;
	unsigned passed=0,failed=0;
	int r;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if((r=arb_case_init(&f,PMIC_ARB_V8P5,0,1,0x100,0x100)))goto out;
	if((r=arb_map(&f.bus,0,0,0)))goto out;
	second=(pmic_arb_bus){
		.arb=&f.arb,
		.intr=cnfg,
		.cnfg=cnfg,
		.intr_size=sizeof(cnfg),
		.cnfg_size=sizeof(cnfg),
		.apid_owner=owner,
		.apid_owner_size=sizeof(owner),
		.base_apid=2,
		.apid_count=1,
		.min_apid=2,
		.max_apid=2,
		.controller={.private=&second,.max_transfer=8},
	};
	spinlock_init(&second.hw_lock);
	second.ppid_to_apid=zalloc(PMIC_ARB_MAX_PPID*sizeof(*second.ppid_to_apid));
	second.apids=zalloc(f.arb.max_periphs*sizeof(*second.apids));
	if(!second.ppid_to_apid||!second.apids){r=ENOMEM;goto out;}
	if((r=arb_map(&second,0,2,0)))goto out;
	arb_set_status(&f,0,PMIC_ARB_STATUS_DONE);
	arb_write(f.rd,PMIC_ARB_RDATA0,0x31);
	arb_set_status(&f,0x40,PMIC_ARB_STATUS_DONE);
	arb_write(f.rd,0x40+PMIC_ARB_RDATA0,0x72);
	check(pmic_arb_controller_read(&f.bus.controller,SPMI_CMD_EXT_READL,0,0,&first_value,1)==0);
	check(pmic_arb_controller_read(&second.controller,SPMI_CMD_EXT_READL,0,0,&second_value,1)==0);
	check(first_value==0x31&&second_value==0x72);
	check(second.ppid_to_apid[1]==0);
	check(pmic_arb_ppid_to_apid(&second,1,&f.bus.last_apid)==ENODEV);
	r=failed?EIO:0;
out:
	free(second.ppid_to_apid);
	free(second.apids);
	arb_case_free(&f);
	#undef check
	log_info("Qualcomm SPMI arbiter bus isolation: %u passed, %u failed",passed,failed);
	return r;
}

static int arb_max_apid_test(void){
	static arb_case f;
	uint8_t value=0,readback=0;
	irq_fwspec spec={
		.param_count=4,
		.param={0,0,0,IRQ_TYPE_EDGE_RISING},
	};
	uint64_t hwirq=0;
	irq_type type=IRQ_TYPE_NONE;
	size_t read_offset=0x20U*(PMIC_ARB_MAX_PERIPHS_V8-1U);
	size_t write_offset=0x200U*(PMIC_ARB_MAX_PERIPHS_V8-1U);
	unsigned passed=0,failed=0;
	int r;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	r=arb_case_init(&f,PMIC_ARB_V8P5,PMIC_ARB_MAX_PERIPHS_V8-1U,1,read_offset+0x20,write_offset+0x20);
	if(r)goto out;
	if((r=arb_map(&f.bus,0,PMIC_ARB_MAX_PERIPHS_V8-1U,0)))goto out;
	arb_set_status(&f,read_offset,PMIC_ARB_STATUS_DONE);
	arb_write(f.rd,read_offset+PMIC_ARB_RDATA0,0x6b);
	check(pmic_arb_controller_read(&f.bus.controller,SPMI_CMD_EXT_READL,0,0,&value,1)==0&&value==0x6b);
	arb_write(f.wr,write_offset+PMIC_ARB_STATUS,PMIC_ARB_STATUS_DONE);
	value=0x94;
	check(pmic_arb_controller_write(&f.bus.controller,SPMI_CMD_WRITE,0,0,&value,1)==0);
	check(*(uint8_t*)(f.wr+write_offset+PMIC_ARB_WDATA0)==value);
	check(arb_read(f.wr,write_offset+PMIC_ARB_CMD)!=0);
	check(pmic_arb_domain_ops.translate(&f.domain,&spec,&hwirq,&type)==0);
	check((hwirq&0x1fffU)==PMIC_ARB_MAX_PERIPHS_V8-1U&&type==IRQ_TYPE_EDGE_RISING);
	check(f.bus.min_apid==PMIC_ARB_MAX_PERIPHS_V8-1U&&f.bus.max_apid==PMIC_ARB_MAX_PERIPHS_V8-1U);
	check(pmic_arb_controller_read(&f.bus.controller,SPMI_CMD_EXT_READL,0,0,&readback,1)==0);
	r=failed?EIO:0;
out:
	arb_case_free(&f);
	#undef check
	log_info("Qualcomm SPMI arbiter maximum APID: %u passed, %u failed",passed,failed);
	return r;
}

typedef struct chunk_controller{
	spmi_controller controller;
	spmi_controller*arb;
	struct{
		uint16_t address;
		size_t length;
	}call[4];
	unsigned count;
}chunk_controller;

static int chunk_read(spmi_controller*controller,uint8_t opcode,uint8_t sid,uint16_t address,uint8_t*buffer,size_t length){
	chunk_controller*chunk=controller->private;
	if(chunk->count<ARRAY_SIZE(chunk->call)){
		chunk->call[chunk->count].address=address;
		chunk->call[chunk->count].length=length;
		chunk->count++;
	}
	return pmic_arb_controller_read(chunk->arb,opcode,sid,address,buffer,length);
}

static int arb_chunk_test(void){
	static const spmi_controller_ops ops={.read=chunk_read};
	static arb_case f;
	chunk_controller chunk={0};
	spmi_device spmi={0};
	uint8_t buffer[9]={0},value;
	unsigned passed=0,failed=0;
	int r;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if((r=arb_case_init(&f,PMIC_ARB_V8P5,0,2,0x100,0x100)))goto out;
	if((r=arb_map(&f.bus,4,0,0)))goto out;
	if((r=arb_map(&f.bus,0xff,1,0)))goto out;
	chunk.controller=(spmi_controller){
		.name="qcom-spmi-arb-chunk",
		.ops=&ops,
		.private=&chunk,
		.max_transfer=8,
		.registered=true,
	};
	chunk.arb=&f.bus.controller;
	spinlock_init(&chunk.controller.lock);
	spmi=(spmi_device){.controller=&chunk.controller,.sid=0};
	arb_set_status(&f,0,PMIC_ARB_STATUS_DONE);
	check(spmi_read(&spmi,0x430,buffer,sizeof(buffer))==0);
	check(chunk.count==2&&chunk.call[0].address==0x430&&chunk.call[0].length==8);
	check(chunk.call[1].address==0x438&&chunk.call[1].length==1);
	chunk.count=0;
	arb_set_status(&f,0x20,PMIC_ARB_STATUS_DONE);
	check(spmi_read(&spmi,0xfff7,buffer,sizeof(buffer))==0);
	check(chunk.count==2&&chunk.call[0].address==0xfff7&&chunk.call[0].length==8);
	check(chunk.call[1].address==0xffff&&chunk.call[1].length==1);
	chunk.count=0;
	check(spmi_read(&spmi,0xfff8,buffer,sizeof(buffer))==ERANGE&&chunk.count==0);
	check(spmi_read(&spmi,0xffff,buffer,2)==ERANGE&&chunk.count==0);
	value=0;
	check(pmic_arb_controller_read(&f.bus.controller,SPMI_CMD_EXT_READL,0,0,&value,9)==EINVAL);
	r=failed?EIO:0;
out:
	arb_case_free(&f);
	#undef check
	log_info("Qualcomm SPMI arbiter chunking: %u passed, %u failed",passed,failed);
	return r;
}

static int arb_probe_pmic(const driver*drv,fdt*tree,int node){
	static const uint8_t one_usid=1;
	of_match match={"qcom,spmi-pmic",&one_usid};
	device dev={0};
	void*data;
	int r;
	if(!drv||!drv->probe||!drv->data_size)return ENOTSUP;
	if(!(data=zalloc(drv->data_size)))return ENOMEM;
	dev.of=(of_node){.fdt=tree,.node=node,.match=&match};
	dev.driver=drv;
	dev.data=data;
	spinlock_init(&dev.lock);
	r=drv->probe(&dev);
	free(data);
	return r;
}

static int arb_bus_id_test(void)
{
	static arb_case f;
	unsigned int passed = 0, failed = 0;
	int r;

#define check(c) do { \
	if (c) \
		passed++; \
	else { \
		failed++; \
		log_error("FAIL: %s", #c); \
	} \
} while (0)
	r = arb_case_init(&f, PMIC_ARB_V7, 0, 0, 0x100, 0x100);
	if (r)
		goto out;
	f.arb.max_periphs = PMIC_ARB_MAX_PERIPHS_V7;
	arb_write(f.core, PMIC_ARB_FEATURES, 7);
	arb_write(f.core, PMIC_ARB_FEATURES + 4, 5);
	free(f.bus.ppid_to_apid);
	free(f.bus.apids);
	f.bus.ppid_to_apid = NULL;
	f.bus.apids = NULL;
	f.bus.id = 1;
	check(pmic_arb_init_mapping(&f.bus) == 0 &&
	      f.bus.base_apid == 7 && f.bus.apid_count == 5);
	r = failed ? EIO : 0;
out:
	arb_case_free(&f);
#undef check
	log_info("Qualcomm SPMI arbiter bus ID: %u passed, %u failed",
		passed, failed);
	return r;
}

static int arb_identity_test(void){
	qcom_pmic_fixture*fixture=NULL;
	const driver*drv;
	fdt tree=NULL;
	uint8_t page[16]={0};
	int controller,first,second,third,node,r=ENOMEM;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!(tree=zalloc(4096))||!(fixture=zalloc(sizeof(*fixture))))goto out;
	if(fdt_create_empty_tree(tree,4096)){r=EINVAL;goto out;}
	if((controller=fdt_add_subnode(tree,0,"spmi@0"))<0){r=EINVAL;goto out;}
	for(node=0;node<3;node++){
		int child;
		char name[16];
		snprintf(name,sizeof(name),"pmic%d@%d",node,node);
		if((child=fdt_add_subnode(tree,controller,name))<0){r=EINVAL;goto out;}
		if(fdt_setprop_string(tree,child,"compatible","qcom,spmi-pmic")||
			fdt_setprop_u32(tree,child,"reg",(uint32_t)node)){r=EINVAL;goto out;}
	}
	controller=of_path_offset(tree,"/spmi@0");
	if(controller<0||(first=of_subnode_offset(tree,controller,"pmic0@0"))<0||
		(second=of_subnode_offset(tree,controller,"pmic1@1"))<0||
		(third=of_subnode_offset(tree,controller,"pmic2@2"))<0){r=EINVAL;goto out;}
	if((r=qcom_pmic_fixture_init(fixture,tree,controller,"arb-identity")))goto out;
	if((r=qcom_pmic_fixture_register(fixture)))goto out;
	if(!(drv=driver_find_by_id("qcom-spmi-pmic"))){r=ENOTSUP;goto out;}
	if((r=qcom_pmic_fixture_set_fault(fixture,0,0x104,EIO,0,0)))goto out;
	if((r=qcom_pmic_fixture_set_fault(fixture,1,0x104,EPERM,0,0)))goto out;
	page[1]=0x11;
	page[2]=0x22;
	page[3]=0x33;
	page[4]=0x51;
	page[5]=0x44;
	if((r=qcom_pmic_fixture_fill(fixture,2,0x100,page,sizeof(page))))goto out;
	check(arb_probe_pmic(drv,&tree,first)==ENODEV);
	check(arb_probe_pmic(drv,&tree,second)==EPERM);
	check(arb_probe_pmic(drv,&tree,third)==0);
	r=failed?EIO:0;
out:
	if(fixture&&fixture->registered)qcom_pmic_fixture_unregister(fixture);
	free(fixture);
	free(tree);
	#undef check
	log_info("Qualcomm PMIC identity errors: %u passed, %u failed",passed,failed);
	return r;
}

static int qcom_spmi_arb_test(void){
	int r;
	if((r=arb_version_test()))return r;
	if((r=arb_probe_rollback_test()))return r;
	if((r=arb_status_test()))return r;
	if((r=arb_irq_test()))return r;
	if((r=arb_dual_bus_test()))return r;
	r = arb_bus_id_test();
	if (r)
		return r;
	if((r=arb_max_apid_test()))return r;
	if((r=arb_chunk_test()))return r;
	if((r=arb_identity_test()))return r;
	return 0;
}

REGISTER_DRIVER_SELFTEST(
	qcom_spmi_arb,"qcom-spmi-arb",
	"Qualcomm SPMI PMIC arbiter revision, status, transport and IRQ",
	qcom_spmi_arb_test,SELFTEST_DEFAULT
);
