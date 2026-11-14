/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm storage device-tree binding checks without hardware access. */

#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/driver.h>
#include<kernel/core/of.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/storage/mmc/sdhci-msm/sdhci-msm.h"
#include"../../drivers/storage/ufs/ufs-qcom/ufs-qcom.h"
#include"../../drivers/soc/phy/qcom/qcom-qmp-ufs/qcom-qmp-ufs.h"
#include"../../drivers/soc/qcom/ice/qcom-ice.h"

#undef TAG
#define TAG "qcom-storage-dt-test"

typedef enum qsd_kind{
	QSD_HOST,
	QSD_PHY,
	QSD_SDHCI,
	QSD_ICE,
	QSD_KINDS,
}qsd_kind;

typedef struct qsd_soc{
	const char*name;
	unsigned host,phy,sdhci,ice;
	const char*host_compatible;
	const char*sdhci_compatible;
}qsd_soc;

typedef struct qsd_context{
	unsigned passed;
	unsigned failed;
}qsd_context;

static const qsd_soc qsd_socs[]={
	{"msm8916",0,0,2,0,NULL,"qcom,msm8916-sdhci"},
	{"sdm660",0,0,2,0,NULL,"qcom,sdm630-sdhci"},
	{"msm8998",1,1,1,0,"qcom,msm8998-ufshc","qcom,msm8998-sdhci"},
	{"sdm845",1,1,1,0,"qcom,sdm845-ufshc","qcom,sdm845-sdhci"},
	{"sm8150",1,1,1,0,"qcom,sm8150-ufshc","qcom,sm8150-sdhci"},
	{"sm8250",1,1,1,0,"qcom,sm8250-ufshc","qcom,sm8250-sdhci"},
	{"sm8350",1,1,1,0,"qcom,sm8350-ufshc","qcom,sm8350-sdhci"},
	{"sm8450",1,1,1,1,"qcom,sm8450-ufshc","qcom,sm8450-sdhci"},
	{"sm8550",1,1,1,1,"qcom,sm8550-ufshc","qcom,sm8550-sdhci"},
	{"sm8650",1,1,1,1,"qcom,sm8650-ufshc","qcom,sm8650-sdhci"},
	{"sm8750",1,1,1,1,"qcom,sm8750-ufshc","qcom,sm8750-sdhci"},
	{"sm8850",1,1,1,1,"qcom,kaanapali-ufshc","qcom,kaanapali-sdhci"},
	{"sm8950",1,1,1,1,"qcom,maili-ufshc","qcom,maili-sdhci"},
	{"sm8975",1,1,1,1,"qcom,hawi-ufshc","qcom,hawi-sdhci"},
	{"sc8180x",1,1,0,0,"qcom,sc8180x-ufshc",NULL},
	{"sc8280xp",2,2,1,0,"qcom,sc8280xp-ufshc","qcom,sc8280xp-sdhci"},
	{"sc8380xp",1,1,2,0,"qcom,x1e80100-ufshc","qcom,x1e80100-sdhci"},
	{"sc8480xp",0,0,0,0,NULL,NULL},
	{"qcs6490",1,1,2,1,"qcom,sc7280-ufshc","qcom,sc7280-sdhci"},
	{"qcs6690",1,1,1,1,"qcom,milos-ufshc","qcom,milos-sdhci"},
};

static char qsd_dt_path[128];
REGISTER_CMDLINE(qcom_storage_dt){
	.key="qcom_storage_dt=",.type=cmd_cb_str,
	.target.ptr=qsd_dt_path,.val_len=sizeof(qsd_dt_path),
};

static const driver qsd_test_driver={
	.id="qcom-storage-dt-test",.name="Qualcomm storage DT test",
	.type=DRIVER_GENERIC,
};

static void qsd_check(qsd_context*ctx,bool ok,const char*what){
	if(ok){
		ctx->passed++;
		return;
	}
	ctx->failed++;
	log_error("FAIL: %s",what);
}

static device*qsd_device(fdt*tree,int node){
	device*dev=device_create_by_driver(&qsd_test_driver);
	device_mem **tail;
	uint64_t base,length;
	unsigned index;
	if(!dev)return NULL;
	dev->of=(of_node){.fdt=tree,.node=node};
	tail=&dev->res;
	for(index=0;fdt_get_reg(*tree,node,(int)index,&base,&length);index++){
		device_mem*resource=zalloc(sizeof(*resource));
		if(!resource)goto fail;
		resource->base=base,resource->real=base,resource->length=length;
		*tail=resource,tail=&resource->next;
	}
	return dev;
fail:
	device_mem_free_all(dev);
	free(dev);
	return NULL;
}

