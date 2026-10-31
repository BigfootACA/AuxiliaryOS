// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/soc/phy/qcom/qcom-qmp-pcie/qcom-qmp-pcie.h"
#include"../../drivers/soc/phy/qcom/qcom-qmp-pcie/hardware-data.h"
#undef TAG
#define TAG "qcom-qmp-pcie-test"
#include<kernel/tests/selftest.h>

#define QMP_TEST_SIZE 0x10000U

typedef struct qmp_test_fixture{
	qcom_qmp_pcie qmp;
	device dev;
	struct qmp_phy_cfg cfg;
	struct qmp_pcie_offsets offsets;
	uint8_t*mem;
	uint8_t tcsr[0x1000];
}qmp_test_fixture;

static qmp_test_fixture qmp_test_state;
static unsigned qmp_test_tcsr_writes;
static unsigned qmp_test_reset_asserts[2];
static unsigned qmp_test_reset_deasserts[2];
static unsigned qmp_test_clock_enables;
static unsigned qmp_test_clock_disables;
static bool qmp_test_clock_fail;
static bool qmp_test_supply_on;
static bool qmp_test_ready;
static bool qmp_test_order_error;
static bool qmp_test_supply_fail;
static bool qmp_test_reset_fail;
static regulator_dev*qmp_test_supply;

static int qmp_test_reg_enable(regulator_dev*rdev){
	(void)rdev;
	if(qmp_test_supply_fail)return EIO;
	qmp_test_supply_on=true;
	return 0;
}

static int qmp_test_reg_disable(regulator_dev*rdev){
	(void)rdev;
	qmp_test_supply_on=false;
	return 0;
}

static const regulator_ops qmp_test_reg_ops={
	.enable=qmp_test_reg_enable,.disable=qmp_test_reg_disable,
};

static const regulator_desc qmp_test_reg_desc={
	.name="qcom-qmp-pcie-test-supply",.ops=&qmp_test_reg_ops,
};

static int qmp_test_reset_assert(reset_controller*controller,uint32_t id){
	(void)id;
	if(!qmp_test_supply_on||!qmp_test_clock_enables)qmp_test_order_error=true;
	qmp_test_reset_asserts[(uintptr_t)controller->private]++;
	return 0;
}

static int qmp_test_reset_deassert(reset_controller*controller,uint32_t id){
	(void)id;
	if(qmp_test_reset_fail)return EIO;
	if(!qmp_test_supply_on)qmp_test_order_error=true;
	qmp_test_reset_deasserts[(uintptr_t)controller->private]++;
	return 0;
}

static const reset_controller_ops qmp_test_reset_ops={
	.assert_reset=qmp_test_reset_assert,
	.deassert_reset=qmp_test_reset_deassert,
};

static int qmp_test_clk_prepare(clk_hw*hw){
	(void)hw;
	return 0;
}

static void qmp_test_clk_unprepare(clk_hw*hw){
	(void)hw;
}

static int qmp_test_clk_enable(clk_hw*hw){
	(void)hw;
	if(qmp_test_clock_fail)return EIO;
	if(!qmp_test_supply_on||!qmp_test_reset_deasserts[0])qmp_test_order_error=true;
	qmp_test_clock_enables++;
	if(qmp_test_ready){
		qcom_qmp_pcie*qmp=&qmp_test_state.qmp;
		mmio_write32(qmp->pcs.base+0x04,SERDES_START|PCS_START);
		mmio_write32(qmp->pcs.base+0x0c,qmp->cfg->pwrdn_ctrl);
	}
	return 0;
}

static void qmp_test_clk_disable(clk_hw*hw){
	(void)hw;
	qmp_test_clock_disables++;
}

static const clk_ops qmp_test_clk_ops={
	.prepare=qmp_test_clk_prepare,.unprepare=qmp_test_clk_unprepare,
	.enable=qmp_test_clk_enable,.disable=qmp_test_clk_disable,
};

static reset_controller qmp_test_reset_controllers[2];
static reset_control qmp_test_reset_controls[2];
static clk_hw qmp_test_clock_hw;
static clk qmp_test_clock;

