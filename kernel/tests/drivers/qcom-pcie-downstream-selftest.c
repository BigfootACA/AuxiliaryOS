// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/pci/qcom-dw/qcom-dw-pcie.h"
#undef TAG
#define TAG "qcom-pcie-downstream-test"
#include<kernel/tests/selftest.h>

static uint8_t downstream_parf[0x3000];
static uint8_t downstream_phy[0x400];
static fdt downstream_fdt;
static qcom_pcie downstream_pcie;
static qcom_pcie_cfg downstream_cfg;
static device downstream_dev;

static int downstream_set_u32(fdt tree,const char*name,uint32_t value){
	fdt32_t property=cpu_to_fdt32(value);
	return fdt_setprop(tree,0,name,&property,sizeof(property));
}

static int downstream_set_cells(fdt tree,const char*name,const uint32_t*values,unsigned count){
	fdt32_t*property;
	int r;
	if(!(property=malloc(count*sizeof(fdt32_t))))return ENOMEM;
	for(unsigned i=0;i<count;i++)property[i]=cpu_to_fdt32(values[i]);
	r=fdt_setprop(tree,0,name,property,(int)(count*sizeof(fdt32_t)));
	free(property);
	return r;
}

static fdt downstream_tree(void){
	uint32_t cells[]={0x80,0x1234,0};
	fdt tree=malloc(4096);
	if(!tree)return NULL;
	if(fdt_create_empty_tree(tree,4096)||
	   downstream_set_cells(tree,"qcom,phy-sequence",cells,ARRAY_SIZE(cells))||
	   downstream_set_u32(tree,"qcom,phy-status-offset",0x100)){
		free(tree);
		return NULL;
	}
	return tree;
}

static qcom_pcie* downstream_setup(fdt tree){
	memzero(&downstream_pcie,sizeof(downstream_pcie));
	memzero(&downstream_dev,sizeof(downstream_dev));
	downstream_cfg=(qcom_pcie_cfg){.ip=QCOM_PCIE_1_9_0,.downstream_binding=true};
	downstream_fdt=tree;
	downstream_dev.of=(of_node){.fdt=&downstream_fdt,.node=0};
	strlcpy(downstream_dev.id,"qcom-pcie-downstream-test",sizeof(downstream_dev.id));
	downstream_pcie.dev=&downstream_dev;
	downstream_pcie.cfg=&downstream_cfg;
	downstream_pcie.parf=downstream_parf;
	downstream_pcie.parf_size=sizeof(downstream_parf);
	downstream_pcie.phy=downstream_phy;
	downstream_pcie.phy_size=sizeof(downstream_phy);
	return &downstream_pcie;
}

static void downstream_parse_cases(unsigned*passed,unsigned*failed){
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: downstream: %s",what);}}while(0)
	fdt tree=downstream_tree();
	qcom_pcie*pcie;
	if(!tree){check(false,"builds the PHY sequence fixture");return;}
	pcie=downstream_setup(tree);
	check(qcom_pcie_parse_downstream_resources(pcie)==0&&pcie->phy_sequence_count==1,
		"accepts an aligned PHY sequence inside the PHY window");
	check(pcie->downstream_slv_size==DOWNSTREAM_SLV_ADDR_SPACE_SZ,
		"defaults the downstream slave address window");
	check(pcie->perst_delay_us==1000&&pcie->phy_status_bit==6,
		"defaults the PERST delay and PHY status bit");
	free(tree);

	tree=downstream_tree();
	if(!tree)check(false,"rebuilds the offset fixture");
	else{
		pcie=downstream_setup(tree);
		downstream_set_u32(tree,"qcom,phy-status-offset",0x3fe);
		check(qcom_pcie_parse_downstream_resources(pcie)==EFAULT,
			"rejects a PHY status word past the PHY window");
		downstream_set_u32(tree,"qcom,phy-status-offset",0x100);
		downstream_set_u32(tree,"qcom,phy-status-bit",32);
		check(qcom_pcie_parse_downstream_resources(pcie)==ERANGE,
			"rejects a PHY status bit above 31");
		free(tree);
	}

	tree=downstream_tree();
	if(!tree)check(false,"rebuilds the option fixture");
	else{
		pcie=downstream_setup(tree);
		downstream_set_u32(tree,"qcom,perst-delay-us-min",1000001);
		check(qcom_pcie_parse_downstream_resources(pcie)==ERANGE,
			"rejects a PERST delay above one second");
		downstream_set_u32(tree,"qcom,perst-delay-us-min",1000);
		downstream_set_u32(tree,"qcom,slv-addr-space-size",0);
		check(qcom_pcie_parse_downstream_resources(pcie)==EINVAL,
			"rejects an empty downstream address window");
		downstream_set_u32(tree,"qcom,slv-addr-space-size",0x10000000);
		downstream_set_u32(tree,"qcom,ep-latency",1001);
		check(qcom_pcie_parse_downstream_resources(pcie)==EINVAL,
			"rejects an endpoint latency above one second");
		downstream_set_u32(tree,"qcom,ep-latency",1000);
		check(qcom_pcie_parse_downstream_resources(pcie)==0&&pcie->endpoint_latency_ms==1000,
			"accepts the endpoint latency bound");
		free(tree);
	}
	#undef check
}