static void qsd_device_free(device*dev){
	if(!dev)return;
	device_mem_free_all(dev);
	free(dev);
}

static unsigned qsd_reg_count(fdt tree,int node){
	unsigned count=0;
	while(count<64U&&fdt_get_reg(tree,node,(int)count,NULL,NULL))count++;
	return count;
}

static bool qsd_effectively_enabled(fdt tree,int node){
	for(int at=node;at>=0;at=of_parent_offset(tree,at))
		if(!fdt_is_enabled(tree,at))return false;
	return true;
}

static bool qsd_property_cells(fdt tree,int node,const char*name,bool required){
	int length;
	const void*property=fdt_getprop(tree,node,name,&length);
	if(!property)return !required&&length==-FDT_ERR_NOTFOUND;
	return length>0&&length%sizeof(fdt32_t)==0;
}

static bool qsd_phandle_cells(of_node*of,const char*name,const char*cells,bool required){
	int count=of_count_phandle_with_args(of,name,cells);
	if(count==-ENOENT)return !required;
	return count>0;
}

static const driver*qsd_fallback_driver(fdt tree,int node,of_match**match){
	const char*compatible;
	const driver*driver;
	int count=fdt_stringlist_count(tree,node,"compatible");
	for(int index=0;index<count;index++){
		compatible=fdt_stringlist_get(tree,node,"compatible",index,NULL);
		if(!compatible)continue;
		driver=driver_find_by_compatible(compatible,(int)strlen(compatible),match);
		if(driver)return driver;
	}
	return NULL;
}

static qsd_kind qsd_kind_of(const driver*driver){
	if(!driver)return QSD_KINDS;
	if(!strcmp(driver->id,"ufs-qcom"))return QSD_HOST;
	if(!strcmp(driver->id,"qcom-qmp-ufs-phy"))return QSD_PHY;
	if(!strcmp(driver->id,"sdhci-msm"))return QSD_SDHCI;
	if(!strcmp(driver->id,"qcom-ice"))return QSD_ICE;
	return QSD_KINDS;
}

static qsd_kind qsd_kind_of_node(fdt tree,int node,const driver*driver){
	qsd_kind kind=qsd_kind_of(driver);
	const char*compatible;
	int count;
	if(kind!=QSD_KINDS)return kind;
	count=fdt_stringlist_count(tree,node,"compatible");
	for(int index=0;index<count;index++){
		compatible=fdt_stringlist_get(tree,node,"compatible",index,NULL);
		if(compatible&&strstr(compatible,"-qmp-ufs-phy"))return QSD_PHY;
	}
	return QSD_KINDS;
}

static const char*qsd_kind_name(qsd_kind kind){
	static const char*const names[QSD_KINDS]={"host","PHY","SDHCI","ICE"};
	return kind<QSD_KINDS?names[kind]:"unknown";
}

static bool qsd_first_compatible(fdt tree,int node,const char*expected){
	const char*compatible;
	int length;
	compatible=fdt_stringlist_get(tree,node,"compatible",0,&length);
	return compatible&&length==(int)strlen(expected)&&
		!memcmp(compatible,expected,(size_t)length);
}

