/* SPDX-License-Identifier: GPL-2.0 */
#include"../../drivers/soc/phy/qcom/qcom-qmp-ufs/qcom-qmp-ufs.h"
#include"../../drivers/soc/phy/qcom/qcom-qmp-ufs/hardware-data.h"
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>

struct ufs_tbl_expect{
	unsigned offset;
	unsigned value;
};

struct ufs_reg_fixture{
	unsigned index;
	unsigned log[8];
	unsigned*count;
	bool enabled;
	int fail;
};

static int ufs_reg_enable(regulator_dev*rdev){
	struct ufs_reg_fixture*f=regulator_get_drvdata(rdev);
	f->log[(*f->count)++]=f->index;
	if(f->fail)return f->fail;
	f->enabled=true;
	return 0;
}

static int ufs_reg_disable(regulator_dev*rdev){
	struct ufs_reg_fixture*f=regulator_get_drvdata(rdev);
	f->log[(*f->count)++]=f->index;
	f->enabled=false;
	return 0;
}

static const regulator_ops ufs_reg_ops={
	.enable=ufs_reg_enable,
	.disable=ufs_reg_disable,
};

/*
 * Golden copies of the Hawi tables. Every entry, offset and value is replayed
 * so a transcription slip cannot hide behind a matching compatible string.
 */
static const struct ufs_tbl_expect hawi_serdes_expect[] = {
	{QSERDES_V8_COM_SYSCLK_EN_SEL,0xd9},
	{QSERDES_V8_COM_CMN_CONFIG_1,0x16},
	{QSERDES_V8_COM_HSCLK_SEL_1,0x11},
	{QSERDES_V8_COM_HSCLK_HS_SWITCH_SEL_1,0x00},
	{QSERDES_V8_COM_LOCK_CMP_EN,0x01},
	{QSERDES_V8_COM_LOCK_CMP_CFG,0x60},
	{QSERDES_V8_COM_PLL_IVCO,0x1f},
	{QSERDES_V8_COM_PLL_IVCO_MODE1,0x1f},
	{QSERDES_V8_COM_CMN_IETRIM,0x07},
	{QSERDES_V8_COM_CMN_IPTRIM,0x20},
	{QSERDES_V8_COM_VCO_TUNE_MAP,0x04},
	{QSERDES_V8_COM_VCO_TUNE_CTRL,0x40},
	{QSERDES_V8_COM_ADAPTIVE_ANALOG_CONFIG,0x06},
	{QSERDES_V8_COM_DEC_START_MODE0,0x41},
	{QSERDES_V8_COM_CP_CTRL_MODE0,0x06},
	{QSERDES_V8_COM_PLL_RCTRL_MODE0,0x18},
	{QSERDES_V8_COM_PLL_CCTRL_MODE0,0x14},
	{QSERDES_V8_COM_CP_CTRL_ADAPTIVE_MODE0,0x06},
	{QSERDES_V8_COM_PLL_RCCTRL_ADAPTIVE_MODE0,0x18},
	{QSERDES_V8_COM_PLL_CCTRL_ADAPTIVE_MODE0,0x14},
	{QSERDES_V8_COM_LOCK_CMP1_MODE0,0x7f},
	{QSERDES_V8_COM_LOCK_CMP2_MODE0,0x06},
	{QSERDES_V8_COM_BIN_VCOCAL_CMP_CODE1_MODE0,0x92},
	{QSERDES_V8_COM_BIN_VCOCAL_CMP_CODE2_MODE0,0x1e},
	{QSERDES_V8_COM_DEC_START_MODE1,0x4c},
	{QSERDES_V8_COM_CP_CTRL_MODE1,0x06},
	{QSERDES_V8_COM_PLL_RCTRL_MODE1,0x18},
	{QSERDES_V8_COM_PLL_CCTRL_MODE1,0x14},
	{QSERDES_V8_COM_CP_CTRL_ADAPTIVE_MODE1,0x06},
	{QSERDES_V8_COM_PLL_RCCTRL_ADAPTIVE_MODE1,0x18},
	{QSERDES_V8_COM_PLL_CCTRL_ADAPTIVE_MODE1,0x14},
	{QSERDES_V8_COM_LOCK_CMP1_MODE1,0x99},
	{QSERDES_V8_COM_LOCK_CMP2_MODE1,0x07},
	{QSERDES_V8_COM_BIN_VCOCAL_CMP_CODE1_MODE1,0xbe},
	{QSERDES_V8_COM_BIN_VCOCAL_CMP_CODE2_MODE1,0x23},
};

