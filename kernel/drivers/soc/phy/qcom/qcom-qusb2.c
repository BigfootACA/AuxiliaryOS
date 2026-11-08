/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm QUSB2 PHY, adapted from Linux mainline. */

#define TAG "qcom-qusb2-phy"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<kernel/storage/eeprom.h>
#include<platform.h>

#include"qcom-qusb2.h"

#define CLK_REF_SEL                     BIT(7)
#define PHY_CLK_SCHEME_SEL              BIT(0)

#define QUSB2_MASK(_hi,_lo) \
	((uint32_t)BITMASK_SHIFT((_hi)-(_lo)+1,(_lo)))
#define IMP_RES_OFFSET_MASK             QUSB2_MASK(5,0)
#define BIAS_CTRL2_RES_OFFSET_MASK      QUSB2_MASK(5,0)
#define CHG_CTRL2_OFFSET_MASK           QUSB2_MASK(5,4)
#define HSTX_TRIM_MASK                  QUSB2_MASK(7,4)
#define PREEMPH_WIDTH_HALF_BIT          BIT(2)
#define PREEMPHASIS_EN_MASK             QUSB2_MASK(1,0)
#define HSDISC_TRIM_MASK                QUSB2_MASK(1,0)
#define QUSB2_V2_PREEMPHASIS_WIDTH_HALF_BIT 1

static const char*const qusb2_vreg_names[]={
	"vdd","vdda-pll","vdda-phy-dpdm",
};

static uint32_t qusb2_read(qcom_qusb2_phy*qphy,uint32_t offset){
	return mmio_read32(qphy->base+offset);
}

static void qusb2_write(qcom_qusb2_phy*qphy,uint32_t offset,uint32_t value){
	mmio_write32(qphy->base+offset,value);
	(void)mmio_read32(qphy->base+offset);
}

static void qusb2_update(
	qcom_qusb2_phy*qphy,uint32_t offset,
	uint32_t mask,uint32_t value
){
	qusb2_write(qphy,offset,(qusb2_read(qphy,offset)&~mask)|(value&mask));
}

static void qusb2_configure(qcom_qusb2_phy*qphy){
	const struct qusb2_phy_cfg*cfg=qphy->cfg;
	const struct qusb2_phy_init_tbl*table=qphy->downstream_tbl?:cfg->tbl;
	unsigned count=qphy->downstream_tbl?qphy->downstream_tbl_num:cfg->tbl_num;
	for(unsigned i=0;i<count;i++){
		const struct qusb2_phy_init_tbl*entry=&table[i];
		uint32_t offset=entry->in_layout?qphy->regs[entry->offset]:
			entry->offset;
		qusb2_write(qphy,offset,entry->val);
	}
}

static void qusb2_apply_overrides(qcom_qusb2_phy*qphy){
	qusb2_overrides*o=&qphy->overrides;
	if(o->imp_res_offset.present)
		qusb2_update(qphy,QUSB2PHY_IMP_CTRL1,IMP_RES_OFFSET_MASK,o->imp_res_offset.value);
	if(o->bias_ctrl.present)
		qusb2_update(qphy,QUSB2PHY_PLL_BIAS_CONTROL_2,BIAS_CTRL2_RES_OFFSET_MASK,o->bias_ctrl.value);
	if(o->charge_ctrl.present)
		qusb2_update(qphy,QUSB2PHY_CHG_CTRL2,CHG_CTRL2_OFFSET_MASK,(uint32_t)o->charge_ctrl.value<<4);
	if(o->hstx_trim.present)
		qusb2_update(qphy,qphy->regs[QUSB2PHY_PORT_TUNE1],HSTX_TRIM_MASK,(uint32_t)o->hstx_trim.value<<4);
	if(o->preemphasis.present)
		qusb2_update(qphy,qphy->regs[QUSB2PHY_PORT_TUNE1],PREEMPHASIS_EN_MASK,o->preemphasis.value);
	if(o->preemphasis_width.present)
		qusb2_update(
			qphy,qphy->regs[QUSB2PHY_PORT_TUNE1],
			PREEMPH_WIDTH_HALF_BIT,
			o->preemphasis_width.value==
			QUSB2_V2_PREEMPHASIS_WIDTH_HALF_BIT?
			PREEMPH_WIDTH_HALF_BIT:0
		);
	if(o->hsdisc_trim.present)
		qusb2_update(qphy,qphy->regs[QUSB2PHY_PORT_TUNE2],HSDISC_TRIM_MASK,o->hsdisc_trim.value);
}

