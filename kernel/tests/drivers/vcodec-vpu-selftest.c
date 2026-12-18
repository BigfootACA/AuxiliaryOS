// SPDX-License-Identifier: GPL-2.0-only
/*
 * VPU register sequences against a fake register window: every write and
 * every clock, domain and reset switch is recorded and compared with the
 * order Linux iris (VPU 3.0, 3.3, 3.5) and venus (4xx) use.
 */
#define TAG "vcodec-vpu-test"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/media/qcom/vcodec/vcodec-internal.h"

#define CHECK(cond,what) do{if(cond)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)

typedef struct vpu_fake{
	struct{
		uint32_t offset,value;
	}regs[64];
	unsigned nregs,delays;
	char trace[1536];
	size_t length;
	const char*fail_resource;
	bool codec_domain[2];	/* the Venus codec GDSCs, under software control */
	bool codec_status_dead;	/* the wrapper never reports a codec powered */
}vpu_fake;

static unsigned passed,failed;

static uint32_t*reg(vpu_fake*f,uint32_t offset){
	for(unsigned i=0;i<f->nregs;i++)if(f->regs[i].offset==offset)return &f->regs[i].value;
	if(f->nregs>=ARRAY_SIZE(f->regs))return NULL;
	f->regs[f->nregs]=(typeof(f->regs[0])){offset,0};
	return &f->regs[f->nregs++].value;
}

static void emit(vpu_fake*f,const char*fmt,const char*name,uint32_t a,uint32_t b){
	int n;
	if(f->length>=sizeof(f->trace))return;
	if(name)n=snprintf(f->trace+f->length,sizeof(f->trace)-f->length,fmt,name);
	else n=snprintf(f->trace+f->length,sizeof(f->trace)-f->length,fmt,a,b);
	if(n>0)f->length+=(size_t)n;
}

/*
 * The NoC reset acknowledges what was requested. A Venus codec's wrapper
 * power status follows its GDSC, which software keeps on: the MMCC power
 * control register cannot collapse it (or, codec_status_dead, the wrapper
 * never reports it at all).
 */
static uint32_t fake_read(void*context,uint32_t offset){
	vpu_fake*f=context;
	uint32_t*value;
	if(offset==0x1f004U)offset=0x1f000U;
	else if(offset==0xe0090U||offset==0xe0110U)
		return !f->codec_status_dead&&f->codec_domain[offset==0xe0110U]?BIT(1):0;
	value=reg(f,offset);
	return value?*value:0;
}

static void fake_write(void*context,uint32_t offset,uint32_t data){
	vpu_fake*f=context;
	uint32_t*value=reg(f,offset);
	if(value)*value=data;
	emit(f,"w %x=%x ",NULL,offset,data);
}

static void fake_delay(void*context,unsigned microseconds){
	(void)microseconds;
	((vpu_fake*)context)->delays++;
}

static int fake_resource(void*context,vcodec_res_kind kind,const char*name,bool on){
	static const char*const kinds[]={"clk","pd","rst","crst"};
	vpu_fake*f=context;
	char fmt[16];
	if(on&&f->fail_resource&&!strcmp(f->fail_resource,name))return EIO;
	if(kind==VCODEC_RES_DOMAIN&&!strncmp(name,"vcodec",6)&&(name[6]=='0'||name[6]=='1')&&!name[7])
		f->codec_domain[name[6]-'0']=on;
	snprintf(fmt,sizeof(fmt),"%c%s %%s ",on?'+':'-',kinds[kind]);
	emit(f,fmt,name,0,0);
	return 0;
}

static vpu_fake fake;
static const vcodec_io fake_io={
	.context=&fake,
	.read=fake_read,
	.write=fake_write,
	.delay=fake_delay,
	.resource=fake_resource,
};