static const struct ufs_tbl_expect hawi_tx_expect[] = {
	{QSERDES_UFS_V8_TX_LANE_MODE_1,0x0c},
	{QSERDES_UFS_V8_TX_RES_CODE_LANE_OFFSET_TX,0x07},
	{QSERDES_UFS_V8_TX_RES_CODE_LANE_OFFSET_RX,0x17},
};

static const struct ufs_tbl_expect hawi_rx_expect[] = {
	{QSERDES_UFS_V8_RX_UCDR_FO_GAIN_RATE2,0x0c},
	{QSERDES_UFS_V8_RX_UCDR_FO_GAIN_RATE4,0x0c},
	{QSERDES_UFS_V8_RX_UCDR_SO_GAIN_RATE4,0x04},
	{QSERDES_UFS_V8_RX_EQ_OFFSET_ADAPTOR_CNTRL1,0x14},
	{QSERDES_UFS_V8_RX_UCDR_PI_CONTROLS,0x07},
	{QSERDES_UFS_V8_RX_OFFSET_ADAPTOR_CNTRL3,0x0e},
	{QSERDES_UFS_V8_RX_UCDR_FASTLOCK_COUNT_HIGH_RATE4,0x02},
	{QSERDES_UFS_V8_RX_UCDR_FASTLOCK_FO_GAIN_RATE4,0x1c},
	{QSERDES_UFS_V8_RX_UCDR_FASTLOCK_SO_GAIN_RATE4,0x06},
	{QSERDES_UFS_V8_RX_VGA_CAL_MAN_VAL,0x8e},
	{QSERDES_UFS_V8_RX_EQU_ADAPTOR_CNTRL4,0x0f},
	{QSERDES_UFS_V8_RX_MODE_RATE_0_1_B4,0xb8},
	{QSERDES_UFS_V8_RX_MODE_RATE4_SA_B7,0x66},
	{QSERDES_UFS_V8_RX_MODE_RATE4_SA_B9,0x1f},
	{QSERDES_UFS_V8_RX_MODE_RATE4_SB_B7,0x66},
	{QSERDES_UFS_V8_RX_MODE_RATE4_SB_B9,0x1f},
	{QSERDES_UFS_V8_RX_MODE_RATE5_SA_B7,0x66},
	{QSERDES_UFS_V8_RX_MODE_RATE5_SA_B9,0x1f},
	{QSERDES_UFS_V8_RX_MODE_RATE5_SB_B7,0x66},
	{QSERDES_UFS_V8_RX_MODE_RATE5_SB_B9,0x1f},
	{QSERDES_UFS_V8_RX_UCDR_SO_SATURATION,0x1f},
	{QSERDES_UFS_V8_RX_TERM_BW_CTRL0,0xfa},
	{QSERDES_UFS_V8_RX_DLL0_FTUNE_CTRL,0x30},
	{QSERDES_UFS_V8_RX_SIGDET_CAL_TRIM,0x77},
};

static const struct ufs_tbl_expect hawi_pcs_expect[] = {
	{QPHY_V7_PCS_UFS_TX_MID_TERM_CTRL1,0x43},
	{QPHY_V7_PCS_UFS_PCS_CTRL1,0x42},
	{QPHY_V7_PCS_UFS_TX_LARGE_AMP_DRV_LVL,0x0f},
	{QPHY_V7_PCS_UFS_RX_SIGDET_CTRL2,0x68},
	{QPHY_V7_PCS_UFS_MULTI_LANE_CTRL1,0x02},
};

static const struct ufs_tbl_expect hawi_g5_pcs_expect[] = {
	{QPHY_V7_PCS_UFS_PLL_CNTL,0x3b},
	{QPHY_V7_PCS_UFS_TX_HSGEAR_CAPABILITY,0x05},
	{QPHY_V7_PCS_UFS_RX_HSGEAR_CAPABILITY,0x05},
};

static bool ufs_tbl_matches(const struct qmp_phy_init_tbl*tbl,int num,
			    const struct ufs_tbl_expect*expect,unsigned count){
	if(!tbl||num<0||(unsigned)num!=count)return false;
	for(unsigned i=0;i<count;i++){
		if(tbl[i].offset!=expect[i].offset||tbl[i].val!=expect[i].value)
			return false;
		if(tbl[i].lane_mask!=0xffU)return false;
	}
	return true;
}

/*
 * The register values a configuration leaves behind for one gear and rate,
 * written in the order qmp_ufs_write_configuration() writes them.
 */
#define UFS_IMAGE_MAX 256U
enum{UFS_BLOCK_SERDES,UFS_BLOCK_TX,UFS_BLOCK_RX,UFS_BLOCK_PCS};