static int qusb2_enable_regulators(qcom_qusb2_phy*qphy){
	int r;
	for(unsigned i=0;i<ARRAYLEN(qphy->vregs);i++){
		if((r=regulator_enable(qphy->vregs[i]))!=0){
			while(i)(void)regulator_disable(qphy->vregs[--i]);
			return r;
		}
	}
	return 0;
}

static void qusb2_disable_regulators(qcom_qusb2_phy*qphy){
	for(unsigned i=ARRAYLEN(qphy->vregs);i;i--)
		(void)regulator_disable(qphy->vregs[i-1]);
}

static int qusb2_enable_optional_clock(clk*clock){
	if(clock)return clk_prepare_enable(clock);
	return 0;
}

static void qusb2_disable_optional_clock(clk*clock){
	if(clock)clk_disable_unprepare(clock);
}

int qcom_qusb2_init(phy*lane){
	qcom_qusb2_phy*qphy=lane?lane->private:NULL;
	const struct qusb2_phy_cfg*cfg;
	uint32_t clk_scheme,value=0;
	int r;
	if(unlikely(!qphy||!(cfg=qphy->cfg)))return EINVAL;
	dev_verbose(qphy->dev,"QUSB2 init: regulators begin");
	if((r=qusb2_enable_regulators(qphy))!=0)return r;
	dev_verbose(qphy->dev,"QUSB2 init: regulators complete");
	dev_verbose(qphy->dev,"QUSB2 init: reference source clock begin");
	if((r=qusb2_enable_optional_clock(qphy->ref_clk_src))!=0)
		goto fail_regulators;
	qphy->ref_clk_src_enabled=qphy->ref_clk_src!=NULL;
	dev_verbose(qphy->dev,"QUSB2 init: reference source clock complete");
	if((r=qusb2_enable_optional_clock(qphy->iface_clk))!=0)
		goto fail_ref_src;
	dev_verbose(qphy->dev,"QUSB2 init: interface clock complete");
	if((r=clk_prepare_enable(qphy->cfg_ahb_clk))!=0)
		goto fail_iface;
	dev_verbose(qphy->dev,"QUSB2 init: configuration clock complete");
	if((r=reset_control_assert(qphy->reset))!=0)goto fail_ahb;
	usleep(125);
	if((r=reset_control_deassert(qphy->reset))!=0)goto fail_ahb;
	dev_verbose(qphy->dev,"QUSB2 init: reset complete");
	qusb2_update(qphy,qphy->regs[QUSB2PHY_PORT_POWERDOWN],cfg->disable_ctrl,cfg->disable_ctrl);
	if(cfg->has_pll_test)value=qusb2_read(qphy,QUSB2PHY_PLL_TEST);
	dev_verbose(qphy->dev,"QUSB2 init: register sequence begin");
	qusb2_configure(qphy);
	qusb2_apply_overrides(qphy);
	if((r=qusb2_apply_trim(qphy))!=0)goto fail_reset;
	qusb2_update(qphy,qphy->regs[QUSB2PHY_PORT_POWERDOWN],POWER_DOWN,0);
	dev_verbose(qphy->dev,"QUSB2 init: register sequence complete");
	usleep(155);
	qphy->has_se_clk_scheme=cfg->se_clk_scheme_default;
	if(qphy->tcsr){
		if((r=regmap_read(qphy->tcsr,cfg->clk_scheme_offset,&clk_scheme))!=0)goto fail_reset;
		if(!(clk_scheme&PHY_CLK_SCHEME_SEL))qphy->has_se_clk_scheme=false;
	}
	if((qphy->downstream||!qphy->has_se_clk_scheme)&&qphy->ref_clk){
		dev_verbose(qphy->dev,"QUSB2 init: reference clock begin");
		if((r=clk_prepare_enable(qphy->ref_clk))!=0)goto fail_reset;
		qphy->ref_clk_enabled=true;
		dev_verbose(qphy->dev,"QUSB2 init: reference clock complete");
	}
	if(cfg->has_pll_test){
		if(qphy->has_se_clk_scheme)value|=CLK_REF_SEL;
		else value&=~CLK_REF_SEL;
		qusb2_write(qphy,QUSB2PHY_PLL_TEST,value);
	}
	usleep(105);
	value=mmio_read8(qphy->base+qphy->regs[QUSB2PHY_PLL_STATUS]);
	dev_verbose(qphy->dev,"QUSB2 init: PLL status 0x%02x",value);
	if(!(value&cfg->mask_core_ready)){
		dev_err(qphy->dev,"QUSB2 PLL failed to lock (status 0x%02x)",value);
		r=EBUSY;
		goto fail_ref;
	}
	qphy->initialized=true;
	return 0;
fail_ref:
	if(qphy->ref_clk_enabled){
		clk_disable_unprepare(qphy->ref_clk);
		qphy->ref_clk_enabled=false;
	}
fail_reset:
	(void)reset_control_assert(qphy->reset);
fail_ahb:
	clk_disable_unprepare(qphy->cfg_ahb_clk);
fail_iface:
	qusb2_disable_optional_clock(qphy->iface_clk);
fail_ref_src:
	if(qphy->ref_clk_src_enabled){
		qusb2_disable_optional_clock(qphy->ref_clk_src);
		qphy->ref_clk_src_enabled=false;
	}
fail_regulators:
	qusb2_disable_regulators(qphy);
	return r;
}