static bool qsd_check_resources(
	qsd_context*ctx,const char*what,fdt tree,int node,
	qsd_kind kind,const driver*driver,of_match*match
){
	device*dev=qsd_device(&tree,node);
	of_node*of;
	unsigned regs=qsd_reg_count(tree,node),resources=0;
	char message[160];
	bool ok=true;
	if(!dev){
		snprintf(message,sizeof(message),"%s: cannot decode resources",what);
		qsd_check(ctx,false,message);
		return false;
	}
	of=&dev->of;
	for(device_mem*resource=dev->res;resource;resource=resource->next)resources++;
	if(!regs||resources!=regs){
		snprintf(message,sizeof(message),"%s: %u reg tuples decoded as %u resources",
			what,regs,resources);
		ok=false;
	}else for(unsigned index=0;index<regs;index++){
		uint64_t base,size;
		if(!fdt_get_reg(tree,node,(int)index,&base,&size)||!size){
			ok=false;
			break;
		}
	}
	if(!ok)qsd_check(ctx,false,message);
	else qsd_check(ctx,true,what);
#define QSD_PROP(_name,_required) do{ \
	snprintf(message,sizeof(message),"%s: %s property",what,_name); \
	qsd_check(ctx,qsd_property_cells(tree,node,_name,_required),message); \
}while(0)
	if(kind==QSD_HOST){
		QSD_PROP("reg",true);
		QSD_PROP("interrupts",true);
		snprintf(message,sizeof(message),"%s: host clocks",what);
		qsd_check(ctx,qsd_phandle_cells(of,"clocks","#clock-cells",true),message);
		snprintf(message,sizeof(message),"%s: host resets",what);
		qsd_check(ctx,qsd_phandle_cells(of,"resets","#reset-cells",true),message);
		snprintf(message,sizeof(message),"%s: host SID cells",what);
		qsd_check(ctx,qsd_phandle_cells(of,"iommus","#iommu-cells",false),message);
	}else if(kind==QSD_SDHCI){
		QSD_PROP("reg",true);
		QSD_PROP("interrupts",true);
		snprintf(message,sizeof(message),"%s: SDHCI clocks",what);
		qsd_check(ctx,qsd_phandle_cells(of,"clocks","#clock-cells",true),message);
		snprintf(message,sizeof(message),"%s: SDHCI reset cells",what);
		qsd_check(ctx,qsd_phandle_cells(of,"resets","#reset-cells",false),message);
		snprintf(message,sizeof(message),"%s: SDHCI SID cells",what);
		qsd_check(ctx,qsd_phandle_cells(of,"iommus","#iommu-cells",false),message);
	}else if(kind==QSD_PHY){
		QSD_PROP("reg",true);
		snprintf(message,sizeof(message),"%s: PHY clocks",what);
		qsd_check(ctx,qsd_phandle_cells(of,"clocks","#clock-cells",true),message);
		snprintf(message,sizeof(message),"%s: PHY resets",what);
		qsd_check(ctx,qsd_phandle_cells(of,"resets","#reset-cells",true),message);
	}else if(kind==QSD_ICE){
		QSD_PROP("reg",true);
		snprintf(message,sizeof(message),"%s: ICE clocks",what);
		qsd_check(ctx,qsd_phandle_cells(of,"clocks","#clock-cells",true),message);
	}
#undef QSD_PROP
	if(kind==QSD_HOST){
		qcom_ufs*q=zalloc(sizeof(*q));
		if(!q)qsd_check(ctx,false,"allocate UFS resource parser");
		else{
			q->dev=dev;
			snprintf(message,sizeof(message),"%s: UFS host resource helper",what);
			qsd_check(ctx,qcom_ufs_init_resources(q)==0&&q->base&&
				q->length>=0x1000,message);
			free(q);
		}
	}else if(kind==QSD_SDHCI){
		device_mem*hc=qcom_sdhci_resource_by_name(dev,"hc",0);
		uint64_t base,size;
		fdt_get_reg(tree,node,0,&base,&size);
		snprintf(message,sizeof(message),"%s: named SDHCI host window",what);
		qsd_check(ctx,hc&&hc->real==base&&hc->length==size,message);
	}else if(kind==QSD_ICE&&fdt_getprop(tree,node,"reg-names",NULL)){
		snprintf(message,sizeof(message),"%s: named ICE window",what);
		qsd_check(ctx,qcom_ice_named_resource(dev,"ice")!=NULL,message);
	}else if(kind==QSD_PHY&&driver&&driver->of){
		qcom_qmp_ufs*q=zalloc(sizeof(*q));
		if(!q)qsd_check(ctx,false,"allocate QMP UFS PHY parser");
		else if (!qmp_ufs_cfg_supported(match ? match->data : NULL)) {
			snprintf(message, sizeof(message),
				 "%s: PHY is explicitly rejected during probe", what);
			qsd_check(ctx, true, message);
			free(q);
		}
		else{
			q->dev=dev;
			q->cfg=match?match->data:NULL;
			snprintf(message,sizeof(message),"%s: QMP UFS PHY resource helper",what);
			qsd_check(ctx,q->cfg&&qmp_ufs_find_provider_node(q)==0&&
				qmp_ufs_parse_resources(q)==0&&q->pcs.base&&q->pcs.length,message);
			free(q);
		}
	}
	qsd_device_free(dev);
	return ok;
}