struct ufs_image_reg{
	uint8_t block;
	uint8_t lane;
	unsigned offset;
	unsigned val;
};

struct ufs_image{
	struct ufs_image_reg regs[UFS_IMAGE_MAX];
	unsigned count;
	bool overflow;
};

static void ufs_image_put(struct ufs_image*image,uint8_t block,uint8_t lane,unsigned offset,unsigned val){
	for(unsigned i=0;i<image->count;i++){
		struct ufs_image_reg*reg=&image->regs[i];
		if(reg->block==block&&reg->lane==lane&&reg->offset==offset){
			reg->val=val;
			return;
		}
	}
	if(image->count>=UFS_IMAGE_MAX){
		image->overflow=true;
		return;
	}
	image->regs[image->count++]=(struct ufs_image_reg){block,lane,offset,val};
}

static void ufs_image_table(struct ufs_image*image,uint8_t block,uint8_t lane,
			    const struct qmp_phy_init_tbl*tbl,int num,uint8_t mask){
	for(int i=0;tbl&&i<num;i++)
		if(tbl[i].lane_mask&mask)ufs_image_put(image,block,lane,tbl[i].offset,tbl[i].val);
}

static void ufs_image_set(struct ufs_image*image,const struct qmp_phy_cfg*cfg,
			  const struct qmp_phy_cfg_tbls*tbls){
	ufs_image_table(image,UFS_BLOCK_SERDES,0,tbls->serdes,tbls->serdes_num,0xff);
	ufs_image_table(image,UFS_BLOCK_TX,1,tbls->tx,tbls->tx_num,1);
	ufs_image_table(image,UFS_BLOCK_RX,1,tbls->rx,tbls->rx_num,1);
	ufs_image_table(image,UFS_BLOCK_PCS,0,tbls->pcs,tbls->pcs_num,0xff);
	if(cfg->lanes>=2){
		ufs_image_table(image,UFS_BLOCK_TX,2,tbls->tx,tbls->tx_num,2);
		ufs_image_table(image,UFS_BLOCK_RX,2,tbls->rx,tbls->rx_num,2);
	}
}

static void ufs_image_build(struct ufs_image*image,const struct qmp_phy_cfg*cfg,
			    uint32_t gear,bool rate_b){
	int selected=-1;
	uint32_t floor=cfg->max_supported_gear;
	memset(image,0,sizeof(*image));
	ufs_image_set(image,cfg,&cfg->tbls);
	for(int i=NUM_OVERLAY-1;i>=0;i--){
		uint32_t max=cfg->tbls_hs_overlay[i].max_gear;
		if(!max)continue;
		if(gear==max){
			selected=i;
			break;
		}
		if(max<floor)selected=i,floor=max;
	}
	if(selected>=0)ufs_image_set(image,cfg,&cfg->tbls_hs_overlay[selected]);
	if(rate_b)ufs_image_set(image,cfg,&cfg->tbls_hs_b);
}

static bool ufs_image_equal(const struct ufs_image*a,const struct ufs_image*b){
	if(a->overflow||b->overflow||a->count!=b->count)return false;
	for(unsigned i=0;i<a->count;i++){
		bool found=false;
		for(unsigned j=0;j<b->count&&!found;j++)
			found=a->regs[i].block==b->regs[j].block&&a->regs[i].lane==b->regs[j].lane&&
				a->regs[i].offset==b->regs[j].offset&&a->regs[i].val==b->regs[j].val;
		if(!found)return false;
	}
	return true;
}

static bool ufs_image_value(const struct ufs_image*image,uint8_t block,uint8_t lane,
			    unsigned offset,unsigned val){
	for(unsigned i=0;i<image->count;i++)
		if(image->regs[i].block==block&&image->regs[i].lane==lane&&image->regs[i].offset==offset)
			return image->regs[i].val==val;
	return false;
}

/*
 * Every value the downstream qcom,ufs-phy-qmp-v4-niobe tables write that the
 * SM8650 tables do not. gear 0 applies to every gear; rate 'A' only to rate A.
 */