static void downstream_sequence_cases(unsigned*passed,unsigned*failed){
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: downstream: %s",what);}}while(0)
	static const struct{
		const char*what;
		uint32_t offset;
		uint32_t delay;
	} cases[]={
		{"rejects a PHY sequence write past the PHY window",0x400,0},
		{"rejects an unaligned PHY sequence offset",0x82,0},
		{"rejects a PHY sequence delay above one second",0x80,1000001},
	};
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		uint32_t cells[]={cases[i].offset,0x1234,cases[i].delay};
		fdt tree=downstream_tree();
		qcom_pcie*pcie;
		if(!tree){check(false,"rebuilds the PHY sequence fixture");continue;}
		downstream_set_cells(tree,"qcom,phy-sequence",cells,ARRAY_SIZE(cells));
		pcie=downstream_setup(tree);
		check(qcom_pcie_parse_downstream_resources(pcie)==(i==2U?ERANGE:EFAULT),cases[i].what);
		check(!pcie->phy_sequence_count,"leaves no sequence behind a rejected tuple");
		free(tree);
	}
	{
		uint32_t cells[]={0x80,0x1234,0,0x84};
		fdt tree=downstream_tree();
		qcom_pcie*pcie;
		if(!tree)check(false,"rebuilds the partial tuple fixture");
		else{
			downstream_set_cells(tree,"qcom,phy-sequence",cells,ARRAY_SIZE(cells));
			pcie=downstream_setup(tree);
			check(qcom_pcie_parse_downstream_resources(pcie)==EINVAL,
				"rejects a partial PHY sequence tuple");
			free(tree);
		}
	}
	#undef check
}

static void downstream_clock_cases(unsigned*passed,unsigned*failed){
	uint32_t rates[]={
		cpu_to_fdt32(100),cpu_to_fdt32(200),cpu_to_fdt32(300),cpu_to_fdt32(400),
		cpu_to_fdt32(500),cpu_to_fdt32(600),cpu_to_fdt32(700),cpu_to_fdt32(800),
		cpu_to_fdt32(900),cpu_to_fdt32(1000),cpu_to_fdt32(1100),cpu_to_fdt32(1200),
		cpu_to_fdt32(1300),cpu_to_fdt32(1400),
	};
	qcom_pcie*pcie=downstream_setup(NULL);
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: downstream: %s",what);}}while(0)
	pcie->pipe_clock_index=UINT_MAX;
	check(qcom_pcie_parse_downstream_clock(pcie,"gcc_pcie_0_pipe_clk",2,rates,ARRAY_SIZE(rates))==0&&
		pcie->pipe_clock_index==2&&pcie->clock_rates[2]==100,
		"maps the PIPE clock and its DT rate");
	check(qcom_pcie_parse_downstream_clock(pcie,"gcc_pcie_0_pipe_clk",3,rates,ARRAY_SIZE(rates))==EINVAL,
		"rejects a second PIPE clock");
	check(qcom_pcie_parse_downstream_clock(pcie,"gcc_pcie_0_aux_clk",1,NULL,0)==0&&
		pcie->clock_rates[1]==1010000,"defaults an unrated AUX clock");
	check(qcom_pcie_parse_downstream_clock(pcie,"pcie_phy_aux_clk",4,NULL,0)==0&&
		!pcie->clock_rates[4],"leaves the PHY AUX clock rateless");
	check(qcom_pcie_parse_downstream_clock(pcie,"gcc_pcie_0_ref_clk_src",5,rates,20)==0&&
		pcie->clock_rates[5]==200,"maps the reference source rate index");
	check(qcom_pcie_parse_downstream_clock(pcie,"gcc_pcie_0_slv_q2a_axi_clk",6,rates,9)==0&&
		pcie->clock_rates[6]==900,"maps the slave Q2A rate index");
	check(qcom_pcie_parse_downstream_clock(pcie,"pcie_tbu_clk",7,rates,12)==0&&
		pcie->clock_rates[7]==1200,"maps the TBU rate index");
	check(qcom_pcie_parse_downstream_clock(pcie,"unknown_clk",8,rates,ARRAY_SIZE(rates))==0&&
		!pcie->clock_rates[8],"ignores an unknown clock name");
	check(qcom_pcie_parse_downstream_clock(pcie,"gcc_pcie_0_aux_clk",QCOM_PCIE_MAX_CLOCKS,NULL,0)==EINVAL,
		"rejects a clock index past the table");
	#undef check
}

