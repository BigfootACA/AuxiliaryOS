// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/pci/qcom-dw/qcom-dw-pcie.h"
#include"../../drivers/soc/phy/qcom/qcom-qmp-pcie/qcom-qmp-pcie.h"
#undef TAG
#define TAG "qcom-pcie-dt-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/cmdline.h>
#include<kernel/fs/filesystem.h>
#include<libfdt.h>
#include<kernel/core/of.h>

char qcom_pcie_fixture_dir[160];
REGISTER_CMDLINE(qcom_pcie_fixtures){
	.key="qcom_pcie_fixtures=",.type=cmd_cb_str,
	.target.ptr=qcom_pcie_fixture_dir,.val_len=sizeof(qcom_pcie_fixture_dir),
};

typedef struct qcom_dt_expect{
	const char*name;
	unsigned rc_count;
	unsigned phy_count;
	qcom_pcie_ip ip;
	unsigned lanes;
	const char*rc_match;
	bool posted;
}qcom_dt_expect;

static const qcom_dt_expect qcom_dt_expectations[]={
	{"msm8916",0,0,QCOM_PCIE_1_0_0,0,NULL,false},
	{"msm8998",1,1,QCOM_PCIE_2_3_2,1,"qcom,pcie-msm8996",false},
	{"sdm660",0,0,QCOM_PCIE_1_0_0,0,NULL,false},
	{"sdm845",2,2,QCOM_PCIE_2_7_0,2,"qcom,pcie-sdm845",false},
	{"sm8150",2,2,QCOM_PCIE_1_9_0,3,"qcom,pcie-sm8150",false},
	{"sm8250",3,3,QCOM_PCIE_1_9_0,5,"qcom,pcie-sm8250",false},
	{"sm8350",2,2,QCOM_PCIE_1_9_0,3,"qcom,pcie-sm8350",false},
	{"sm8450",2,2,QCOM_PCIE_1_9_0,3,"qcom,pcie-sm8450-pcie0",false},
	{"sm8550",2,2,QCOM_PCIE_1_9_0,4,"qcom,pcie-sm8550",false},
	{"sm8650",2,2,QCOM_PCIE_1_9_0,4,"qcom,pcie-sm8650",false},
	{"sm8750",1,1,QCOM_PCIE_1_9_0,2,"qcom,pcie-sm8750",false},
	{"kaanapali",1,1,QCOM_PCIE_1_9_0,2,"qcom,pcie-sm8550",false},
	{"maili",2,2,QCOM_PCIE_1_9_0,3,"qcom,hawi-pcie",true},
	{"hawi",2,2,QCOM_PCIE_1_9_0,3,"qcom,hawi-pcie",true},
	{"sc8180x",4,4,QCOM_PCIE_1_9_0,8,"qcom,pcie-sc8180x",false},
	{"sc8280xp",5,5,QCOM_PCIE_1_21_0,13,"qcom,pcie-sc8280xp",false},
	{"hamoa",4,4,QCOM_PCIE_1_21_0,16,"qcom,pcie-x1e80100",false},
	{"glymur",4,3,QCOM_PCIE_1_21_0,8,"qcom,pcie-x1e80100",false},
	{"kodiak",2,2,QCOM_PCIE_1_9_0,3,"qcom,pcie-sc7280",false},
	{"milos",0,0,QCOM_PCIE_1_0_0,0,NULL,false},
};

static int qcom_dt_read(const char*name,void**data,size_t*size){
	char path[256];
	file*handle=NULL;
	size_t done=0;
	int r;
	*data=NULL;
	snprintf(path,sizeof(path),"%s/%s.dtb",qcom_pcie_fixture_dir,name);
	if((r=file_open(NULL,&handle,path,FILE_READ))!=0)return r;
	if((r=file_get_size(handle,size))!=0)goto out;
	if(*size<sizeof(struct fdt_header)||*size>8U*1024U*1024U){r=EINVAL;goto out;}
	if(!(*data=malloc(*size))){r=ENOMEM;goto out;}
	if((r=file_read(handle,*data,*size,&done))!=0)goto out;
	if(done!=*size||fdt_check_header(*data)||fdt_totalsize(*data)>*size)r=EINVAL;
out:
	file_close(handle);
	if(r&&*data){free(*data);*data=NULL;}
	return r;
}

static bool qcom_dt_name(fdt tree,int node,const char*a,const char*b){
	return fdt_stringlist_search(tree,node,"reg-names",a)>=0||
		(b&&fdt_stringlist_search(tree,node,"reg-names",b)>=0);
}