static int qmp_test_tcsr_write(uint64_t address,uint32_t value){
	(void)address;
	qmp_test_tcsr_writes++;
	mmio_write32(qmp_test_state.tcsr+0x40,value);
	return 0;
}

static const struct qmp_phy_init_tbl qmp_test_serdes[]={
	QMP_PHY_INIT_CFG(0x04,0x11111111),
};

static const struct qmp_phy_init_tbl qmp_test_tx[]={
	QMP_PHY_INIT_CFG_LANE(0x08,0x22222222,1),
	QMP_PHY_INIT_CFG_LANE(0x0c,0x33333333,2),
	QMP_PHY_INIT_CFG(0x10,0x44444444),
};

static const struct qmp_phy_init_tbl qmp_test_rx[]={
	QMP_PHY_INIT_CFG_LANE(0x14,0x55555555,1),
	QMP_PHY_INIT_CFG_LANE(0x18,0x66666666,2),
};

static const struct qmp_phy_init_tbl qmp_test_txz[]={
	QMP_PHY_INIT_CFG(0x1c,0x77777777),
};

static const struct qmp_phy_init_tbl qmp_test_rxz[]={
	QMP_PHY_INIT_CFG(0x20,0x88888888),
};

static const struct qmp_phy_init_tbl qmp_test_pcs[]={
	QMP_PHY_INIT_CFG(0x24,0x99999999),
};

static const struct qmp_phy_init_tbl qmp_test_misc[]={
	QMP_PHY_INIT_CFG(0x28,0xaaaaaaaa),
};

static const struct qmp_phy_init_tbl qmp_test_shared[]={
	QMP_PHY_INIT_CFG(0x2c,0xbbbbbbbb),
};

static const struct qmp_phy_init_tbl qmp_test_4ln[]={
	QMP_PHY_INIT_CFG(0x30,0xcccccccc),
};

static const unsigned int qmp_test_regs[QPHY_LAYOUT_SIZE]={
	[QPHY_SW_RESET]=0x00,
	[QPHY_START_CTRL]=0x04,
	[QPHY_PCS_STATUS]=0x08,
	[QPHY_PCS_POWER_DOWN_CONTROL]=0x0c,
};

static const struct qmp_phy_cfg_tbls qmp_test_tbls={
	.serdes=qmp_test_serdes,.serdes_num=ARRAY_SIZE(qmp_test_serdes),
	.tx=qmp_test_tx,.tx_num=ARRAY_SIZE(qmp_test_tx),
	.rx=qmp_test_rx,.rx_num=ARRAY_SIZE(qmp_test_rx),
	.txz=qmp_test_txz,.txz_num=ARRAY_SIZE(qmp_test_txz),
	.rxz=qmp_test_rxz,.rxz_num=ARRAY_SIZE(qmp_test_rxz),
	.pcs=qmp_test_pcs,.pcs_num=ARRAY_SIZE(qmp_test_pcs),
	.pcs_misc=qmp_test_misc,.pcs_misc_num=ARRAY_SIZE(qmp_test_misc),
	.ln_shrd=qmp_test_shared,.ln_shrd_num=ARRAY_SIZE(qmp_test_shared),
};

static int qmp_test_region(unsigned offset,qmp_pcie_region*out){
	qmp_pcie_region parent={.base=qmp_test_state.mem,.length=QMP_TEST_SIZE};
	return qmp_pcie_subregion(&parent,offset,out);
}

static const struct qmp_phy_cfg qmp_test_template={
	.lanes=4,.offsets=&qmp_test_state.offsets,.tbls=qmp_test_tbls,
	.serdes_4ln_tbl=qmp_test_4ln,.serdes_4ln_num=ARRAY_SIZE(qmp_test_4ln),
	.regs=qmp_test_regs,.pwrdn_ctrl=1,.phy_status=1,
};