void qcom_qusb2_exit(phy*lane){
	qcom_qusb2_phy*qphy=lane?lane->private:NULL;
	if(!qphy||!qphy->initialized)return;
	qusb2_update(qphy,qphy->regs[QUSB2PHY_PORT_POWERDOWN],
		qphy->cfg->disable_ctrl,qphy->cfg->disable_ctrl);
	if(qphy->ref_clk_enabled){
		clk_disable_unprepare(qphy->ref_clk);
		qphy->ref_clk_enabled=false;
	}
	(void)reset_control_assert(qphy->reset);
	clk_disable_unprepare(qphy->cfg_ahb_clk);
	qusb2_disable_optional_clock(qphy->iface_clk);
	if(qphy->ref_clk_src_enabled){
		qusb2_disable_optional_clock(qphy->ref_clk_src);
		qphy->ref_clk_src_enabled=false;
	}
	qusb2_disable_regulators(qphy);
	qphy->initialized=false;
}

static int qcom_qusb2_set_mode(phy*lane,phy_mode mode,unsigned submode){
	qcom_qusb2_phy*qphy=lane?lane->private:NULL;
	(void)submode;
	if(unlikely(!qphy))return EINVAL;
	if(mode<PHY_MODE_USB_HOST||mode>PHY_MODE_USB_OTG)return ENOTSUP;
	qphy->mode=mode;
	return 0;
}

static const phy_ops qcom_qusb2_ops={
	.init=qcom_qusb2_init,
	.exit=qcom_qusb2_exit,
	.set_mode=qcom_qusb2_set_mode,
};

int qusb2_validate_layout(qcom_qusb2_phy*qphy){
	const struct qusb2_phy_cfg*cfg=qphy->cfg;
	const struct qusb2_phy_init_tbl*table=qphy->downstream_tbl?:cfg->tbl;
	unsigned count=qphy->downstream_tbl?qphy->downstream_tbl_num:cfg->tbl_num;
	for(unsigned i=0;i<count;i++){
		uint32_t offset=table[i].in_layout?
			qphy->regs[table[i].offset]:table[i].offset;
		if(offset>qphy->length||qphy->length-offset<4)return ERANGE;
	}
	for(unsigned i=QUSB2PHY_PLL_STATUS;i<=QUSB2PHY_INTR_CTRL;i++){
		uint32_t offset=qphy->regs[i];
		if(!offset)continue;
		if(offset>qphy->length||qphy->length-offset<4)return ERANGE;
	}
	return 0;
}

