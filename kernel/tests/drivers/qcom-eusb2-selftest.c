/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/soc/phy/qcom/qcom-snps-eusb2.h"
#include<errno.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>

struct eusb_reg_fixture{
	unsigned index;
	unsigned log[8];
	unsigned*count;
	bool enabled;
	int voltage;
	int fail_enable;
};

static int eusb_reg_enable(regulator_dev*rdev){
	struct eusb_reg_fixture*f=regulator_get_drvdata(rdev);
	f->log[(*f->count)++]=f->index;
	if(f->fail_enable)return f->fail_enable;
	f->enabled=true;
	return 0;
}

static int eusb_reg_disable(regulator_dev*rdev){
	struct eusb_reg_fixture*f=regulator_get_drvdata(rdev);
	f->log[(*f->count)++]=f->index;
	f->enabled=false;
	return 0;
}

static int eusb_reg_get_voltage(regulator_dev*rdev){
	struct eusb_reg_fixture*f=regulator_get_drvdata(rdev);
	return f->voltage;
}

static int eusb_reg_set_voltage(regulator_dev*rdev,unsigned selector){
	struct eusb_reg_fixture*f=regulator_get_drvdata(rdev);
	f->voltage=(int)selector;
	return 0;
}

static const regulator_ops eusb_reg_ops={
	.enable=eusb_reg_enable,
	.disable=eusb_reg_disable,
	.get_voltage_sel=eusb_reg_get_voltage,
	.set_voltage_sel=eusb_reg_set_voltage,
};

static int qcom_eusb2_selftest(void){
	uint32_t registers[0x140/sizeof(uint32_t)]={0};
	uint32_t eud=0;
	regulator_desc descs[2]={0};
	regulator_config configs[2]={0};
	regulator_dev*rdevs[2]={0};
	device reg_dev={0};
	regulator*regs[2]={0};
	struct eusb_reg_fixture fixtures[2]={0};
	const qcom_snps_eusb2_variant*v1=NULL,*legacy=NULL;
	device_mem eud_mem={.base=(uint64_t)(uintptr_t)&eud,.length=sizeof(eud)};
	clk_fixed_rate ref_fixed;
	clk_hw*ref_hw;
	clk ref={0};
	qcom_snps_eusb2 phy={0},short_phy={0};
	const driver*driver;
	of_match*v1_match=NULL,*legacy_match=NULL;
	unsigned log_count=0,passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	driver=driver_find_by_compatible("qcom,sm8650-snps-eusb2-phy",sizeof("qcom,sm8650-snps-eusb2-phy")-1,&v1_match);
	check(driver&&driver_find_by_compatible(
		"qcom,usb-snps-eusb2-phy",sizeof("qcom,usb-snps-eusb2-phy")-1,&legacy_match
	)==driver&&v1_match&&legacy_match&&v1_match->data!=legacy_match->data,
		"bind the legacy eUSB2 compatible separately");
	v1=v1_match?v1_match->data:NULL;
	legacy=legacy_match?legacy_match->data:NULL;
	check(v1&&legacy&&!v1->legacy&&legacy->legacy,"describe the legacy eUSB2 variant");
	for(unsigned i=0;i<2;i++){
		fixtures[i].index=i;
		fixtures[i].count=&log_count;
		descs[i]=(regulator_desc){
			.name=i?"qcom-eusb2-test-vdda12":"qcom-eusb2-test-vdd",
			.ops=&eusb_reg_ops,.n_voltages=2,.min_uV=1800000,.uV_step=100000,
		};
		configs[i]=(regulator_config){.dev=&reg_dev,.driver_data=&fixtures[i]};
		rdevs[i]=regulator_register(&descs[i],&configs[i]);
		regs[i]=rdevs[i]?regulator_get(NULL,descs[i].name):NULL;
	}
	check(rdevs[0]&&rdevs[1]&&regs[0]&&regs[1],"register both eUSB2 supplies");
	phy=(qcom_snps_eusb2){
		.data=legacy,.base=(uint8_t*)registers,.length=sizeof(registers),
		.vregs={regs[0],regs[1]},.eud_detect=&eud_mem,
		.voltage_min=1800000,.voltage_max=1900000,
	};
	check(qcom_snps_eusb2_power(&phy,true)==0,"power the legacy eUSB2 rails");
	check(log_count==2&&fixtures[0].log[0]==0&&fixtures[1].log[1]==1,
		"enable both legacy eUSB2 rails in order");
	check((eud&BIT(0))&&phy.enabled_vregs==3,
		"set EUD_DETECT after powering the legacy eUSB2 rails");
	phy.initialized=true;
	check(qcom_snps_eusb2_cleanup(&phy)==0,"clean up the initialized eUSB2 PHY");
	check(log_count==4&&fixtures[1].log[2]==1&&fixtures[0].log[3]==0&&
		!phy.enabled_vregs&&!phy.initialized,
		"disable both legacy eUSB2 rails in reverse order");
	check(!(eud&BIT(0)),"clear EUD_DETECT before unwinding the eUSB2 supplies");
	fixtures[0].enabled=fixtures[1].enabled=false;
	fixtures[1].fail_enable=EIO;
	log_count=0;
	check(qcom_snps_eusb2_power(&phy,true)==EIO&&log_count==3&&
		fixtures[0].log[0]==0&&fixtures[1].log[1]==1&&fixtures[0].log[2]==0&&
		!fixtures[0].enabled&&!fixtures[1].enabled&&!phy.enabled_vregs,
		"unwind the first eUSB2 rail when the second fails");
	fixtures[1].fail_enable=0;
	for(unsigned i=0;i<ARRAY_SIZE(registers);i++)registers[i]=0;
	ref_hw=clk_fixed_rate_init(&ref_fixed,"qcom-eusb2-test-ref",19200000);
	ref.hw=ref_hw;
	phy=(qcom_snps_eusb2){
		.data=legacy,.base=(uint8_t*)registers,.length=sizeof(registers),.ref_clk=&ref,
	};
	check(qcom_snps_eusb2_hw_init(&phy)==0&&
		(registers[0x058/sizeof(uint32_t)]&(0x7fU<<1))==(1U<<1),
		"select the legacy eUSB2 PLL CPBIAS setting");
	for(unsigned i=0;i<ARRAY_SIZE(registers);i++)registers[i]=0;
	phy.data=v1;
	check(qcom_snps_eusb2_hw_init(&phy)==0&&
		!(registers[0x058/sizeof(uint32_t)]&(0x7fU<<1)),
		"keep the mainline eUSB2 PLL CPBIAS setting");
	short_phy=(qcom_snps_eusb2){
		.data=legacy,.base=(uint8_t*)registers,.length=0x60,.ref_clk=&ref,
	};
	check(qcom_snps_eusb2_hw_init(&short_phy)==EFAULT,
		"reject an eUSB2 register window shorter than the layout");
	for(unsigned i=0;i<2;i++){
		if(regs[i])regulator_put(regs[i]);
		if(rdevs[i])regulator_unregister(rdevs[i]);
	}
	log_info("=== Qualcomm eUSB2 PHY self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_eusb2,"qcom-eusb2","Qualcomm eUSB2 PHY self test",qcom_eusb2_selftest,SELFTEST_DEFAULT);