static int qmp_test_build(unsigned lanes,bool port_b){
	qcom_qmp_pcie*qmp=&qmp_test_state.qmp;
	struct qmp_phy_cfg*cfg=&qmp_test_state.cfg;
	struct qmp_pcie_offsets*offs=&qmp_test_state.offsets;
	int r;
	memzero(&qmp_test_state,sizeof(qmp_test_state));
	if(!(qmp_test_state.mem=zalloc(QMP_TEST_SIZE)))return ENOMEM;
	*offs=(struct qmp_pcie_offsets){
		.serdes=0x0000,.pcs=0x1000,.tx=0x2000,.rx=0x3000,.tx2=0x4000,.rx2=0x5000,
		.pcs_misc=0x6000,.txz=0x7000,.rxz=0x8000,.ln_shrd=0x9000,
	};
	memcpy(cfg,&qmp_test_template,sizeof(*cfg));
	cfg->lanes=(int)lanes;
	qmp->cfg=cfg;
	if((r=qmp_test_region(offs->serdes,&qmp->serdes))||
	   (r=qmp_test_region(offs->pcs,&qmp->pcs))||
	   (r=qmp_test_region(offs->tx,&qmp->tx))||
	   (r=qmp_test_region(offs->rx,&qmp->rx))||
	   (r=qmp_test_region(offs->tx2,&qmp->tx2))||
	   (r=qmp_test_region(offs->rx2,&qmp->rx2))||
	   (r=qmp_test_region(offs->pcs_misc,&qmp->pcs_misc))||
	   (r=qmp_test_region(offs->txz,&qmp->txz))||
	   (r=qmp_test_region(offs->rxz,&qmp->rxz))||
	   (r=qmp_test_region(offs->ln_shrd,&qmp->ln_shrd)))return r;
	if(port_b){
		qmp->port_b=(qmp_pcie_region){.base=qmp_test_state.mem,.length=QMP_TEST_SIZE};
		cfg->lanes=4;
	}
	return 0;
}

static void qmp_test_free(void){
	qcom_qmp_pcie*qmp=&qmp_test_state.qmp;
	phy lane={.private=qmp};
	if(qmp->initialized)qmp_pcie_phy_ops.exit(&lane);
	if(qmp->vregs[0])regulator_put(qmp->vregs[0]);
	if(qmp_test_supply)regulator_unregister(qmp_test_supply);
	qmp_test_supply=NULL;
	free(qmp_test_state.mem);
	memzero(&qmp_test_state,sizeof(qmp_test_state));
}

static void qmp_lanes_widths(unsigned*passed,unsigned*failed){
	qcom_qmp_pcie*qmp=&qmp_test_state.qmp;
	static const unsigned valid[]={1,2,4,8};
	static const unsigned invalid[]={0,3,5,6,7,9,16};
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: lanes: %s",what);}}while(0)
	for(unsigned i=0;i<ARRAY_SIZE(valid);i++){
		if(qmp_test_build(valid[i],false)){check(false,"builds the lane fixture");qmp_test_free();return;}
		check(qmp_pcie_validate(qmp)==0,"accepts an upstream lane width");
		qmp_test_free();
	}
	for(unsigned i=0;i<ARRAY_SIZE(invalid);i++){
		if(qmp_test_build(invalid[i],false)){check(false,"builds the invalid lane fixture");qmp_test_free();return;}
		check(qmp_pcie_validate(qmp)==EINVAL,"rejects an unsupported lane width");
		qmp_test_free();
	}
	#undef check
}

static void qmp_lanes_regions(unsigned*passed,unsigned*failed){
	qcom_qmp_pcie*qmp=&qmp_test_state.qmp;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: regions: %s",what);}}while(0)
	if(qmp_test_build(8,false)){check(false,"builds the x8 fixture");qmp_test_free();return;}
	check(qmp_pcie_validate(qmp)==0,"accepts a complete x8 topology");
	qmp->txz.length=2;
	check(qmp_pcie_validate(qmp)==ERANGE,"rejects a short TX zero table region");
	qmp->txz.length=QMP_TEST_SIZE-0x7000;
	qmp->rxz.length=2;
	check(qmp_pcie_validate(qmp)==ERANGE,"rejects a short RX zero table region");
	qmp->rxz.length=QMP_TEST_SIZE-0x8000;
	qmp->ln_shrd.length=2;
	check(qmp_pcie_validate(qmp)==ERANGE,"rejects a short shared lane region");
	qmp->ln_shrd.length=QMP_TEST_SIZE-0x9000;
	check(qmp_pcie_validate(qmp)==0,"accepts the restored x8 topology");
	qmp_test_free();
	#undef check
}