static void setup(vcodec_core*core,const vcodec_soc*soc){
	static const uint32_t ready[][2]={
		{0xb0010,0xffffffffU},	/* interrupt mask: all masked */
		{0xa004c,1},		/* Iris CTRL_STATUS: booted */
		{0xe0004,1},		/* MVP NoC low power: done */
		{0xe0030,1},		/* video-ctl NoC low power: done */
		{0xb0060,1},		/* CPU NoC low power: done */
		{0x70,BIT(22)},{0x74,BIT(22)},{0x78,BIT(22)},{0x7c,BIT(22)},	/* pipes idle */
		{0xd204c,1},		/* Venus SCIACMDARG0: booted */
		{0xe200c,BIT(24)},	/* Venus AXI halt: idle */
	};
	memzero(&fake,sizeof(fake));
	for(size_t i=0;i<ARRAY_SIZE(ready);i++)*reg(&fake,ready[i][0])=ready[i][1];
	memzero(core,sizeof(*core));
	core->soc=soc;
	core->io=&fake_io;
	core->queue_iova=0x40000000U;
	core->sfr_iova=0x40500000U;
}

static bool expect(const char*want,const char*what){
	bool ok=!strcmp(fake.trace,want);
	CHECK(ok,what);
	if(!ok)log_error("  got:  %s\n  want: %s",fake.trace,want);
	fake.length=0;
	fake.trace[0]=0;
	return ok;
}