static void qsd_synthetic(qsd_context*ctx){
	static const char fallback[]=
		"qcom,missing-ufshc\0qcom,ufshc\0jedec,ufs-2.0";
	static const char sdhci_names[]="hc\0core\0ice";
	static const char ufs_names[]="mcq\0std";
	static const char ice_names[]="ice";
	uint8_t*blob=zalloc(16U*1024U);
	fdt tree=blob;
	fdt32_t sdhci_regs[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0x1000),cpu_to_fdt32(0),cpu_to_fdt32(0x1000),
		cpu_to_fdt32(0),cpu_to_fdt32(0x2000),cpu_to_fdt32(0),cpu_to_fdt32(0x2000),
		cpu_to_fdt32(0),cpu_to_fdt32(0x3000),cpu_to_fdt32(0),cpu_to_fdt32(0x400),
	};
	fdt32_t ufs_regs[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0x2000),cpu_to_fdt32(0),cpu_to_fdt32(0x1000),
		cpu_to_fdt32(0),cpu_to_fdt32(0x1000),cpu_to_fdt32(0),cpu_to_fdt32(0x2000),
	};
	fdt32_t wrapper_regs[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0x5000),cpu_to_fdt32(0),cpu_to_fdt32(0x4000),
	};
	fdt32_t lane_regs[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0x9000),cpu_to_fdt32(0),cpu_to_fdt32(0x1000),
		cpu_to_fdt32(0),cpu_to_fdt32(0xa000),cpu_to_fdt32(0),cpu_to_fdt32(0x1000),
		cpu_to_fdt32(0),cpu_to_fdt32(0xb000),cpu_to_fdt32(0),cpu_to_fdt32(0x1000),
		cpu_to_fdt32(0),cpu_to_fdt32(0xc000),cpu_to_fdt32(0),cpu_to_fdt32(0x1000),
		cpu_to_fdt32(0),cpu_to_fdt32(0xd000),cpu_to_fdt32(0),cpu_to_fdt32(0x1000),
	};
	fdt32_t bad_regs[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0),cpu_to_fdt32(1),cpu_to_fdt32(0x1000),
	};
	fdt32_t ranges[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0),
		cpu_to_fdt32(0xffffffff),cpu_to_fdt32(0xffffffff),
		cpu_to_fdt32(0x1000),
	};
	fdt32_t overflow_regs[]={
		cpu_to_fdt32(0),cpu_to_fdt32(1),cpu_to_fdt32(0x1000),
	};
	fdt32_t clocks[]={
		cpu_to_fdt32(0x10),cpu_to_fdt32(1),
		cpu_to_fdt32(0x10),cpu_to_fdt32(2),
	};
	fdt32_t short_clocks[]={cpu_to_fdt32(0x10)};
	device*dev=NULL;
	of_match*match=NULL;
	const driver*driver;
	qcom_ufs*q=NULL;
	qcom_qmp_ufs*qmp=NULL;
	int node;
	uint64_t base,size;
	device_mem*resource;
	if(!blob){
		qsd_check(ctx,false,"allocate synthetic device tree");
		return;
	}
	if(fdt_create_empty_tree(tree,16U*1024U)||
		fdt_setprop_u32(tree,0,"#address-cells",2)||
		fdt_setprop_u32(tree,0,"#size-cells",2)){
		qsd_check(ctx,false,"create synthetic device tree");
		goto out;
	}
	if(fdt_add_subnode(tree,0,"storage")<0||
		fdt_add_subnode(tree,0,"bad-cells")<0||
		fdt_add_subnode(tree,0,"overflow")<0||
		fdt_add_subnode(tree,0,"clock-provider")<0||
		fdt_add_subnode(tree,0,"clock-user")<0||
		fdt_add_subnode(tree,0,"short-clock-user")<0||
		fdt_add_subnode(tree,0,"ufs@a000")<0||
		fdt_add_subnode(tree,0,"ufs@b000")<0){
		qsd_check(ctx,false,"create synthetic nodes");
		goto out;
	}