int qusb2_read_downstream_layout(qcom_qusb2_phy*qphy){
	static const unsigned layout_map[]={
		QUSB2PHY_PORT_TUNE1,
		QUSB2PHY_PLL_STATUS,
		QUSB2PHY_PORT_POWERDOWN,
		QUSB2PHY_INTR_CTRL,
		QUSB2PHY_PLL_CORE_INPUT_OVERRIDE,
		QUSB2PHY_PORT_TEST1,
	};
	int count=of_count_u32(&qphy->dev->of,"qcom,qusb-phy-reg-offset");
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count<(int)ARRAYLEN(layout_map))return EINVAL;
	for(int i=0;i<count;i++){
		uint32_t offset;
		if(of_read_u32_index(&qphy->dev->of,"qcom,qusb-phy-reg-offset",i,&offset)<0)return EINVAL;
		if(offset>qphy->length||qphy->length-offset<4)return ERANGE;
		if(i<(int)ARRAYLEN(layout_map))qphy->regs[layout_map[i]]=offset;
	}
	qphy->downstream=true;
	return 0;
}

int qusb2_read_downstream_sequence(qcom_qusb2_phy*qphy){
	struct qusb2_phy_init_tbl*table;
	int cells=of_count_u32(&qphy->dev->of,"qcom,qusb-phy-init-seq");
	unsigned count;
	if(cells==-FDT_ERR_NOTFOUND)return 0;
	if(cells<=0||(cells&1))return EINVAL;
	count=(unsigned)cells/2U;
	if((size_t)count>SIZE_MAX/sizeof(*table))return EOVERFLOW;
	table=zalloc(count*sizeof(*table));
	if(unlikely(!table))return ENOMEM;
	for(unsigned i=0;i<count;i++){
		uint32_t offset,value;
		if(
			of_read_u32_index(&qphy->dev->of,"qcom,qusb-phy-init-seq",(int)(i*2U),&value)<0||
			of_read_u32_index(&qphy->dev->of,"qcom,qusb-phy-init-seq",(int)(i*2U+1U),&offset)<0
		){
			free(table);
			return EINVAL;
		}
		if(offset>qphy->length||qphy->length-offset<4){
			free(table);
			return ERANGE;
		}
		table[i].offset=offset;
		table[i].val=value;
	}
	qphy->downstream_tbl=table;
	qphy->downstream_tbl_num=count;
	qphy->downstream=true;
	return 0;
}

static void qusb2_read_override(
	qcom_qusb2_phy*qphy,const char*name,
	qusb2_override*override
){
	uint32_t value;
	if(of_read_u32(&qphy->dev->of,name,&value)<0)return;
	override->value=(uint8_t)value,override->present=true;
}

void qusb2_read_overrides(qcom_qusb2_phy*qphy){
	qusb2_overrides*o=&qphy->overrides;
	qusb2_read_override(qphy,"qcom,imp-res-offset-value",&o->imp_res_offset);
	qusb2_read_override(qphy,"qcom,bias-ctrl-value",&o->bias_ctrl);
	qusb2_read_override(qphy,"qcom,charge-ctrl-value",&o->charge_ctrl);
	qusb2_read_override(qphy,"qcom,hstx-trim-value",&o->hstx_trim);
	qusb2_read_override(qphy,"qcom,preemphasis-level",&o->preemphasis);
	qusb2_read_override(qphy,"qcom,preemphasis-width",&o->preemphasis_width);
	qusb2_read_override(qphy,"qcom,hsdisc-trim-value",&o->hsdisc_trim);
}

int qusb2_get_trim_cell(qcom_qusb2_phy*qphy){
	nvmem_cell*cell;
	size_t size;
	int r;
	if(unlikely(!qphy||!qphy->dev))return EINVAL;
	if(qphy->trim_cell){
		nvmem_cell_put(qphy->trim_cell);
		qphy->trim_cell=NULL;
	}
	errno=0;
	cell=nvmem_cell_get(qphy->dev,NULL);
	if(!cell){
		r=errno;
		if(r==ENOENT||r==ENODEV)return 0;
		return r?:EPROBE_DEFER;
	}
	size=nvmem_cell_size(cell);
	if(size!=1){
		nvmem_cell_put(cell);
		return EINVAL;
	}
	qphy->trim_cell=cell;
	return 0;
}