static int qcom_dt_rc_resources(fdt tree,int node,const qcom_pcie_cfg*cfg){
	int parent=of_parent_offset(tree,node);
	int names=fdt_stringlist_count(tree,node,"reg-names");
	int length;
	const void*reg=fdt_getprop(tree,node,"reg",&length);
	unsigned ac=fdt_get_address_cells(tree,parent);
	unsigned sc=fdt_get_size_cells(tree,parent);
	unsigned entry;
	if(names<1||!reg||ac<1||ac>2||sc<1||sc>2)return EINVAL;
	entry=(ac+sc)*4U;
	if(length<0||(unsigned)length%entry||(unsigned)length/entry<(unsigned)names)return EINVAL;
	if(!qcom_dt_name(tree,node,"parf",NULL)||!qcom_dt_name(tree,node,"dbi","dm_core")||
	   !qcom_dt_name(tree,node,"config","conf"))return ENODEV;
	if(cfg->ip==QCOM_PCIE_1_9_0||cfg->ip==QCOM_PCIE_1_21_0||cfg->ip==QCOM_PCIE_1_34_0)
		return qcom_dt_name(tree,node,"atu","iatu")?0:ENODEV;
	return qcom_dt_name(tree,node,"elbi",NULL)?0:ENODEV;
}

static int qcom_dt_phy_resources(fdt tree,int node){
	int parent=of_parent_offset(tree,node);
	int length;
	const void*reg=fdt_getprop(tree,node,"reg",&length);
	unsigned entry=(fdt_get_address_cells(tree,parent)+fdt_get_size_cells(tree,parent))*4U;
	if(!reg||length<0||!entry||(unsigned)length<entry||(unsigned)length%entry)return EINVAL;
	return 0;
}

static int qcom_dt_phy_binding(fdt tree,int node){
	static const char*const names[]={"aux","cfg_ahb","ref","rchng","pipe","pipediv2"};
	int length;
	const void*prop;
	if(fdt_stringlist_search(tree,node,"reset-names","phy_nocsr")<0)return ENODEV;
	if(!fdt_getprop(tree,node,"clock-output-names",&length)||length<=0)return ENODEV;
	prop=fdt_getprop(tree,node,"#clock-cells",&length);
	if(!prop||length!=sizeof(fdt32_t)||fdt32_to_cpu(*(const fdt32_t*)prop))return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(names);i++)
		if(fdt_stringlist_search(tree,node,"clock-names",names[i])<0)return ENODEV;
	return 0;
}

static void qcom_dt_fixture(const qcom_dt_expect*expect,unsigned*passed,unsigned*failed){
	void*blob;
	size_t size;
	int depth=0;
	unsigned rc=0,phy=0,lanes=0;
	qcom_pcie_ip ip=QCOM_PCIE_1_0_0;
	int r=qcom_dt_read(expect->name,&blob,&size);
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: %s: %s",expect->name,what);}}while(0)
	if(r){check(false,"fixture DTB cannot be read");return;}
	for(int node=fdt_next_node(blob,-1,&depth);node>=0;node=fdt_next_node(blob,node,&depth)){
		of_match*match=NULL;
		const driver*drv=NULL;
		int count=fdt_stringlist_count(blob,node,"compatible");
		for(int i=0;i<count&&!drv;i++){
			int length;
			const char*compatible=fdt_stringlist_get(blob,node,"compatible",i,&length);
			if(!compatible||length<=0)continue;
			drv=driver_find_by_compatible(compatible,length,&match);
			if(drv&&strcmp(drv->id,"qcom-dw-pcie")&&strcmp(drv->id,"qcom-qmp-pcie-phy")){
				drv=NULL;
				match=NULL;
			}
		}
		if(!drv||!match)continue;
		if(!strcmp(drv->id,"qcom-dw-pcie")){
			const qcom_pcie_cfg*cfg=match->data;
			if(!rc){ip=cfg->ip;check(!strcmp(match->compatible,expect->rc_match),"unexpected controller fallback");}
			rc++;
			check(qcom_dt_rc_resources(blob,node,cfg)==0,"controller resource names or reg tuple are invalid");
		}else if(!strcmp(drv->id,"qcom-qmp-pcie-phy")){
			const struct qmp_phy_cfg*cfg=match->data;
			phy++;
			lanes+=(unsigned)cfg->lanes;
			check(qcom_dt_phy_resources(blob,node)==0,"PHY reg tuple is invalid");
			if(expect->posted)check(qcom_dt_phy_binding(blob,node)==0,
				"PHY clock or reset names differ from the driver");
		}
	}
	check(rc==expect->rc_count,"controller count differs from the manifest");
	check(phy==expect->phy_count,"PHY count differs from the manifest");
	if(expect->rc_count){
		check(ip==expect->ip,"controller profile differs from the manifest");
		check(lanes==expect->lanes,"PHY lane sum differs from the manifest");
	}
	free(blob);
	#undef check
}

