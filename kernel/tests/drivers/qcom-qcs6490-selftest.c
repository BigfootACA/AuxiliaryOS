/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<string.h>

typedef struct qcs6490_match_test{
	const char*compatible;
	const char*driver;
	bool data;
}qcs6490_match_test;

static const qcs6490_match_test qcs6490_boot_matches[]={
	{"qcom,gcc-sc7280","qcom-gcc",true},
	{"qcom,sc7280-pinctrl","qcom-msm-pinctrl",true},
	{"qcom,sc7280-rpmh-clk","qcom-rpmh-clock",true},
	{"qcom,sc7280-rpmhpd","qcom-rpmhpd",true},
	{"qcom,pm7325-rpmh-regulators","qcom-rpmh-regulator",true},
	{"qcom,pm8350c-rpmh-regulators","qcom-rpmh-regulator",true},
	{"qcom,sc7280-clk-virt","qnoc-sc7280",true},
	{"qcom,sc7280-smmu-500","arm-smmu",true},
	{"qcom,sc7280-qmp-ufs-phy","qcom-qmp-ufs-phy",true},
	{"qcom,sc7280-sdhci","sdhci-msm",true},
	{"qcom,sc7280-qmp-usb3-dp-phy","qcom-qmp-combo-phy",true},
	{"simple-framebuffer","simplefb",false},
};

typedef struct qcs6490_binding_test{
	const char*compatible;
	const char*fallback;
	const char*driver;
	int size;
}qcs6490_binding_test;

static const char qcs6490_usb_compatible[]=
	"qcom,sc7280-usb-hs-phy\0qcom,usb-snps-hs-7nm-phy";
static const char qcs6490_ufs_compatible[]=
	"qcom,sc7280-ufshc\0qcom,ufshc";

static const qcs6490_binding_test qcs6490_bindings[]={
	{
		qcs6490_usb_compatible,"qcom,usb-snps-hs-7nm-phy",
		"qcom-snps-femto-v2",sizeof(qcs6490_usb_compatible)
	},
	{
		qcs6490_ufs_compatible,"qcom,ufshc",
		"ufs-qcom",sizeof(qcs6490_ufs_compatible)
	},
};

typedef struct qcs6490_binding_fixture{
	uint64_t storage[256];
	fdt tree;
	int node;
}qcs6490_binding_fixture;

static int qcs6490_binding_fixture_init(
	qcs6490_binding_fixture*f,const char*compatible,int size
){
	int root,r;
	f->tree=f->storage;
	if((r=fdt_create_empty_tree(f->storage,sizeof(f->storage)))<0)return r;
	if((root=of_path_offset(f->tree,"/"))<0)return root;
	if((f->node=fdt_add_subnode(f->tree,root,"device"))<0)return f->node;
	return fdt_setprop(f->tree,f->node,"compatible",compatible,size);
}

typedef struct qcs6490_usb_fixture{
	uint64_t storage[256];
	fdt tree;
	int usb;
	int core;
}qcs6490_usb_fixture;

static int qcs6490_usb_fixture_init(qcs6490_usb_fixture*f,bool nested){
	static const char flat_compatible[]="qcom,sc7280-dwc3\0qcom,snps-dwc3";
	static const char nested_compatible[]="qcom,sc7280-dwc3\0qcom,dwc3";
	fdt32_t wrapper_reg[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0x0a6f8800),
		cpu_to_fdt32(0),cpu_to_fdt32(0x400),
	};
	fdt32_t core_reg[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0x0a600000),
		cpu_to_fdt32(0),cpu_to_fdt32(0x0e000),
	};
	fdt32_t flat_reg[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0x0a600000),
		cpu_to_fdt32(0),cpu_to_fdt32(0x0fc100),
	};
	int root,soc,r;
	f->tree=f->storage;
	if((r=fdt_create_empty_tree(f->storage,sizeof(f->storage)))<0)return r;
	if((root=of_path_offset(f->tree,"/"))<0)return root;
	if(
		(r=fdt_setprop_u32(f->tree,root,"#address-cells",2))<0||
		(r=fdt_setprop_u32(f->tree,root,"#size-cells",2))<0||
		(r=soc=fdt_add_subnode(f->tree,root,"soc@0"))<0||
		(r=fdt_setprop_u32(f->tree,soc,"#address-cells",2))<0||
		(r=fdt_setprop_u32(f->tree,soc,"#size-cells",2))<0||
		(r=fdt_setprop(f->tree,soc,"ranges",NULL,0))<0
	)return r;
	if(!nested){
		if((f->usb=fdt_add_subnode(f->tree,soc,"usb@a600000"))<0)return f->usb;
		if(
			(r=fdt_setprop(f->tree,f->usb,"compatible",flat_compatible,sizeof(flat_compatible)))<0||
			(r=fdt_setprop(f->tree,f->usb,"reg",flat_reg,sizeof(flat_reg)))<0||
			(r=fdt_setprop_string(f->tree,f->usb,"dr_mode","host"))<0||
			(r=fdt_add_subnode(f->tree,f->usb,"ports"))<0
		)return r;
		return 0;
	}
	if((f->usb=fdt_add_subnode(f->tree,soc,"usb@a6f8800"))<0)return f->usb;
	if(
		(r=fdt_setprop(f->tree,f->usb,"compatible",nested_compatible,sizeof(nested_compatible)))<0||
		(r=fdt_setprop(f->tree,f->usb,"reg",wrapper_reg,sizeof(wrapper_reg)))<0||
		(r=fdt_setprop_u32(f->tree,f->usb,"#address-cells",2))<0||
		(r=fdt_setprop_u32(f->tree,f->usb,"#size-cells",2))<0||
		(r=fdt_setprop(f->tree,f->usb,"ranges",NULL,0))<0||
		(r=f->core=fdt_add_subnode(f->tree,f->usb,"usb@a600000"))<0||
		(r=fdt_setprop_string(f->tree,f->core,"compatible","snps,dwc3"))<0||
		(r=fdt_setprop(f->tree,f->core,"reg",core_reg,sizeof(core_reg)))<0||
		(r=fdt_setprop_string(f->tree,f->core,"dr_mode","host"))<0
	)return r;
	return 0;
}