static void qmp_lanes_writes(unsigned*passed,unsigned*failed){
	qcom_qmp_pcie*qmp=&qmp_test_state.qmp;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: writes: %s",what);}}while(0)
	if(qmp_test_build(8,false)){check(false,"builds the write fixture");qmp_test_free();return;}
	check(qmp_pcie_write_table(&qmp->tx,qmp_test_tx,
		ARRAY_SIZE(qmp_test_tx),1)==0,"writes the lane 1 tables");
	check(mmio_read32(qmp->tx.base+0x08)==0x22222222,"writes a lane 1 entry");
	check(mmio_read32(qmp->tx.base+0x0c)==0,"skips a lane 2 entry for lane 1");
	check(mmio_read32(qmp->tx.base+0x10)==0x44444444,"writes an all-lane entry for lane 1");
	check(qmp_pcie_write_table(&qmp->tx2,qmp_test_tx,
		ARRAY_SIZE(qmp_test_tx),2)==0,"writes the lane 2 tables");
	check(mmio_read32(qmp->tx2.base+0x08)==0,"skips a lane 1 entry for lane 2");
	check(mmio_read32(qmp->tx2.base+0x0c)==0x33333333,"writes a lane 2 entry");
	check(mmio_read32(qmp->tx2.base+0x10)==0x44444444,"writes an all-lane entry for lane 2");
	check(qmp_pcie_write_table(&qmp->rxz,qmp_test_rxz,
		ARRAY_SIZE(qmp_test_rxz),0xff)==0,"writes the RX zero override");
	check(mmio_read32(qmp->rxz.base+0x20)==0x88888888,"stores the x8 RX override");
	qmp->rxz.length=2;
	check(qmp_pcie_write_table(&qmp->rxz,qmp_test_rxz,
		ARRAY_SIZE(qmp_test_rxz),0xff)==ERANGE,"rejects a write outside the RX region");
	check(mmio_read32(qmp->rxz.base+0x20)==0x88888888,"does not clobber unrelated registers");
	qmp_test_free();
	#undef check
}

static void qmp_lanes_port_b(unsigned*passed,unsigned*failed){
	qcom_qmp_pcie*qmp=&qmp_test_state.qmp;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: port B: %s",what);}}while(0)
	if(qmp_test_build(4,true)){check(false,"builds the port B fixture");qmp_test_free();return;}
	check(qmp_pcie_validate(qmp)==0,"accepts a 4-lane port B topology");
	check(qmp_pcie_validate_port_b(qmp,&qmp_test_tbls)==0,"validates the second port tables");
	qmp->port_b.length=0x1000;
	check(qmp_pcie_validate_port_b(qmp,&qmp_test_tbls)==ERANGE,"rejects a short port B region");
	qmp_test_free();
	if(qmp_test_build(1,false)){check(false,"builds the single port fixture");qmp_test_free();return;}
	check(qmp_pcie_validate(qmp)==0,"accepts a single lane without port B");
	check(qmp_pcie_validate_port_b(qmp,&qmp_test_tbls)==0,"skips port B when it is absent");
	qmp_test_free();
	#undef check
}