static const struct{
	uint8_t block;
	unsigned offset;
	unsigned val;
	uint32_t gear;
	char rate;
}eliza_niobe_delta[]={
	{UFS_BLOCK_RX,QSERDES_UFS_V6_RX_VGA_CAL_MAN_VAL,0x8e,0,0},
	{UFS_BLOCK_RX,QSERDES_UFS_V6_RX_MODE_RATE4_B0,0x1b,0,0},
	{UFS_BLOCK_RX,QSERDES_UFS_V6_RX_MODE_RATE4_B1,0x1b,0,0},
	{UFS_BLOCK_RX,QSERDES_UFS_V6_RX_MODE_RATE4_B4,0x5d,0,0},
	{UFS_BLOCK_PCS,QPHY_V6_PCS_UFS_RX_SIGDET_CTRL2,0x67,0,0},
	{UFS_BLOCK_PCS,QPHY_V6_PCS_UFS_PCS_CTRL1,0xc0,0,'A'},
	{UFS_BLOCK_PCS,QPHY_V6_PCS_UFS_RX_HS_G5_SYNC_LENGTH_CAPABILITY,0x4d,UFS_HS_G4,0},
	{UFS_BLOCK_PCS,QPHY_V6_PCS_UFS_RX_HSG5_SYNC_WAIT_TIME,0x9e,UFS_HS_G4,0},
};

/* The SM8650 image for this gear and rate with the niobe values applied. */
static void ufs_image_niobe(struct ufs_image*image,const struct qmp_phy_cfg*sm8650,
			    uint32_t gear,bool rate_b){
	ufs_image_build(image,sm8650,gear,rate_b);
	for(unsigned i=0;i<ARRAY_SIZE(eliza_niobe_delta);i++){
		if(eliza_niobe_delta[i].gear&&eliza_niobe_delta[i].gear!=gear)continue;
		if(eliza_niobe_delta[i].rate=='A'&&rate_b)continue;
		if(eliza_niobe_delta[i].block==UFS_BLOCK_RX){
			for(uint8_t lane=1;lane<=(uint8_t)sm8650->lanes;lane++)
				ufs_image_put(image,UFS_BLOCK_RX,lane,eliza_niobe_delta[i].offset,eliza_niobe_delta[i].val);
		}else ufs_image_put(image,eliza_niobe_delta[i].block,0,eliza_niobe_delta[i].offset,eliza_niobe_delta[i].val);
	}
}

struct ufs_clock_fixture{
	fdt tree;
	clk_hw hws[QMP_UFS_MAX_CLOCKS];
	clk_hw*hw_list[QMP_UFS_MAX_CLOCKS];
	clk_hw*slots[QMP_UFS_MAX_CLOCKS];
	clk_provider provider;
	device provider_dev;
	device consumer;
	unsigned registered;
	int provider_node;
	int consumer_node;
};

static uint64_t ufs_clock_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	return parent_rate;
}

static const clk_ops ufs_clock_ops={
	.recalc_rate=ufs_clock_rate,
};

static const char*const ufs_sdm845_clock_names[]={
	"ref_clk_src","ref_clk","ref_aux_clk",
};

static const char*const ufs_sm8550_clock_names[]={
	"ref_clk_src","ref_aux_clk","qref_clk",
	"rx_sym0_mux_clk","rx_sym1_mux_clk","tx_sym0_mux_clk",
	"rx_sym0_phy_clk","rx_sym1_phy_clk","tx_sym0_phy_clk",
};

static const char*const ufs_sm8650_clock_names[]={
	"ref","ref_aux","qref",
};

static void ufs_clock_fixture_release(struct ufs_clock_fixture*f){
	if(f->provider.registered)clk_provider_unregister(&f->provider);
	if(f->registered)clk_hw_bulk_unregister(f->hw_list,f->registered);
	free(f->tree);
	memset(f,0,sizeof(*f));
}