static int qcs6490_binding_selftest(unsigned*passed,unsigned*failed){
	qcs6490_binding_fixture fixture;
	#define check(c,w) do{ \
		if(c){ \
			(*passed)++; \
			log_debug("pass: %s",w); \
		}else{ \
			(*failed)++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	for(unsigned i=0;i<ARRAY_SIZE(qcs6490_bindings);i++){
		const qcs6490_binding_test*t=&qcs6490_bindings[i];
		of_match*match=NULL,*fallback_match=NULL;
		const driver*driver,*fallback_driver;
		int r;
		if((r=qcs6490_binding_fixture_init(
			&fixture,t->compatible,t->size
		))<0){
			log_error("binding fixture failed: %s",fdt_strerror(r));
			return r;
		}
		driver=driver_find_by_node(fixture.tree,fixture.node,&match);
		fallback_driver=driver_find_by_compatible(
			t->fallback,(int)strlen(t->fallback),&fallback_match
		);
		check(
			driver&&driver->id[0]&&!strcmp(driver->id,t->driver),
			t->fallback
		);
		check(
			match&&match->compatible&&
			!strcmp(match->compatible,t->fallback),
			t->fallback
		);
		check(
			driver==fallback_driver&&match&&match->data&&
			fallback_match&&match->data==fallback_match->data,
			t->fallback
		);
	}
	#undef check
	return 0;
}

static int qcs6490_usb_match_selftest(unsigned*passed,unsigned*failed){
	qcs6490_usb_fixture fixture;
	of_match*match;
	const driver*driver;
	uint64_t base,size;
	char*mode;
	int r;
	#define check(c,w) do{ \
		if(c){ \
			(*passed)++; \
			log_debug("pass: %s",w); \
		}else{ \
			(*failed)++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	if((r=qcs6490_usb_fixture_init(&fixture,false))<0){
		log_error("flat USB fixture failed: %s",fdt_strerror(r));
		return r;
	}
	match=NULL;
	driver=driver_find_by_node(fixture.tree,fixture.usb,&match);
	check(driver&&!strcmp(driver->id,"dwc3-host"),"flat DWC3 selects the controller");
	check(
		match&&!strcmp(match->compatible,"qcom,snps-dwc3"),
		"flat DWC3 uses the controller compatible"
	);
	check(
		fdt_get_reg(fixture.tree,fixture.usb,0,&base,&size)&&base==0x0a600000&&size==0x0fc100,
		"flat DWC3 exposes the controller register range"
	);
	mode=(char*)fdt_getprop(fixture.tree,fixture.usb,"dr_mode",NULL);
	check(mode&&!strcmp(mode,"host"),"flat DWC3 exposes host role");
	if((r=qcs6490_usb_fixture_init(&fixture,true))<0){
		log_error("nested USB fixture failed: %s",fdt_strerror(r));
		return r;
	}
	match=NULL;
	driver=driver_find_by_node(fixture.tree,fixture.usb,&match);
	check(driver&&!strcmp(driver->id,"qcom-dwc3"),"nested DWC3 selects the wrapper");
	check(match&&!strcmp(match->compatible,"qcom,dwc3"),"nested DWC3 uses the wrapper compatible");
	check(
		fdt_get_reg(fixture.tree,fixture.usb,0,&base,&size)&&base==0x0a6f8800&&size==0x400,
		"nested DWC3 exposes the wrapper register range"
	);
	match=NULL;
	driver=driver_find_by_node(fixture.tree,fixture.core,&match);
	check(driver&&!strcmp(driver->id,"dwc3-host"),"nested DWC3 selects the child controller");
	check(
		match&&!strcmp(match->compatible,"snps,dwc3"),
		"nested DWC3 uses the child controller compatible"
	);
	check(
		fdt_get_reg(fixture.tree,fixture.core,0,&base,&size)&&base==0x0a600000&&size==0xe000,
		"nested DWC3 exposes the child controller register range"
	);
	mode=(char*)fdt_getprop(fixture.tree,fixture.core,"dr_mode",NULL);
	check(mode&&!strcmp(mode,"host"),"nested DWC3 exposes host role");
	#undef check
	return 0;
}

static int qcom_qcs6490_selftest(void){
	unsigned passed=0,failed=0;
	int r;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	for(unsigned i=0;i<ARRAY_SIZE(qcs6490_boot_matches);i++){
		const qcs6490_match_test*t=&qcs6490_boot_matches[i];
		of_match*match=NULL;
		const driver*driver=driver_find_by_compatible(t->compatible,(int)strlen(t->compatible),&match);
		check(driver&&driver->id[0]&&strcmp(driver->id,t->driver)==0,t->compatible);
		check(match&&(!t->data||match->data),t->compatible);
	}
	r=qcs6490_binding_selftest(&passed,&failed);
	if(r&&!failed)failed++;
	r=qcs6490_usb_match_selftest(&passed,&failed);
	if(r&&!failed)failed++;
	#undef check
	log_info("=== Qualcomm QCS6490 boot match self test: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_qcs6490,"qcom-qcs6490","Qualcomm QCS6490 boot match self test",qcom_qcs6490_selftest,SELFTEST_DEFAULT);