static void qmp_lanes_selector(unsigned*passed,unsigned*failed){
	static qcom_qmp_pcie second;
	static const regmap_config config={
		.reg_bits=32,.val_bits=32,.reg_stride=4,.max_register=0xffc,
	};
	qcom_qmp_pcie*qmp=&qmp_test_state.qmp;
	regmap*map;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: selector: %s",what);}}while(0)
	if(qmp_test_build(4,false)){check(false,"builds the selector fixture");qmp_test_free();return;}
	qmp->dev=&qmp_test_state.dev;
	if(!(map=regmap_init_mmio(qmp->dev,qmp_test_state.tcsr,
		sizeof(qmp_test_state.tcsr),&config))){
		check(false,"creates the TCSR mapping");qmp_test_free();return;
	}
	qmp_test_tcsr_writes=0;
	qmp->tcsr_4ln_map=map;
	qmp->tcsr_4ln_addr=(uint64_t)(uintptr_t)qmp_test_state.tcsr+0x40;
	qmp->tcsr_4ln_offset=0x40;
	qmp->tcsr_4ln_bit=1;
	check(qmp_pcie_configure_4ln_io(qmp,2,qmp_test_tcsr_write)==0&&
		!qmp_test_tcsr_writes,"does not write an unchanged selector");
	check(qmp_pcie_configure_4ln_io(qmp,4,qmp_test_tcsr_write)==0&&
		qmp_test_tcsr_writes==1&&mmio_read32(qmp_test_state.tcsr+0x40)==2,
		"sets a four-lane selector");
	check(qmp_pcie_configure_4ln_io(qmp,4,qmp_test_tcsr_write)==0&&
		qmp_test_tcsr_writes==1,"skips a repeated four-lane request");
	check(qmp_pcie_configure_4ln_io(qmp,1,qmp_test_tcsr_write)==EINVAL&&
		qmp_test_tcsr_writes==1,"rejects a width unsupported by the selector");
	memzero(&second,sizeof(second));
	second.cfg=&qmp_test_state.cfg;
	second.tcsr_4ln_map=map;
	second.tcsr_4ln_addr=qmp->tcsr_4ln_addr;
	second.tcsr_4ln_offset=0x40;
	second.tcsr_4ln_bit=0;
	check(qmp_pcie_configure_4ln_io(&second,4,qmp_test_tcsr_write)==0&&
		mmio_read32(qmp_test_state.tcsr+0x40)==3,
		"sets a second controller selector bit");
	check(qmp_pcie_configure_4ln_io(qmp,2,qmp_test_tcsr_write)==0&&
		mmio_read32(qmp_test_state.tcsr+0x40)==1,
		"preserves the other controller selector bit");
	mmio_write32(qmp_test_state.tcsr+0x40,0);
	check(qmp_pcie_configure_4ln_io(qmp,4,NULL)==EPROBE_DEFER,
		"defers a selector update until SCM is ready");
	mmio_write32(qmp_test_state.tcsr+0x40,2);
	check(qmp_pcie_configure_4ln_io(qmp,4,NULL)==0,
		"accepts an already matching selector without SCM");
	qmp->tcsr_4ln_map=NULL;
	check(qmp_pcie_configure_4ln_io(qmp,4,NULL)==0,
		"ignores selector handling for a PHY without one");
	regmap_exit(map);
	qmp_test_free();
	#undef check
}

static int qmp_handoff_build(bool ready,bool tables){
	qcom_qmp_pcie*qmp=&qmp_test_state.qmp;
	int r=qmp_test_build(2,false);
	if(r)return r;
	qmp->dev=&qmp_test_state.dev;
	qmp_test_reset_asserts[0]=qmp_test_reset_asserts[1]=0;
	qmp_test_reset_deasserts[0]=qmp_test_reset_deasserts[1]=0;
	qmp_test_clock_enables=qmp_test_clock_disables=0;
	qmp_test_clock_fail=false;
	qmp_test_supply_on=qmp_test_order_error=false;
	qmp_test_supply_fail=qmp_test_reset_fail=false;
	qmp_test_ready=ready;
	regulator_config supply_config={.dev=qmp->dev};
	qmp_test_supply=regulator_register(&qmp_test_reg_desc,&supply_config);
	if(!qmp_test_supply)return errno?:ENOMEM;
	qmp->vregs[0]=regulator_get(NULL,qmp_test_reg_desc.name);
	if(!qmp->vregs[0])return errno?:ENOMEM;
	qmp->num_vregs=1;
	for(unsigned i=0;i<2;i++){
		qmp_test_reset_controllers[i]=(reset_controller){
			.ops=&qmp_test_reset_ops,.private=(void*)(uintptr_t)i,.registered=true,
		};
		qmp_test_reset_controls[i]=(reset_control){
			.controller=&qmp_test_reset_controllers[i],.id=0,
		};
	}
	qmp_test_clock_hw=(clk_hw){.name="qcom-qmp-pcie-test",.ops=&qmp_test_clk_ops};
	qmp_test_clock=(clk){.hw=&qmp_test_clock_hw};
	qmp->num_resets=1;
	qmp->resets[0]=&qmp_test_reset_controls[0];
	qmp->nocsr_reset=&qmp_test_reset_controls[1];
	qmp->clks[0]=&qmp_test_clock;
	if(!tables)qmp_test_state.cfg.tbls.serdes_num=0;
	return 0;
}