static void iris_tests(void){
	static const char boot_vpu3[]="w a0064=40000000 w a0068=400000 w a0054=40000000 w a0050=1 w a005c=40500001 "
		"w a0048=1 w a0058=1 w a0148=1 w a0168=0 w a0160=3 w a0160=2 w a0160=0 ";
	static const char boot_vpu35[]="w a0064=40000000 w a0068=400000 w a0054=40000000 w a0050=1 w a005c=40500001 "
		"w b0078=1 w a0048=1 w a0058=1 w a0148=1 w a0168=0 w a0160=3 w a0160=2 w a0160=0 ";
	static const char ctrl_off_vpu3[]="w a0168=3 w e0000=1 w b005c=1 w b0054=0 w c0014=3 w c0018=1 w c0018=0 w c0014=0 "
		"-clk core -clk iface -pd venus ";
	char collapsed[sizeof(ctrl_off_vpu3)+64];
	static vcodec_core core;
	const vcodec_vpu_ops*vpu=vcodec_soc_sm8550.vpu;
	CHECK(vpu==&vcodec_vpu_iris3&&vcodec_soc_sm8650.vpu==vpu&&vcodec_soc_sm8750.vpu==vpu&&
		vpu->regs_min<=0xf0000U,"the three Iris SoCs share one VPU and fit the 0xf0000 window");
	if(vpu!=&vcodec_vpu_iris3)return;
	/* VPU 3.0 */
	setup(&core,&vcodec_soc_sm8550);
	CHECK(!vpu->power_on(&core),"VPU 3.0 powers on");
	expect("+pd venus +rst bus -rst bus +clk iface +clk core +pd vcodec0 +clk vcodec0_core w b0088=0 w b0010=fffffff3 ",
		"VPU 3.0 power on: controller, bus reset, clocks, core, presets, interrupts unmasked");
	CHECK(!vpu->boot(&core),"VPU 3.0 boots");
	expect(boot_vpu3,"VPU 3.0 boot: UC region, queue table, SFR+arch, CTRL_INIT, then bridge reset");
	vpu->power_off(&core);
	expect(strcat(strcpy(collapsed,"-clk vcodec0_core -pd vcodec0 "),ctrl_off_vpu3),
		"a collapsed core loses only its clock and domain before the controller powers off");
	*reg(&fake,0xb0080)=BIT(1);
	vpu->power_off(&core);
	expect("w 1f000=3 w 1f000=0 w a0160=3 w a0160=2 w a0160=0 -clk vcodec0_core -pd vcodec0 w a0168=3 w e0000=1 "
		"w b005c=1 w b0054=0 w c0014=3 w c0018=1 w c0018=0 w c0014=0 -clk core -clk iface -pd venus ",
		"VPU 3.0 power off: NoC reset, bridge reset, then the controller's NoC and AXI halt");
	/* VPU 3.3 */
	setup(&core,&vcodec_soc_sm8650);
	CHECK(!vpu->power_on(&core),"VPU 3.3 powers on");
	expect("+pd venus +rst bus +rst core -rst bus -rst core +clk iface +clk core +pd vcodec0 +clk vcodec0_core "
		"w b0088=0 w b0010=fffffff3 ","VPU 3.3 power on pulses both clock resets");
	CHECK(!vpu->boot(&core),"VPU 3.3 boots");
	expect(boot_vpu3,"VPU 3.3 boots like VPU 3.0");
	*reg(&fake,0xb0080)=BIT(1);
	vpu->power_off(&core);
	expect("w e0000=1 w e0000=0 w a0160=3 w a0160=2 w a0160=0 -clk vcodec0_core -pd vcodec0 "
		"w a0168=3 w b005c=1 w b0054=0 w c0014=3 w c0018=1 w c0018=0 w c0014=0 "
		"+rst bus +rst core -rst bus -rst core w e0020=1 w e0018=1 w e0028=2 +crst xo w e0018=0 -crst xo w e0028=0 w e0020=0 "
		"-clk core -pd venus -clk iface ",
		"VPU 3.3 power off: MNoC handshake, then the NoC reset around xo");
	/* VPU 3.5 */
	setup(&core,&vcodec_soc_sm8750);
	CHECK(!vpu->power_on(&core),"VPU 3.5 powers on");
	expect("+pd venus +clk iface1 +clk core_freerun +clk core +pd vcodec0 +clk iface +clk vcodec0_core_freerun "
		"+clk vcodec0_core w b0088=0 w b0010=fffffff3 ","VPU 3.5 power on runs from the free-running clocks");
	CHECK(!vpu->boot(&core),"VPU 3.5 boots");
	expect(boot_vpu35,"VPU 3.5 boot sets WRAPPER_SPARE_0 before CTRL_INIT");
	*reg(&fake,0xb0080)=BIT(1);
	vpu->power_off(&core);
	expect("w e0000=1 w e0000=0 w a0160=3 w a0160=2 w a0160=0 -clk vcodec0_core -pd vcodec0 -clk vcodec0_core_freerun "
		"-clk iface w a0168=3 w b005c=1 w b005c=0 w e002c=1 w e002c=0 w b0054=0 -clk core -clk core_freerun -clk iface1 "
		"-pd venus +rst bus0 +rst bus1 +rst core +rst vcodec0_core -rst bus0 -rst bus1 -rst core -rst vcodec0_core ",
		"VPU 3.5 power off: video-ctl NoC handshake, then the resets after the domain");
	/* What VPU 3.0 does differently from 3.5 is exactly the quirks. */
	setup(&core,&vcodec_soc_sm8550);
	core.soc=&vcodec_soc_sm8750;
	(void)vpu->boot(&core);
	core.soc=&vcodec_soc_sm8550;
	expect(boot_vpu35,"the spare register follows the table's quirks");
	/* rollback, failures and the runtime registers */
	setup(&core,&vcodec_soc_sm8550);
	fake.fail_resource="core";
	CHECK(vpu->power_on(&core)==EIO,"a failing clock fails the power on");
	expect("+pd venus +rst bus -rst bus +clk iface -clk iface -pd venus ","what was switched on is switched off again");
	setup(&core,&vcodec_soc_sm8550);
	*reg(&fake,0xa004c)=0x4;
	CHECK(vpu->boot(&core)==EINVAL,"a refused UC region fails the boot");
	setup(&core,&vcodec_soc_sm8550);
	*reg(&fake,0xa004c)=0;
	CHECK(vpu->boot(&core)==ETIMEDOUT&&fake.delays==1000,"a silent VPU times out after 1000 polls");
	setup(&core,&vcodec_soc_sm8550);
	core.queue_iova=0;
	CHECK(vpu->boot(&core)==EINVAL&&!fake.length,"no queue table, no boot");
	setup(&core,&vcodec_soc_sm8550);
	vpu->raise_doorbell(&core);
	expect("w a0150=1 ","the Iris doorbell is CPU_IC_SOFTINT bit 0");
	*reg(&fake,0xb000c)=BIT(2)|BIT(3);
	CHECK(vpu->irq_status(&core)==(VCODEC_IRQ_MSG|VCODEC_IRQ_WATCHDOG),"A2H and watchdog bits are reported");
	expect("w a001c=1 ","the interrupt is cleared through A2HSOFTINTCLR");
	*reg(&fake,0xb000c)=BIT(30);
	CHECK(vpu->irq_status(&core)==VCODEC_IRQ_MSG,"the idle message counts as a message");
	*reg(&fake,0xa004c)=BIT(8);
	CHECK(!vpu->prepare_collapse(&core),"PC_READY allows the collapse");
	*reg(&fake,0xa004c)=1;
	CHECK(vpu->prepare_collapse(&core)==EAGAIN,"no PC_READY, no collapse");
}