static int ufs_clock_fixture_init(
	struct ufs_clock_fixture*f,
	const char*const*clock_names,unsigned name_count,unsigned clocks
){
	fdt32_t spec[QMP_UFS_MAX_CLOCKS*2];
	char names[512]={0};
	size_t used=0;
	if(!clocks||clocks>name_count||name_count>QMP_UFS_MAX_CLOCKS)return EINVAL;
	memset(f,0,sizeof(*f));
	if(!(f->tree=malloc(4096)))return ENOMEM;
	if(fdt_create_empty_tree(f->tree,4096))return EINVAL;
	if((f->provider_node=fdt_add_subnode(f->tree,0,"ufs-clock-provider"))<0)return EINVAL;
	if((f->consumer_node=fdt_add_subnode(f->tree,0,"ufs-phy"))<0)return EINVAL;
	if(fdt_setprop_u32(f->tree,f->provider_node,"#clock-cells",1))return EINVAL;
	if(fdt_setprop_u32(f->tree,f->provider_node,"phandle",1))return EINVAL;
	for(unsigned i=0;i<clocks;i++){
		size_t length=strlen(clock_names[i]);
		spec[i*2]=cpu_to_fdt32(1);
		spec[i*2+1]=cpu_to_fdt32(i);
		if(used+length+1>sizeof(names))return EINVAL;
		memcpy(names+used,clock_names[i],length);
		used+=length+1;
	}
	for(unsigned i=clocks;i<name_count;i++){
		size_t length=strlen(clock_names[i]);
		if(used+length+1>sizeof(names))return EINVAL;
		memcpy(names+used,clock_names[i],length);
		used+=length+1;
	}
	if(fdt_setprop(
		f->tree,f->consumer_node,"clocks",spec,(int)clocks*2*(int)sizeof(fdt32_t)
	))return EINVAL;
	if(fdt_setprop(f->tree,f->consumer_node,"clock-names",names,(int)used))return EINVAL;
	for(unsigned i=0;i<clocks;i++){
		f->hws[i]=(clk_hw){.name=clock_names[i],.ops=&ufs_clock_ops};
		f->hw_list[i]=&f->hws[i];
		f->slots[i]=&f->hws[i];
		if(clk_hw_register(&f->hws[i]))return EINVAL;
		f->registered++;
	}
	strlcpy(f->provider_dev.id,"ufs-clock-fixture",sizeof(f->provider_dev.id));
	f->provider_dev.status=DEVICE_STARTED;
	f->provider_dev.of=(of_node){.fdt=&f->tree,.node=f->provider_node};
	f->provider=(clk_provider){
		.dev=&f->provider_dev,.of_fdt=f->tree,.of_node=f->provider_node,
		.of_node_valid=true,.clocks=f->slots,.num_clocks=clocks,.clock_cells=1,
	};
	if(clk_provider_register(&f->provider))return EINVAL;
	f->consumer.status=DEVICE_STARTED;
	f->consumer.of=(of_node){.fdt=&f->tree,.node=f->consumer_node};
	return 0;
}

static int ufs_clock_case(
	const char*const*clock_names,unsigned name_count,
	unsigned clocks,int expect_error
){
	static struct ufs_clock_fixture fixture;
	struct qmp_phy_cfg cfg={0};
	qcom_qmp_ufs qmp={
		.cfg=&cfg,
	};
	int r;
	if((r=ufs_clock_fixture_init(&fixture,clock_names,name_count,clocks))!=0)return r;
	qmp.dev=&fixture.consumer;
	r=qmp_ufs_get_resources(&qmp);
	if(r!=expect_error){
		qmp_ufs_put_resources(&qmp);
		ufs_clock_fixture_release(&fixture);
		return EIO;
	}
	if(!r&&qmp.num_clks!=clocks){
		qmp_ufs_put_resources(&qmp);
		ufs_clock_fixture_release(&fixture);
		return EIO;
	}
	qmp_ufs_put_resources(&qmp);
	ufs_clock_fixture_release(&fixture);
	return 0;
}