int qusb2_apply_trim(qcom_qusb2_phy*qphy){
	uint8_t*data,trim;
	size_t length;
	uint32_t reg;
	int r;
	if(unlikely(!qphy||!qphy->cfg))return EINVAL;
	if(!qphy->trim_cell)return 0;
	errno=0;
	data=nvmem_cell_read(qphy->trim_cell,&length);
	if(!data)return errno?:EIO;
	r=0;
	if(length!=1){
		r=EINVAL;
		goto out;
	}
	trim=data[0];
	if(trim){
		reg=qphy->cfg->update_tune1_with_efuse?
			QUSB2PHY_PORT_TUNE1:QUSB2PHY_PORT_TUNE2;
		qusb2_update(qphy,qphy->regs[reg],
			HSTX_TRIM_MASK,(uint32_t)trim<<4);
	}
out:
	free(data);
	return r;
}

static void qusb2_put_resources(qcom_qusb2_phy*qphy){
	for(unsigned i=0;i<ARRAYLEN(qphy->vregs);i++){
		regulator_put(qphy->vregs[i]);
		qphy->vregs[i]=NULL;
	}
	reset_control_put(qphy->reset),qphy->reset=NULL;
	clk_put(qphy->iface_clk),qphy->iface_clk=NULL;
	clk_put(qphy->ref_clk),qphy->ref_clk=NULL;
	clk_put(qphy->ref_clk_src),qphy->ref_clk_src=NULL;
	clk_put(qphy->cfg_ahb_clk),qphy->cfg_ahb_clk=NULL;
	free(qphy->downstream_tbl),qphy->downstream_tbl=NULL;
	qphy->downstream_tbl_num=0;
	nvmem_cell_put(qphy->trim_cell),qphy->trim_cell=NULL;
}

static clk*qusb2_get_clock_alias(device*dev,const char*name,const char*alias){
	clk*clock;
	errno=0;
	clock=clk_get(dev,name);
	if(clock||(errno!=ENOENT&&errno!=ENODEV))return clock;
	errno=0;
	return clk_get(dev,alias);
}

static clk*qusb2_get_optional_clock_alias(device*dev,const char*name,const char*alias){
	clk*clock;
	errno=0;
	clock=clk_get_optional(dev,name);
	if(clock||errno||!alias)return clock;
	errno=0;
	return clk_get_optional(dev,alias);
}

static regulator*qusb2_get_regulator_alias(device*dev,const char*name,const char*alias){
	regulator*supply;
	errno=0;
	supply=regulator_get(dev,name);
	if(supply||(errno!=ENOENT&&errno!=ENODEV))return supply;
	errno=0;
	return regulator_get(dev,alias);
}