#define QSD_NODE(_path) of_path_offset(tree,_path)
	if(QSD_NODE("/storage")<0||
		QSD_NODE("/bad-cells")<0||QSD_NODE("/overflow")<0||
		QSD_NODE("/clock-provider")<0||QSD_NODE("/clock-user")<0||
		QSD_NODE("/short-clock-user")<0||QSD_NODE("/ufs@a000")<0||
		QSD_NODE("/ufs@b000")<0||
		fdt_add_subnode(tree,QSD_NODE("/storage"),"mmc@1000")<0||
		fdt_add_subnode(tree,QSD_NODE("/storage"),"crypto@3000")<0||
		fdt_add_subnode(tree,QSD_NODE("/storage"),"ufs@1000")<0||
		fdt_add_subnode(tree,QSD_NODE("/storage"),"phy-wrapper@5000")<0||
		fdt_add_subnode(tree,QSD_NODE("/storage/phy-wrapper@5000"),"lane@9000")<0||
		fdt_add_subnode(tree,QSD_NODE("/overflow"),"device@1")<0||
		fdt_add_subnode(tree,QSD_NODE("/bad-cells"),"broken")<0){
		qsd_check(ctx,false,"create synthetic storage nodes");
		goto out;
	}
	fdt_setprop_u32(tree,QSD_NODE("/storage"),"#address-cells",2);
	fdt_setprop_u32(tree,QSD_NODE("/storage"),"#size-cells",2);
	fdt_setprop(tree,QSD_NODE("/storage"),"ranges",NULL,0);
	fdt_setprop_string(tree,QSD_NODE("/storage/mmc@1000"),"compatible","qcom,sdhci-msm-v5");
	fdt_setprop(tree,QSD_NODE("/storage/mmc@1000"),"reg",sdhci_regs,sizeof(sdhci_regs));
	fdt_setprop(tree,QSD_NODE("/storage/mmc@1000"),"reg-names",sdhci_names,sizeof(sdhci_names));
	fdt_setprop_string(tree,QSD_NODE("/storage/crypto@3000"),"compatible","qcom,inline-crypto-engine");
	fdt_setprop(tree,QSD_NODE("/storage/crypto@3000"),"reg",&sdhci_regs[8],4*sizeof(fdt32_t));
	fdt_setprop(tree,QSD_NODE("/storage/crypto@3000"),"reg-names",ice_names,sizeof(ice_names));
	fdt_setprop_string(tree,QSD_NODE("/storage/ufs@1000"),"compatible","qcom,ufshc");
	fdt_setprop(tree,QSD_NODE("/storage/ufs@1000"),"reg",ufs_regs,sizeof(ufs_regs));
	fdt_setprop(tree,QSD_NODE("/storage/ufs@1000"),"reg-names",ufs_names,sizeof(ufs_names));
	fdt_setprop_string(tree,QSD_NODE("/storage/phy-wrapper@5000"),"compatible","qcom,ufs-phy-qmp-v3");
	fdt_setprop(tree,QSD_NODE("/storage/phy-wrapper@5000"),"reg",wrapper_regs,sizeof(wrapper_regs));
	fdt_setprop_string(tree,QSD_NODE("/storage/phy-wrapper@5000/lane@9000"),"compatible","qcom,ufs-phy-qmp-v3");
	fdt_setprop(tree,QSD_NODE("/storage/phy-wrapper@5000/lane@9000"),"reg",lane_regs,sizeof(lane_regs));
	fdt_setprop_u32(tree,QSD_NODE("/storage/phy-wrapper@5000/lane@9000"),"#phy-cells",0);
	fdt_setprop_u32(tree,QSD_NODE("/bad-cells"),"#address-cells",3);
	fdt_setprop_u32(tree,QSD_NODE("/bad-cells"),"#size-cells",2);
	fdt_setprop(tree,QSD_NODE("/bad-cells/broken"),"reg",bad_regs,sizeof(bad_regs));
	fdt_setprop_u32(tree,QSD_NODE("/overflow"),"#address-cells",2);
	fdt_setprop_u32(tree,QSD_NODE("/overflow"),"#size-cells",1);
	fdt_setprop(tree,QSD_NODE("/overflow"),"ranges",ranges,sizeof(ranges));
	fdt_setprop(tree,QSD_NODE("/overflow/device@1"),"reg",overflow_regs,sizeof(overflow_regs));
	fdt_setprop_u32(tree,QSD_NODE("/clock-provider"),"phandle",0x10);
	fdt_setprop_u32(tree,QSD_NODE("/clock-provider"),"#clock-cells",1);
	fdt_setprop(tree,QSD_NODE("/clock-user"),"clocks",clocks,sizeof(clocks));
	fdt_setprop(tree,QSD_NODE("/short-clock-user"),"clocks",short_clocks,sizeof(short_clocks));
	fdt_setprop(tree,QSD_NODE("/ufs@a000"),"compatible",fallback,sizeof(fallback));
	fdt_setprop_string(tree,QSD_NODE("/ufs@b000"),"compatible","qcom,ufshc");
	fdt_setprop_string(tree,QSD_NODE("/ufs@b000"),"status","disabled");

	if(!(dev=qsd_device(&tree,QSD_NODE("/storage/mmc@1000")))){
		qsd_check(ctx,false,"decode synthetic SDHCI resources");
		goto out;
	}
	resource=qcom_sdhci_resource_by_name(dev,"core",2);
	qsd_check(ctx,resource&&resource->real==0x2000&&resource->length==0x2000,
		"named SDHCI window wins over the numeric fallback");
	resource=qcom_sdhci_resource_by_name(dev,"missing",1);
	qsd_check(ctx,resource&&resource->real==0x2000,
		"missing SDHCI name falls back to the Linux reg index");
	qsd_check(ctx,!qcom_sdhci_resource_by_name(dev,"missing",3),
		"out-of-range SDHCI fallback is rejected");
	fdt_delprop(tree,QSD_NODE("/storage/mmc@1000"),"reg-names");
	resource=qcom_sdhci_resource_by_name(dev,"missing",1);
	qsd_check(ctx,resource&&resource->real==0x2000,
		"SDHCI numeric fallback remains for nodes without reg-names");
	qsd_device_free(dev);
	dev=NULL;

	if(!(dev=qsd_device(&tree,QSD_NODE("/storage/crypto@3000")))){
		qsd_check(ctx,false,"decode synthetic ICE resources");
		goto out;
	}
	resource=qcom_ice_named_resource(dev,"ice");
	qsd_check(ctx,resource&&resource->real==0x3000&&resource->length==0x400,
		"ICE named resource resolves the correct window");
	qsd_check(ctx,!qcom_ice_named_resource(dev,"missing"),
		"missing ICE resource name is rejected without index fallback");
	qsd_device_free(dev);
	dev=NULL;

	node=QSD_NODE("/storage/ufs@1000");
	if(!(dev=qsd_device(&tree,node))){
		qsd_check(ctx,false,"decode synthetic UFS host resources");
		goto out;
	}
	if(!(q=zalloc(sizeof(*q)))){
		qsd_check(ctx,false,"allocate UFS parser for reg-name order");
		qsd_device_free(dev);
		goto out;
	}
	q->dev=dev;
	qsd_check(ctx,qcom_ufs_init_resources(q)==0&&q->length==0x2000,
		"UFS resource helper follows reg-names order");
	memzero(q,sizeof(*q));
	q->dev=dev;
	fdt_setprop_string(tree,node,"reg-names","bogus");
	qsd_check(ctx,qcom_ufs_init_resources(q)!=0,
		"UFS resource helper rejects unknown reg-names");
	memzero(q,sizeof(*q));
	q->dev=dev;
	fdt_delprop(tree,node,"reg-names");
	qsd_check(ctx,qcom_ufs_init_resources(q)==0&&q->length==0x1000,
		"UFS resource helper accepts a single unnamed host window");
	free(q);
	q=NULL;
	qsd_device_free(dev);
	dev=NULL;

	match=NULL;
	driver=driver_find_by_node(tree,QSD_NODE("/ufs@a000"),&match);
	qsd_check(ctx,driver&&!strcmp(driver->id,"ufs-qcom")&&match&&
		!strcmp(match->compatible,"qcom,ufshc"),
		"driver matching walks compatibles in their real order");
	qsd_check(ctx,!driver_find_by_node(tree,QSD_NODE("/ufs@b000"),NULL),
		"a disabled storage node cannot bind a driver");
	driver=qsd_fallback_driver(tree,QSD_NODE("/ufs@b000"),&match);
	qsd_check(ctx,driver&&!strcmp(driver->id,"ufs-qcom"),
		"disabled storage nodes are still audited against real drivers");

	qsd_check(ctx,!of_get_reg(&(of_node){.fdt=&tree,.node=QSD_NODE("/bad-cells/broken")},
		0,&base,&size),"malformed address-cells are rejected");
	qsd_check(ctx,of_address_to_resource(
		&(of_node){.fdt=&tree,.node=QSD_NODE("/overflow/device@1")},0,&base,&size)==EOVERFLOW,
		"address translation overflow is rejected");
	qsd_check(ctx,of_count_phandle_with_args(
		&(of_node){.fdt=&tree,.node=QSD_NODE("/clock-user")},"clocks","#clock-cells")==2,
		"ordered clock fallback lists parse both entries");
	qsd_check(ctx,of_count_phandle_with_args(
		&(of_node){.fdt=&tree,.node=QSD_NODE("/short-clock-user")},"clocks","#clock-cells")<0,
		"malformed phandle cell lists are rejected");

	if(!(dev=qsd_device(&tree,QSD_NODE("/storage/phy-wrapper@5000")))){
		qsd_check(ctx,false,"decode synthetic PHY wrapper resources");
		goto out;
	}
	driver=qsd_fallback_driver(tree,QSD_NODE("/storage/phy-wrapper@5000/lane@9000"),&match);
	if(!(qmp=zalloc(sizeof(*qmp)))){
		qsd_check(ctx,false,"allocate QMP PHY parser");
		qsd_device_free(dev);
		goto out;
	}
	qmp->dev=dev;
	qmp->cfg=driver&&match?match->data:NULL;
	qsd_check(ctx,qmp->cfg&&qmp_ufs_find_provider_node(qmp)==0&&qmp->legacy&&
		qmp->provider_node.node==QSD_NODE("/storage/phy-wrapper@5000/lane@9000"),
		"QMP UFS PHY finds its enabled child provider");
	qsd_check(ctx,qmp_ufs_parse_resources(qmp)==0&&qmp->pcs.base&&qmp->pcs.length,
		"QMP UFS PHY parses legacy child resources");
	free(qmp);
	qmp=NULL;
	fdt_setprop_string(tree,QSD_NODE("/storage/phy-wrapper@5000/lane@9000"),"status","disabled");
	if(!(qmp=zalloc(sizeof(*qmp)))){
		qsd_check(ctx,false,"allocate disabled QMP PHY parser");
		qsd_device_free(dev);
		goto out;
	}
	qmp->dev=dev;
	qmp_ufs_find_provider_node(qmp);
	qsd_check(ctx,!qmp->legacy&&qmp->provider_node.node==
		QSD_NODE("/storage/phy-wrapper@5000"),
		"QMP UFS PHY skips a disabled child provider");
	free(qmp);
	qmp=NULL;
	qsd_device_free(dev);
	dev=NULL;