static void downstream_resource_cases(unsigned*passed,unsigned*failed){
	static const qcom_pcie_cfg downstream={.downstream_binding=true};
	static const qcom_pcie_cfg mainline={0};
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: downstream: %s",what);}}while(0)
	check(!strcmp(qcom_pcie_resource_name(&downstream,QCOM_PCIE_RES_DBI),"dm_core")&&
		!strcmp(qcom_pcie_resource_name(&downstream,QCOM_PCIE_RES_ATU),"iatu")&&
		!strcmp(qcom_pcie_resource_name(&downstream,QCOM_PCIE_RES_CONFIG),"conf"),
		"maps downstream DBI, iATU and config aliases");
	check(!strcmp(qcom_pcie_resource_name(&mainline,QCOM_PCIE_RES_DBI),"dbi")&&
		!strcmp(qcom_pcie_resource_name(&mainline,QCOM_PCIE_RES_ATU),"atu")&&
		!strcmp(qcom_pcie_resource_name(&mainline,QCOM_PCIE_RES_CONFIG),"config"),
		"keeps the upstream resource names for mainline binding");
	check(!strcmp(qcom_pcie_resource_name(&mainline,QCOM_PCIE_RES_PARF),"parf")&&
		!strcmp(qcom_pcie_resource_name(&mainline,QCOM_PCIE_RES_PHY),"phy")&&
		!strcmp(qcom_pcie_resource_name(&mainline,QCOM_PCIE_RES_ELBI),"elbi")&&
		!strcmp(qcom_pcie_resource_name(&mainline,QCOM_PCIE_RES_MHI),"mhi"),
		"shares PARF, PHY, ELBI and MHI names across bindings");
	#undef check
}

static void downstream_perst_cases(unsigned*passed,unsigned*failed){
	static const uint32_t phandle=7;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: downstream: %s",what);}}while(0)
	fdt tree=malloc(4096);
	const char*name=NULL;
	bool legacy=false;
	if(!tree){check(false,"builds the PERST fixture");return;}
	if(fdt_create_empty_tree(tree,4096)){check(false,"creates the PERST fixture");free(tree);return;}
	check(qcom_pcie_perst_binding(tree,0,false,&name,&legacy)==0,
		"reports a controller without a PERST property");
	fdt_setprop_u32(tree,0,"perst-gpio",phandle);
	check(qcom_pcie_perst_binding(tree,0,false,&name,&legacy)==1&&
		!strcmp(name,"perst")&&legacy,
		"treats the singular PERST property as active low");
	fdt_delprop(tree,0,"perst-gpio");
	fdt_setprop_u32(tree,0,"perst-gpios",phandle);
	check(qcom_pcie_perst_binding(tree,0,false,&name,&legacy)==1&&
		!strcmp(name,"perst")&&!legacy,
		"treats the plural PERST property as active high");
	fdt_delprop(tree,0,"perst-gpios");
	fdt_setprop_u32(tree,0,"reset-gpios",phandle);
	check(qcom_pcie_perst_binding(tree,0,true,&name,&legacy)==1&&
		!strcmp(name,"reset")&&!legacy,
		"uses active-high bridge reset GPIOs");
	check(qcom_pcie_perst_binding(tree,0,false,&name,&legacy)==0,
		"ignores bridge reset GPIOs on the controller node");
	free(tree);
	#undef check
}