static int qcom_qusb2_probe(device*dev){
	qcom_qusb2_phy*qphy;
	const struct qusb2_phy_cfg*cfg;
	int r;
	if(unlikely(!dev||!(qphy=dev->data)||!dev->of.match||
	   !(cfg=qphy->cfg=dev->of.match->data)||!dev->res))return EINVAL;
	if(unlikely(dev->res->length>SIZE_MAX))return EINVAL;
	qphy->dev=dev,qphy->base=(uint8_t*)(uintptr_t)dev->res->base;
	qphy->length=(size_t)dev->res->length;
	memcpy(qphy->regs,qphy->cfg->regs,sizeof(qphy->regs));
	if((r=qusb2_read_downstream_layout(qphy))!=0)goto fail;
	if((r=qusb2_read_downstream_sequence(qphy))!=0)goto fail;
	if(cfg->vendor_binding&&!qphy->downstream_tbl){
		r=EINVAL;
		goto fail;
	}
	if((r=qusb2_validate_layout(qphy))!=0)goto fail;
	qphy->cfg_ahb_clk=qusb2_get_clock_alias(dev,"cfg_ahb","cfg_ahb_clk");
	if(!qphy->cfg_ahb_clk){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	qphy->ref_clk=qusb2_get_optional_clock_alias(dev,"ref","ref_clk");
	if(!qphy->ref_clk&&errno){
		r=errno;
		goto fail;
	}
	qphy->ref_clk_src=clk_get_optional(dev,"ref_clk_src");
	if(!qphy->ref_clk_src&&errno){
		r=errno;
		goto fail;
	}
	if(!qphy->ref_clk&&!qphy->ref_clk_src){
		r=ENOENT;
		goto fail;
	}
	qphy->iface_clk=qusb2_get_optional_clock_alias(dev,"iface","iface_clk");
	if(!qphy->iface_clk&&errno){
		r=errno;
		goto fail;
	}
	qphy->reset=reset_control_get(dev,NULL);
	if(!qphy->reset&&(errno==ENOENT||errno==ENODEV)){
		errno=0;
		qphy->reset=reset_control_get(dev,"phy_reset");
	}
	if(!qphy->reset){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	for(unsigned i=0;i<ARRAYLEN(qphy->vregs);i++){
		static const char*const aliases[]={"vdd","vdda18","vdda33"};
		qphy->vregs[i]=qusb2_get_regulator_alias(dev,qusb2_vreg_names[i],aliases[i]);
		if(!qphy->vregs[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	qphy->tcsr=syscon_regmap_lookup_by_phandle(dev,"qcom,tcsr-syscon");
	if(!qphy->tcsr){
		if(errno!=ENOENT&&errno!=ENODEV){
			r=errno;
			goto fail;
		}
		errno=0;
	}
	qusb2_read_overrides(qphy);
	if((r=qusb2_get_trim_cell(qphy))!=0)goto fail;
	qphy->lane=(phy){.dev=dev,.ops=&qcom_qusb2_ops,.private=qphy};
	qphy->lanes[0]=&qphy->lane;
	qphy->provider=(phy_provider){
		.dev=dev,
		.phys=qphy->lanes,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&qphy->provider))!=0)goto fail;
	dev_info(dev,"Qualcomm QUSB2 PHY registered");
	return 0;
fail:
	qusb2_put_resources(qphy);
	return r;
}

static const of_match qcom_qusb2_of_match[]={
	{"qcom,ipq5424-qusb2-phy",&ipq6018_phy_cfg},
	{"qcom,ipq6018-qusb2-phy",&ipq6018_phy_cfg},
	{"qcom,ipq8074-qusb2-phy",&msm8996_phy_cfg},
	{"qcom,ipq9574-qusb2-phy",&ipq6018_phy_cfg},
	{"qcom,msm8953-qusb2-phy",&msm8996_phy_cfg},
	{"qcom,msm8996-qusb2-phy",&msm8996_phy_cfg},
	{"qcom,msm8998-qusb2-phy",&msm8998_phy_cfg},
	{"qcom,qcs615-qusb2-phy",&qcs615_phy_cfg},
	{"qcom,qcm2290-qusb2-phy",&sm6115_phy_cfg},
	{"qcom,sdm660-qusb2-phy",&sdm660_phy_cfg},
	{"qcom,sm4250-qusb2-phy",&sm6115_phy_cfg},
	{"qcom,sm6115-qusb2-phy",&sm6115_phy_cfg},
	{"qcom,sdm845-qusb2-phy",&qusb2_v2_phy_cfg},
	{"qcom,qusb2phy",&qusb2_vendor_phy_cfg},
	{"qcom,qusb2phy-v2",&qusb2_v2_phy_cfg},
	{"qcom,qusb2-v2-phy",&qusb2_v2_phy_cfg},
	{NULL,NULL},
};

static driver qcom_qusb2_driver={
	.id="qcom-qusb2-phy",
	.name="Qualcomm QUSB2 PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_qusb2_phy),
	.probe=qcom_qusb2_probe,
	.of=(of_match*)qcom_qusb2_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_qusb2_driver);