static void qmp_handoff_states(unsigned*passed,unsigned*failed){
	static phy lane;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: handoff: %s",what);}}while(0)
	if(qmp_handoff_build(true,false)){check(false,"builds the ready fixture");qmp_test_free();return;}
	lane=(phy){.private=&qmp_test_state.qmp};
	check(qmp_pcie_phy_ops.init(&lane)==0&&qmp_test_state.qmp.initialized,
		"accepts a ready PHY without an init sequence");
	check(!qmp_test_reset_asserts[0]&&qmp_test_reset_deasserts[0]==1&&
		!qmp_test_reset_asserts[1]&&!qmp_test_reset_deasserts[1]&&
		qmp_test_clock_enables==1&&!qmp_test_order_error,
		"checks warm PCS state only after supplies, reset and clocks are ready");
	qmp_test_free();
	if(qmp_handoff_build(true,false)){check(false,"builds the not-ready fixture");qmp_test_free();return;}
	mmio_write32(qmp_test_state.qmp.pcs.base+0x08,qmp_test_state.qmp.cfg->phy_status);
	lane=(phy){.private=&qmp_test_state.qmp};
	check(qmp_pcie_phy_ops.init(&lane)==0&&
		qmp_test_reset_asserts[1]==1&&!qmp_test_reset_deasserts[1]&&
		!qmp_test_reset_asserts[0]&&qmp_test_reset_deasserts[0]==1,
		"only resets a started PHY that is not ready");
	qmp_test_free();
	if(qmp_handoff_build(false,false)){check(false,"builds the cold fixture");qmp_test_free();return;}
	lane=(phy){.private=&qmp_test_state.qmp};
	check(qmp_pcie_phy_ops.init(&lane)==ENODATA&&
		!qmp_test_reset_asserts[0]&&qmp_test_clock_disables==1&&
		!qmp_test_supply_on&&!qmp_test_clock_hw.enable_count,
		"releases supplies and clocks for a cold PHY without tables");
	qmp_test_free();
	if(qmp_handoff_build(false,true)){check(false,"builds the cold-init fixture");qmp_test_free();return;}
	lane=(phy){.private=&qmp_test_state.qmp};
	check(qmp_pcie_phy_ops.init(&lane)==0&&
		qmp_test_reset_asserts[0]==1&&qmp_test_reset_deasserts[0]==2&&
		qmp_test_reset_asserts[1]==1&&!qmp_test_reset_deasserts[1]&&
		qmp_test_clock_enables==1&&!qmp_test_order_error,
		"cold-initializes a PHY after enabling its resources");
	qmp_test_free();
	if(qmp_handoff_build(true,true)){check(false,"builds the clock-failure fixture");qmp_test_free();return;}
	qmp_test_clock_fail=true;
	lane=(phy){.private=&qmp_test_state.qmp};
	check(qmp_pcie_phy_ops.init(&lane)==EIO&&
		!qmp_test_state.qmp.initialized&&!qmp_test_reset_asserts[0]&&
		!qmp_test_reset_asserts[1]&&!qmp_test_supply_on&&
		!qmp_test_clock_hw.prepare_count,"unwinds a clock failure before PCS access");
	qmp_test_free();
	if(qmp_handoff_build(true,true)){check(false,"builds the supply-failure fixture");qmp_test_free();return;}
	qmp_test_supply_fail=true;
	lane=(phy){.private=&qmp_test_state.qmp};
	check(qmp_pcie_phy_ops.init(&lane)==EIO&&!qmp_test_reset_deasserts[0]&&
		!qmp_test_clock_enables,"stops before reset and PCS on supply failure");
	qmp_test_free();
	if(qmp_handoff_build(true,true)){check(false,"builds the reset-failure fixture");qmp_test_free();return;}
	qmp_test_reset_fail=true;
	lane=(phy){.private=&qmp_test_state.qmp};
	check(qmp_pcie_phy_ops.init(&lane)==EIO&&!qmp_test_supply_on&&
		!qmp_test_clock_enables,"unwinds a reset failure before PCS access");
	qmp_test_free();
	#undef check
}