static int qcom_qmp_ufs_selftest(void){
	static bool ran;
	static int result;
	static uint32_t registers[0x4000/sizeof(uint32_t)];
	struct qmp_phy_cfg cfg={
		.rx_linecfg_disable=QPHY_V3_PCS_UFS_LINECFG_DISABLE,
		.has_rx_linecfg=true,
	};
	qcom_qmp_ufs qmp={
		.cfg=&cfg,
		.pcs={.base=(uint8_t*)registers,.length=sizeof(registers)},
	};
	phy lane = {.ops = &qmp_ufs_phy_ops, .private = &qmp, .mode = PHY_MODE_UFS_HS_B};
	device owner = {.status = DEVICE_STARTED};
	phy *lanes[] = {&lane};
	phy_provider provider = {.dev = &owner, .phys = lanes, .count = 1};
	phy_configure_opts_ufs config={.set_rx_linecfg=true};
	const driver*driver;
	of_match*base_match=NULL,*pineapple_match=NULL;
	const struct qmp_phy_cfg*phy_cfg=NULL;
	static const char*const supplies[]={
		"qmp-ufs-test-vdda-phy","qmp-ufs-test-vdda-pll",
		"qmp-ufs-test-vdd-phy-gdsc","qmp-ufs-test-vdda-qref",
		"qmp-ufs-test-vdda-refgen",
	};
	static regulator_desc descs[QMP_UFS_MAX_VREGS];
	static regulator_config configs[QMP_UFS_MAX_VREGS];
	static regulator_dev*rdevs[QMP_UFS_MAX_VREGS];
	static device reg_dev;
	static struct ufs_reg_fixture fixtures[QMP_UFS_MAX_VREGS];
	static qcom_qmp_ufs reg_qmp;
	unsigned passed=0,failed=0;
	unsigned log_count=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	if(ran)return result;
	ran=true;
	driver=driver_find_by_compatible("qcom,sm8650-qmp-ufs-phy",sizeof("qcom,sm8650-qmp-ufs-phy")-1,&base_match);
	check(driver&&driver_find_by_compatible(
		"qcom,ufs-phy-qmp-v4-pineapple",sizeof("qcom,ufs-phy-qmp-v4-pineapple")-1,
		&pineapple_match
	)==driver&&base_match&&pineapple_match&&base_match->data==pineapple_match->data,
		"bind the downstream UFS PHY alias to the SM8650 configuration");
	{
		of_match*eliza_match=NULL,*niobe_match=NULL;
		const struct qmp_phy_cfg*sm8650=base_match?base_match->data:NULL,*eliza;
		check(driver&&driver_find_by_compatible(
			"qcom,eliza-qmp-ufs-phy",sizeof("qcom,eliza-qmp-ufs-phy")-1,&eliza_match)==driver&&
		      driver_find_by_compatible(
			"qcom,ufs-phy-qmp-v4-niobe",sizeof("qcom,ufs-phy-qmp-v4-niobe")-1,&niobe_match)==driver&&
		      eliza_match&&niobe_match&&eliza_match->data==niobe_match->data,
		      "bind the mainline and downstream Eliza UFS PHY to one configuration");
		eliza=eliza_match?eliza_match->data:NULL;
		check(eliza&&sm8650&&eliza!=sm8650&&qmp_ufs_cfg_supported(eliza)&&
		      eliza->lanes==sm8650->lanes&&eliza->offsets==sm8650->offsets&&
		      eliza->regs==sm8650->regs&&eliza->max_supported_gear==sm8650->max_supported_gear&&
		      eliza->vreg_list==sm8650->vreg_list&&eliza->num_vregs==sm8650->num_vregs&&
		      eliza->tbls.serdes==sm8650->tbls.serdes&&eliza->tbls.tx==sm8650->tbls.tx&&
		      eliza->tbls_hs_overlay[0].pcs==sm8650->tbls_hs_overlay[0].pcs&&
		      eliza->tbls_hs_overlay[1].pcs==sm8650->tbls_hs_overlay[1].pcs,
		      "keep the SM8650 layout, rails and gear tables for the Eliza UFS PHY");
		if(eliza&&sm8650){
			static struct ufs_image actual,expected;
			static const uint32_t gears[]={UFS_HS_G4,UFS_HS_G5};
			bool same=true,rate_b_ctrl=true;
			for(unsigned g=0;g<ARRAY_SIZE(gears);g++)
				for(unsigned b=0;b<2;b++){
					ufs_image_build(&actual,eliza,gears[g],b);
					ufs_image_niobe(&expected,sm8650,gears[g],b);
					if(!ufs_image_equal(&actual,&expected))same=false;
					if(b&&!ufs_image_value(&actual,UFS_BLOCK_PCS,0,QPHY_V6_PCS_UFS_PCS_CTRL1,0xc1))
						rate_b_ctrl=false;
				}
			check(same,"leave exactly the downstream niobe values on top of SM8650 at G4 and G5, rate A and B");
			check(rate_b_ctrl,"return PCS_CTRL1 to 0xc1 for rate B");
		}else check(false,"leave exactly the downstream niobe values on top of SM8650 at G4 and G5, rate A and B");
	}
	{
		of_match *hawi_match=NULL,*maili_match=NULL;
		const struct qmp_phy_cfg *hawi, *maili;
		check(driver&&driver_find_by_compatible(
			"qcom,hawi-qmp-ufs-phy",sizeof("qcom,hawi-qmp-ufs-phy")-1,
			&hawi_match)==driver,
			"register the Hawi QMP UFS PHY compatible");
		check(driver&&driver_find_by_compatible(
			"qcom,maili-qmp-ufs-phy",sizeof("qcom,maili-qmp-ufs-phy")-1,
			&maili_match)==driver,
			"publish the Maili QMP UFS PHY compatible");
		hawi=hawi_match?hawi_match->data:NULL;
		maili = maili_match ? maili_match->data : NULL;
		check(hawi && maili && maili != hawi && maili->unsupported &&
		      !qmp_ufs_cfg_supported(maili),
		      "Maili is rejected instead of reusing the Hawi tables");
		check(hawi && qmp_ufs_cfg_supported(hawi),
		      "Hawi keeps a complete PHY configuration");
		check(hawi&&hawi->lanes==2&&hawi->max_supported_gear==UFS_HS_G5&&
		      hawi->offsets&&hawi->offsets->pcs==qmp_ufs_offsets_v7.pcs,
		      "Hawi drives two lanes up to HS-G5 on the v7 layout");
		check(hawi&&hawi->offsets->tx==0x2000&&
		      hawi->offsets->rx==0x2000&&
		      hawi->offsets->tx2==0x3000&&
		      hawi->offsets->rx2==0x3000,
		      "Hawi shares the TX/RX and lane 2 register blocks");
		check(hawi&&hawi->num_vregs==2&&
		      hawi->vreg_list[0].init_load_uA==324000&&
		      hawi->vreg_list[1].init_load_uA==27000,
		      "program the Hawi analog rail loads");
		check(hawi&&ufs_tbl_matches(hawi->tbls.serdes,hawi->tbls.serdes_num,
			hawi_serdes_expect,ARRAY_SIZE(hawi_serdes_expect))&&
		      ufs_tbl_matches(hawi->tbls.tx,hawi->tbls.tx_num,
			hawi_tx_expect,ARRAY_SIZE(hawi_tx_expect))&&
		      ufs_tbl_matches(hawi->tbls.rx,hawi->tbls.rx_num,
			hawi_rx_expect,ARRAY_SIZE(hawi_rx_expect))&&
		      ufs_tbl_matches(hawi->tbls.pcs,hawi->tbls.pcs_num,
			hawi_pcs_expect,ARRAY_SIZE(hawi_pcs_expect)),
		      "replay every Hawi SERDES, TX, RX and PCS entry");
		check(hawi&&hawi->tbls_hs_overlay[0].max_gear==UFS_HS_G5&&
		      ufs_tbl_matches(hawi->tbls_hs_overlay[0].pcs,
			hawi->tbls_hs_overlay[0].pcs_num,
			hawi_g5_pcs_expect,ARRAY_SIZE(hawi_g5_pcs_expect)),
		      "apply the HS-G5 overlay exactly as posted");
		check(hawi&&!hawi->tbls_hs_overlay[1].max_gear,
		      "Hawi has no guessed G4 overlay table");
		check(hawi&&hawi->regs&&
		      hawi->regs[QPHY_START_CTRL]==
		      ufsphy_v7_regs_layout[QPHY_START_CTRL]&&
		      hawi->regs[QPHY_PCS_READY_STATUS]==
		      ufsphy_v7_regs_layout[QPHY_PCS_READY_STATUS]&&
		      hawi->regs[QPHY_SW_RESET]==ufsphy_v7_regs_layout[QPHY_SW_RESET],
		      "Hawi uses the v7 PCS register layout");
		qmp_ufs_block short_window={.base=(uint8_t*)registers,
					    .length=0x2000};
		qmp_ufs_block full_window={.base=(uint8_t*)registers,
					   .length=0x4000};
		check(!qmp_ufs_range_valid(&short_window,0x2000),
		      "a 0x2000 PCS window cannot hold the shared TX block");
		check(qmp_ufs_range_valid(&full_window,0x2000),
		      "a 0x4000 PCS window reaches the shared TX/RX block");
	}
	phy_cfg=base_match?base_match->data:NULL;
	check(phy_cfg&&phy_cfg->num_vregs==2&&
		strcmp(phy_cfg->vreg_list[0].supply,"vdda-phy")==0&&
		strcmp(phy_cfg->vreg_list[1].supply,"vdda-pll")==0,
		"keep the two mainline UFS PHY analog supplies");
	check(qmp_ufs_clock_optional("ref_aux_clk")&&qmp_ufs_clock_optional("qref_clk")&&
		!qmp_ufs_clock_optional("ref_clk")&&!qmp_ufs_clock_optional("ref_clk_src")&&
		!qmp_ufs_clock_optional("ref")&&!qmp_ufs_clock_optional("ref_aux"),
		"treat only optional downstream reference clocks as optional");
	check(ufs_clock_case(
		ufs_sdm845_clock_names,ARRAY_SIZE(ufs_sdm845_clock_names),3,0
	)==0,"bind all three downstream UFS PHY clocks");
	check(ufs_clock_case(ufs_sdm845_clock_names,2,2,0)==0,
		"accept a node that omits the optional ref_aux_clk");
	check(ufs_clock_case(
		ufs_sm8550_clock_names,ARRAY_SIZE(ufs_sm8550_clock_names),
		ARRAY_SIZE(ufs_sm8550_clock_names),0
	)==0,"bind all nine downstream UFS PHY clocks");
	check(ufs_clock_case(
		ufs_sm8650_clock_names,ARRAY_SIZE(ufs_sm8650_clock_names),
		ARRAY_SIZE(ufs_sm8650_clock_names),0
	)==0,"bind the upstream UFS PHY clock list");
	check(ufs_clock_case(ufs_sdm845_clock_names,2,1,ENOENT)==0,
		"report a missing required downstream clock");
	for(unsigned i=0;i<ARRAY_SIZE(supplies);i++){
		fixtures[i].index=i;
		fixtures[i].count=&log_count;
		descs[i]=(regulator_desc){.name=supplies[i],.ops=&ufs_reg_ops};
		configs[i]=(regulator_config){.dev=&reg_dev,.driver_data=&fixtures[i]};
		rdevs[i]=regulator_register(&descs[i],&configs[i]);
		reg_qmp.vregs[i]=rdevs[i]?regulator_get(NULL,supplies[i]):NULL;
	}
	check(rdevs[0]&&rdevs[1]&&rdevs[2]&&rdevs[3]&&rdevs[4]&&
		reg_qmp.vregs[0]&&reg_qmp.vregs[1]&&reg_qmp.vregs[2]&&reg_qmp.vregs[3]&&reg_qmp.vregs[4],
		"register the UFS PHY domain, refgen, QREF and analog supplies");
	fixtures[0].fail=EIO;
	check(qmp_ufs_enable_regulators(&reg_qmp)==EIO&&
		log_count==7&&fixtures[2].log[0]==2&&fixtures[4].log[1]==4&&fixtures[3].log[2]==3&&
		fixtures[0].log[3]==0&&fixtures[3].log[4]==3&&fixtures[4].log[5]==4&&fixtures[2].log[6]==2&&
		!fixtures[0].enabled&&!fixtures[1].enabled&&!fixtures[2].enabled&&
		!fixtures[3].enabled&&!fixtures[4].enabled,
		"enable domain, refgen then QREF and unwind them when an analog rail fails");
	fixtures[0].fail=0;
	log_count=0;
	check(qmp_ufs_enable_regulators(&reg_qmp)==0,"enable all UFS PHY supplies");
	check(log_count==5&&fixtures[2].log[0]==2&&fixtures[4].log[1]==4&&fixtures[3].log[2]==3&&
		fixtures[0].log[3]==0&&fixtures[1].log[4]==1&&
		fixtures[0].enabled&&fixtures[1].enabled&&fixtures[2].enabled&&
		fixtures[3].enabled&&fixtures[4].enabled,
		"enable the UFS PHY domain, refgen and QREF before the analog rails");
	log_count=0;
	qmp_ufs_disable_regulators(&reg_qmp);
	check(log_count==5&&fixtures[1].log[0]==1&&fixtures[0].log[1]==0&&
		fixtures[3].log[2]==3&&fixtures[4].log[3]==4&&fixtures[2].log[4]==2&&
		!fixtures[0].enabled&&!fixtures[1].enabled&&!fixtures[2].enabled&&
		!fixtures[3].enabled&&!fixtures[4].enabled,
		"disable the UFS PHY rails in reverse order");
	for(unsigned i=0;i<ARRAY_SIZE(supplies);i++){
		if(reg_qmp.vregs[i])regulator_put(reg_qmp.vregs[i]);
		if(rdevs[i])regulator_unregister(rdevs[i]);
	}
	result = phy_provider_register(&provider);
	if (result)
		return result;
	registers[QPHY_V3_PCS_UFS_LINECFG_DISABLE/sizeof(uint32_t)]=UINT32_MAX;
	config.rx_linecfg_enabled=true;
	check(phy_configure(&lane,&config)==0,"enable QMP v3 UFS RX LineCfg");
	check(!(registers[QPHY_V3_PCS_UFS_LINECFG_DISABLE/sizeof(uint32_t)]&QMP_UFS_RX_LINECFG_DISABLE),"clear QMP v3 RX LineCfg disable bit");
	config.rx_linecfg_enabled=false;
	check(phy_configure(&lane,&config)==0,"disable QMP v3 UFS RX LineCfg");
	check(registers[QPHY_V3_PCS_UFS_LINECFG_DISABLE/sizeof(uint32_t)]&QMP_UFS_RX_LINECFG_DISABLE,"set QMP v3 RX LineCfg disable bit");
	cfg.has_rx_linecfg=false;
	check(phy_configure(&lane,&config)==ENOTSUP,"reject RX LineCfg control on an unsupported PHY");
	check(phy_provider_unregister(&provider) == 0, "unregister QMP UFS test PHY");
	result=failed?EIO:0;
	log_info("=== Qualcomm QMP UFS self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return result;
}

REGISTER_DRIVER_SELFTEST(qcom_qmp_ufs,"qcom-qmp-ufs","Qualcomm QMP UFS self test",qcom_qmp_ufs_selftest,SELFTEST_DEFAULT);