out:
#undef QSD_NODE
	free(qmp);
	free(q);
	qsd_device_free(dev);
	free(blob);
}

static const qsd_soc*qsd_soc_by_name(const char*name){
	for(unsigned index=0;index<ARRAY_SIZE(qsd_socs);index++)
		if(!strcmp(qsd_socs[index].name,name))return &qsd_socs[index];
	return NULL;
}

static void qsd_strict_file(qsd_context*ctx,const char*path,const qsd_soc*soc){
	file*handle=NULL;
	fdt tree=NULL;
	size_t length=0,done=0;
	unsigned counts[QSD_KINDS]={0};
	unsigned disabled=0;
	int depth=0,r;
	char what[128];
	if((r=file_open(NULL,&handle,path,FILE_READ))!=0){
		snprintf(what,sizeof(what),"strict device tree %s: %s",path,strerror(r));
		qsd_check(ctx,false,what);
		return;
	}
	if((r=file_get_size(handle,&length))!=0||length<sizeof(struct fdt_header)||
		length>4U*1024U*1024U){
		snprintf(what,sizeof(what),"strict device tree %s has invalid size",path);
		qsd_check(ctx,false,what);
		goto out;
	}
	if(!(tree=malloc(length))){
		qsd_check(ctx,false,"allocate strict device tree");
		goto out;
	}
	if((r=file_read(handle,tree,length,&done))!=0||done!=length||
		fdt_check_header(tree)||fdt_totalsize(tree)>length){
		snprintf(what,sizeof(what),"strict device tree %s does not parse",path);
		qsd_check(ctx,false,what);
		goto out;
	}
	for(int node=fdt_next_node(tree,-1,&depth);node>=0;
		node=fdt_next_node(tree,node,&depth)){
		of_match*match=NULL;
		const driver*driver=qsd_fallback_driver(tree,node,&match);
		qsd_kind kind=qsd_kind_of_node(tree,node,driver);
		bool enabled,fallback_enabled;
		if(kind==QSD_KINDS)continue;
		counts[kind]++;
		enabled=fdt_is_enabled(tree,node);
		fallback_enabled=qsd_effectively_enabled(tree,node);
		if(!fallback_enabled)disabled++;
		if(enabled){
			snprintf(what,sizeof(what),"%s: enabled %s cannot bind",path,
				qsd_kind_name(kind));
			qsd_check(ctx,driver_find_by_node(tree,node,NULL)!=NULL,what);
		}else{
			snprintf(what,sizeof(what),"%s: disabled %s must not bind",path,
				qsd_kind_name(kind));
			qsd_check(ctx,driver_find_by_node(tree,node,NULL)==NULL,what);
		}
		if(kind==QSD_HOST&&soc->host_compatible){
			snprintf(what,sizeof(what),"%s: UFS host include compatible %s",path,
				soc->host_compatible);
			qsd_check(ctx,qsd_first_compatible(tree,node,soc->host_compatible),what);
		}
		if(kind==QSD_SDHCI&&soc->sdhci_compatible){
			snprintf(what,sizeof(what),"%s: SDHCI include compatible %s",path,
				soc->sdhci_compatible);
			qsd_check(ctx,qsd_first_compatible(tree,node,soc->sdhci_compatible),what);
		}
		of_node path_node={.fdt=&tree,.node=node};
		if(of_node_full_name(&path_node,what,sizeof(what))<0)
			snprintf(what,sizeof(what),"%s:%s",path,qsd_kind_name(kind));
		qsd_check_resources(ctx,what,tree,node,kind,driver,match);
	}
	snprintf(what,sizeof(what),"%s: expected UFS host count",soc->name);
	qsd_check(ctx,counts[QSD_HOST]==soc->host,what);
	snprintf(what,sizeof(what),"%s: expected QMP PHY count",soc->name);
	qsd_check(ctx,counts[QSD_PHY]==soc->phy,what);
	snprintf(what,sizeof(what),"%s: expected SDHCI count",soc->name);
	qsd_check(ctx,counts[QSD_SDHCI]==soc->sdhci,what);
	snprintf(what,sizeof(what),"%s: expected ICE count",soc->name);
	qsd_check(ctx,counts[QSD_ICE]==soc->ice,what);
	log_debug("%s: strict DT host=%u PHY=%u SDHCI=%u ICE=%u disabled=%u",
		soc->name,counts[QSD_HOST],counts[QSD_PHY],counts[QSD_SDHCI],
		counts[QSD_ICE],disabled);
out:
	file_close(handle);
	free(tree);
}