static void downstream_sid_cases(unsigned*passed,unsigned*failed){
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: downstream: %s",what);}}while(0)
	static const struct{
		const char*what;
		uint32_t base;
		uint32_t map[12];
		unsigned cells;
		int error;
	} cases[]={
		{"maps RIDs into the CRC table",0x800,{0x0100,0x20,0x800,1,0x0101,0x20,0x801,1,0x0102,0x20,0x802,1},12,0},
		{"allows shared SIDs for distinct RIDs",0x800,{0x0100,0x20,0x800,1,0x0101,0x20,0x800,1},8,0},
		{"rejects a SID below the base",0x800,{0x0100,0x20,0x7ff,1,0,0,0,0},8,ERANGE},
		{"rejects a SID offset wider than eight bits",0x800,{0x0100,0x20,0x900,1},4,ERANGE},
		{"rejects a RID wider than sixteen bits",0x800,{0x10000,0x20,0x800,1},4,ERANGE},
		{"rejects an unaligned iommu-map length",0x800,{0x0100,0x20,0x800,1,0,0,0,0},7,EINVAL},
	};
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		fdt tree=malloc(4096);
		qcom_pcie*pcie;
		if(!tree){check(false,"builds the SID fixture");continue;}
		if(fdt_create_empty_tree(tree,4096)||
		   downstream_set_u32(tree,"qcom,smmu-sid-base",cases[i].base)||
		   downstream_set_cells(tree,"iommu-map",cases[i].map,cases[i].cells)){
			check(false,"creates the SID fixture");
			free(tree);
			continue;
		}
		memzero(downstream_parf,sizeof(downstream_parf));
		pcie=downstream_setup(tree);
		downstream_cfg.config_sid=true;
		mmio_write32(downstream_parf+0x250,0x55);
		check(qcom_pcie_config_sid(pcie)==cases[i].error,cases[i].what);
		if(!cases[i].error){
			for(unsigned cell=0;cell<cases[i].cells;cell+=4){
				uint32_t expected=cases[i].map[cell]<<16|
					(cases[i].map[cell+2]-cases[i].base)<<8;
				unsigned matches=0;
				for(unsigned slot=0;slot<256;slot++)
					if((mmio_read32(downstream_parf+PARF_BDF_TO_SID_TABLE_N+slot*4)&0xffffff00)==expected)matches++;
				check(matches==1,"writes each RID and SID offset once in the CRC table");
			}
			check(mmio_read32(downstream_parf+0x250)==0x55,
				"leaves the legacy BDF translate table unchanged");
		}
		free(tree);
	}
	{
		fdt tree=malloc(4096);
		qcom_pcie*pcie;
		if(!tree)check(false,"builds the missing base fixture");
		else{
			fdt_create_empty_tree(tree,4096);
			downstream_set_cells(tree,"iommu-map",(const uint32_t[]){0x100,0x20,0x800,1},4);
			pcie=downstream_setup(tree);
			downstream_cfg.config_sid=true;
			check(!qcom_pcie_config_sid(pcie)&&mmio_read32(downstream_parf+0x2054)==0x01000000,
				"uses the first mapping SID when the explicit base is absent");
			free(tree);
		}
	}
	#undef check
}

static int qcom_pcie_downstream_selftest(void){
	unsigned passed=0,failed=0;
	downstream_parse_cases(&passed,&failed);
	downstream_sequence_cases(&passed,&failed);
	downstream_clock_cases(&passed,&failed);
	downstream_resource_cases(&passed,&failed);
	downstream_perst_cases(&passed,&failed);
	downstream_sid_cases(&passed,&failed);
	log_info("qcom-pcie-downstream self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_pcie_downstream,"qcom-pcie-downstream","Qualcomm PCIe downstream bindings and SID translation",qcom_pcie_downstream_selftest,SELFTEST_ALLOW_ENODEV);