static void qmp_hawi_profile(unsigned*passed,unsigned*failed){
	qcom_qmp_pcie*qmp=&qmp_test_state.qmp;
	const struct qmp_phy_cfg*cfg=&hawi_qmp_gen3x2_pciephy_cfg;
	const struct qmp_pcie_offsets*offs=cfg->offsets;
	qmp_pcie_region parent;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: Hawi: %s",what);}}while(0)
	if(qmp_test_build(2,false)){check(false,"builds the Hawi fixture");qmp_test_free();return;}
	parent=(qmp_pcie_region){.base=qmp_test_state.mem,.length=0x2000};
	qmp->cfg=cfg;
	check(qmp_pcie_subregion(&parent,offs->serdes,&qmp->serdes)==0&&
		qmp_pcie_subregion(&parent,offs->pcs,&qmp->pcs)==0&&
		qmp_pcie_subregion(&parent,offs->pcs_misc,&qmp->pcs_misc)==0&&
		qmp_pcie_subregion(&parent,offs->tx,&qmp->tx)==0&&
		qmp_pcie_subregion(&parent,offs->rx,&qmp->rx)==0&&
		qmp_pcie_subregion(&parent,offs->tx2,&qmp->tx2)==0&&
		qmp_pcie_subregion(&parent,offs->rx2,&qmp->rx2)==0,
		"decodes all Gen3x2 regions in 0x2000");
	check(qmp_pcie_validate(qmp)==0,"validates all Gen3x2 tables");
	check(cfg->lanes==2&&offs->serdes==0&&offs->pcs==0x400&&
		offs->tx==0x1000&&offs->rx==0x1200&&offs->tx2==0x1800,
		"matches the upstream Gen3x2 layout");
	qmp_test_free();
	cfg=&hawi_qmp_gen4x1_pciephy_cfg;
	offs=cfg->offsets;
	if(qmp_test_build(1,false)){check(false,"builds the Gen4x1 fixture");qmp_test_free();return;}
	parent=(qmp_pcie_region){.base=qmp_test_state.mem,.length=0x2000};
	qmp->cfg=cfg;
	check(qmp_pcie_subregion(&parent,offs->serdes,&qmp->serdes)==0&&
		qmp_pcie_subregion(&parent,offs->pcs,&qmp->pcs)==0&&
		qmp_pcie_subregion(&parent,offs->pcs_misc,&qmp->pcs_misc)==0&&
		qmp_pcie_subregion(&parent,offs->tx,&qmp->tx)==0,
		"decodes the Gen4x1 regions in 0x2000");
	check(qmp_pcie_validate(qmp)==0,"validates all Gen4x1 tables");
	check(cfg->lanes==1&&offs->tx==0&&!offs->rx&&offs->serdes==0x1000&&
		offs->pcs==0x1400&&offs->pcs_misc==0x1800,
		"accepts TX and RX sharing the Gen4x1 register block");
	qmp_test_free();
	#undef check
}

static int qcom_qmp_pcie_selftest(void){
	unsigned passed=0,failed=0;
	qmp_lanes_widths(&passed,&failed);
	qmp_lanes_regions(&passed,&failed);
	qmp_lanes_writes(&passed,&failed);
	qmp_lanes_port_b(&passed,&failed);
	qmp_lanes_selector(&passed,&failed);
	qmp_handoff_states(&passed,&failed);
	qmp_hawi_profile(&passed,&failed);
	log_info("qcom-pcie-phy self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(qcom_qmp_pcie,"qcom-pcie-phy","Qualcomm QMP PCIe lane topology",qcom_qmp_pcie_selftest,SELFTEST_ALLOW_ENODEV);