static void qsd_strict(qsd_context*ctx){
	char path[160],name[64];
	const char*base,*slash,*suffix;
	size_t length;
	if(!qsd_dt_path[0])return;
	suffix=strrchr(qsd_dt_path,'.');
	if(suffix&&!strcmp(suffix,".dtb")){
		slash=strrchr(qsd_dt_path,'/');
		base=slash?slash+1:qsd_dt_path;
		length=(size_t)(suffix-base);
		if(!length||length>=sizeof(name)){
			qsd_check(ctx,false,"strict device tree name is too long");
			return;
		}
		memcpy(name,base,length);
		name[length]=0;
		const qsd_soc*soc=qsd_soc_by_name(name);
		if(!soc)qsd_check(ctx,false,"strict device tree SoC is unknown");
		else qsd_strict_file(ctx,qsd_dt_path,soc);
		return;
	}
	for(unsigned index=0;index<ARRAY_SIZE(qsd_socs);index++){
		if(snprintf(path,sizeof(path),"%s/%s.dtb",qsd_dt_path,
			qsd_socs[index].name)>=(int)sizeof(path)){
			qsd_check(ctx,false,"strict device tree path is too long");
			return;
		}
		qsd_strict_file(ctx,path,&qsd_socs[index]);
	}
}

static int qcom_storage_dt_selftest(void){
	qsd_context ctx={0};
	qsd_synthetic(&ctx);
	qsd_strict(&ctx);
	log_info("qcom storage DT self test done: %u passed, %u failed",
		ctx.passed,ctx.failed);
	return ctx.failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_storage_dt,"qcom-storage-dt",
	"Qualcomm storage device-tree bindings",qcom_storage_dt_selftest,
	SELFTEST_DEFAULT);