static unsigned qcom_dt_malformed(unsigned*passed,unsigned*failed){
	uint8_t*blob;
	fdt tree;
	device*dev;
	device_mem*res;
	qcom_pcie*pcie;
	qcom_pcie_cfg cfg={.ip=QCOM_PCIE_1_9_0};
	uint32_t bad_bus[]={cpu_to_fdt32(2),cpu_to_fdt32(1)};
	uint32_t bad_lanes=cpu_to_fdt32(3);
	uint8_t short_reg[8]={0};
	uint8_t*parf;
	int root,node,phy,bridge,r=EIO;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: malformed DT: %s",what);}}while(0)
	blob=zalloc(8192);
	dev=zalloc(sizeof(*dev));
	res=zalloc(4*sizeof(*res));
	pcie=zalloc(sizeof(*pcie));
	if(!blob||!dev||!res||!pcie){check(false,"allocates malformed DT state");goto out;}
	tree=blob;
	if(fdt_create_empty_tree(blob,8192)){check(false,"creates the malformed DT");goto out;}
	root=of_path_offset(tree,"/");
	fdt_setprop_u32(tree,root,"#address-cells",2);
	fdt_setprop_u32(tree,root,"#size-cells",2);
	node=fdt_add_subnode(tree,root,"pcie@0");
	if(node<0){check(false,"adds the controller node");goto out;}
	fdt_setprop_u32(tree,node,"#address-cells",3);
	fdt_setprop_u32(tree,node,"#size-cells",2);
	fdt_setprop(tree,node,"ranges",short_reg,sizeof(short_reg));
	dev->of=(of_node){.fdt=&tree,.node=node};
	pcie->dev=dev;pcie->cfg=&cfg;
	check(qcom_pcie_parse_host(pcie,tree,node)==0,"accepts absent optional link properties");
	fdt_setprop(tree,node,"bus-range",bad_bus,sizeof(bad_bus));
	check(qcom_pcie_parse_host(pcie,tree,node)==ERANGE,"rejects a reversed bus range");
	fdt_delprop(tree,node,"bus-range");
	fdt_setprop(tree,node,"num-lanes",&bad_lanes,sizeof(bad_lanes));
	check(qcom_pcie_parse_host(pcie,tree,node)==EINVAL,"rejects a non-power-of-two lane count");
	fdt_delprop(tree,node,"num-lanes");
	check(qcom_pcie_parse_ranges(pcie,tree,node)==EINVAL,"rejects short or zero-sized ranges");
	fdt_setprop(tree,node,"reg-names","parf\0dbi\0config",sizeof("parf\0dbi\0config"));
	check(qcom_pcie_map_resources(pcie)==ENODEV,"rejects missing controller resources");
	res[0]=(device_mem){.base=(uintn_t)blob,.real=0x1000,.length=0x1000};
	res[1]=(device_mem){.base=(uintn_t)blob,.real=0x2000,.length=0xf1d};
	res[2]=(device_mem){.base=(uintn_t)blob,.real=0x3000,.length=0};
	dev->res=res;
	check(qcom_pcie_map_resources(pcie)==ENODEV,"rejects an empty configuration resource");
	dev->res=NULL;
	fdt_delprop(tree,node,"ranges");
	fdt_setprop(tree,node,"device_type","pci",4);
	phy=fdt_add_subnode(tree,root,"phy@0");
	if(phy<0){check(false,"adds the PHY supplier node");goto out;}
	if(fdt_setprop_u32(tree,phy,"phandle",1)||
	   fdt_setprop_u32(tree,phy,"#phy-cells",0)){
		check(false,"builds the PHY supplier properties");goto out;
	}
	bridge=fdt_add_subnode(tree,node,"pcie@0");
	if(bridge<0){check(false,"adds the bridge node");goto out;}
	if(fdt_setprop(tree,bridge,"device_type","pci",4)||
	   fdt_setprop_u32(tree,bridge,"phys",1)){
		check(false,"builds the bridge properties");goto out;
	}
	if(!(parf=zalloc(0x1000))){check(false,"allocates the PARF isolation buffer");goto out;}
	pcie->parf=parf;pcie->parf_size=0x1000;
	r=qcom_pcie_parse_ports(pcie);
	check(r!=0,"defers an unavailable PHY supplier");
	for(unsigned i=0;i<0x1000;i++)if(parf[i]){check(false,"touches PARF before a PHY supplier is ready");break;}
	free(parf);
	r=0;
out:
	free(pcie);free(res);free(dev);free(blob);
	#undef check
	return r;
}

static int qcom_pcie_dt_selftest(void){
	unsigned passed=0,failed=0;
	if(!*qcom_pcie_fixture_dir)return ENODEV;
	for(unsigned i=0;i<ARRAY_SIZE(qcom_dt_expectations);i++)qcom_dt_fixture(&qcom_dt_expectations[i],&passed,&failed);
	if(qcom_dt_malformed(&passed,&failed)){log_error("FAIL: cannot construct malformed DT cases");failed++;}
	log_info("qcom-pcie-dt self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_pcie_dt,"qcom-pcie-dt","Qualcomm PCIe DT inventory and resource decoding",qcom_pcie_dt_selftest,SELFTEST_ALLOW_ENODEV);