static void venus_tests(void){
	static vcodec_core core;
	const vcodec_vpu_ops*vpu=vcodec_soc_sdm845.vpu;
	CHECK(vpu==&vcodec_vpu_venus4&&vpu->regs_min<=0xff000U,"SDM845 uses the Venus 4xx VPU within the upstream window");
	if(vpu!=&vcodec_vpu_venus4)return;
	setup(&core,&vcodec_soc_sdm845);
	CHECK(!vpu->power_on(&core),"Venus powers on with its codec GDSCs under software control");
	expect("+pd venus +clk core +clk iface +clk bus +pd vcodec0 +clk vcodec0_core +clk vcodec0_bus "
		"+pd vcodec1 +clk vcodec1_core +clk vcodec1_bus ",
		"Venus power on: controller, then each codec's domain and clocks, no MMCC power hand-off");
	CHECK(!vpu->boot(&core),"Venus boots");
	expect("w d2064=40000000 w d2068=300000 w d2054=40000000 w d2050=1 w d205c=40500000 w e0010=8 w d2048=1 ",
		"Venus boot: UC region, queue table, SFR, interrupt mask, CTRL_INIT");
	vpu->power_off(&core);
	expect("w e2008=10000 -clk vcodec0_bus -clk vcodec0_core -pd vcodec0 "
		"-clk vcodec1_bus -clk vcodec1_core -pd vcodec1 -clk bus -clk iface -clk core -pd venus ",
		"Venus power off: AXI halt, codecs, then the controller");
	vpu->raise_doorbell(&core);
	expect("w df018=8000 ","the Venus doorbell is CPU_IC bit 15");
	*reg(&fake,0xe000c)=0x14;
	CHECK(vpu->irq_status(&core)==(VCODEC_IRQ_MSG|VCODEC_IRQ_WATCHDOG),"Venus A2H and watchdog bits");
	expect("w d201c=1 w e0014=14 ","Venus clears A2HSOFTINTCLR and the wrapper status it saw");
	*reg(&fake,0xd204c)=0;
	CHECK(vpu->boot(&core)==ETIMEDOUT&&fake.delays==100,"a silent Venus times out after 100 polls");
	*reg(&fake,0xe2014)=1;
	*reg(&fake,0xd204c)=BIT(8);
	CHECK(!vpu->prepare_collapse(&core),"WFI and PC_READY allow the collapse");
	*reg(&fake,0xe2014)=0;
	CHECK(vpu->prepare_collapse(&core)==EAGAIN,"no WFI, no collapse");
	setup(&core,&vcodec_soc_sdm845);
	fake.codec_status_dead=true;
	CHECK(!vpu->power_on(&core)&&!strstr(fake.trace,"w e0"),
		"a codec the wrapper never reports powered does not fail the power on");
	setup(&core,&vcodec_soc_sdm845);
	fake.fail_resource="vcodec1_core";
	CHECK(vpu->power_on(&core)==EIO,"a failing codec clock fails the power on");
	CHECK(strstr(fake.trace,"-pd vcodec1 ")&&strstr(fake.trace,"-pd vcodec0 ")&&strstr(fake.trace,"-pd venus "),
		"everything switched on is switched off again");
}

static void region_tests(void){
	CHECK(vcodec_uc_region_size(&vcodec_soc_sm8750)==0x400000U,"Iris UC region: 3 MiB of queues and the SFR in 4 MiB");
	CHECK(vcodec_uc_region_size(&vcodec_soc_sdm845)==0x300000U,"Venus UC region: queues, SFR and QDSS in 3 MiB");
}

static int vcodec_vpu_selftest(void){
	passed=failed=0;
	iris_tests();
	venus_tests();
	region_tests();
	log_info("vcodec VPU: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_vpu,"qcom-vcodec-vpu","Qualcomm video codec VPU register sequences",
	vcodec_vpu_selftest,SELFTEST_DEFAULT);
