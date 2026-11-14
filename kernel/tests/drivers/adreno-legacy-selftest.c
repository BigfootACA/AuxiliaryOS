/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/gpu/adreno/platform.h"
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<stdio.h>

extern const void*qcom_cmd_db_test_snapshot(size_t*size);
extern bool qcom_cmd_db_test_restore(const void*owned,const void*database,size_t size);

static int arc_levels(void){
	static struct{
		uint8_t header[144],entries[3][24],aux[3][32];
	}db={.header={[0]=1U,[4]=0xdbU,[5]=0x30U,[6]=3U,[7]=0x0cU,
		[8]=1U,[12]=72U,[14]=3U,[16]=1U}};
	static const char*const names[]={"gfx.lvl","mx.lvl","cx.lvl"};
	static const uint16_t levels[3][16]={
		{0U,16U,48U,64U,128U,192U,256U,320U,384U,416U},
		{0U,16U,16U,256U,384U},
		{0U,16U,48U,64U,128U,192U,256U,384U},
	};
	adreno_dt_level table={.level=416U,.khz=710000U};
	adreno_level output[2];
	unsigned count;
	if(qcom_cmd_db_test_snapshot(NULL))return 0;
	const driver*drv=driver_find_by_id("qcom-cmd-db");
	if(!drv)return ENODEV;
	device*dev=device_create_by_driver(drv);
	if(!dev)return ENOMEM;
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		uint8_t*entry=db.entries[i];
		memcpy(entry,names[i],strlen(names[i]));
		entry[16]=i*16U;entry[18]=3U;entry[20]=32U;entry[22]=i*32U;
		for(unsigned j=0;j<ARRAY_SIZE(levels[i]);j++){
			db.aux[i][j*2U]=levels[i][j];db.aux[i][j*2U+1U]=levels[i][j]>>8;
		}
	}
	device_mem res={.base=(uintptr_t)&db,.real=(uintptr_t)&db,.length=sizeof(db)};
	dev->res=&res;
	int error=driver_call_probe(dev);
	if(error){free(dev->data);free(dev);return error;}
	error=adreno_levels(output,ARRAY_SIZE(output),&count,true,false,&table,1U);
	if(!error&&(count!=2U||output[1].vote!=0x01a00409U||output[1].dependency!=UINT32_MAX))error=EPROTO;
	if(!error&&adreno_levels(output,ARRAY_SIZE(output),&count,true,true,&table,1U)!=ERANGE)error=EPROTO;
	table.level=384U;
	if(!error)error=adreno_levels(output,ARRAY_SIZE(output),&count,true,true,&table,1U);
	if(!error&&(count!=2U||output[1].vote!=0x01800408U||output[1].dependency!=0x0fffc4ffU))error=EPROTO;
	if(!qcom_cmd_db_test_restore(&db,NULL,0U))return EBUSY;
	int remove=driver_call_remove(dev);
	if(!remove){free(dev->data);free(dev);}
	if(!error&&!remove)log_debug("Adreno ARC model: legacy GX416/MX384 accepted; Gen8 dependency preserved");
	return error?:remove;
}

static int cells(fdt tree,int node,const char*name,const uint32_t*values,unsigned count){
	fdt32_t data[16];
	if(count>ARRAY_SIZE(data))return -FDT_ERR_NOSPACE;
	for(unsigned i=0;i<count;i++)data[i]=cpu_to_fdt32(values[i]);
	return fdt_setprop(tree,node,name,data,count*sizeof(*data));
}
static int fixture(fdt tree){
	int node,parent,child;
	const uint32_t gpu_reg[]={0x5000000U,0x40000U};
	const uint32_t gmu_reg[]={0x506a000U,0x30000U,0xb200000U,0x300000U};
	const uint32_t vectors[]={26U,512U,0U,0U,26U,512U,0U,800U};
	const uint32_t gx[]={0U,257000000U,515000000U,710000000U};
	const uint32_t cx[]={0U,200000000U,500000000U};
	const uint32_t iommu[]={0x20U,5U};
	static const char names[]="kgsl_gmu_reg\0kgsl_gmu_pdc_reg";
	#define F(v) do{if((v)<0)return EINVAL;}while(0)
	#define C(n,v) F(fdt_setprop_u32(tree,node,n,v))
	#define S(n,v) F(fdt_setprop_string(tree,node,n,v))
	F(fdt_create_empty_tree(tree,16384));
	node=0;C("#address-cells",1U);C("#size-cells",1U);
	F(node=fdt_add_subnode(tree,0,"gpu"));
	S("compatible","qcom,kgsl-3d0");C("phandle",0x10U);C("qcom,chipid",0x06030001U);
	F(cells(tree,node,"reg",gpu_reg,ARRAY_SIZE(gpu_reg)));S("reg-names","kgsl_3d0_reg_memory");
	C("qcom,msm-bus,num-paths",1U);C("qcom,msm-bus,num-cases",2U);
	F(cells(tree,node,"qcom,msm-bus,vectors-KBps",vectors,ARRAY_SIZE(vectors)));
	F(parent=fdt_add_subnode(tree,node,"qcom,gpu-pwrlevels"));
	for(unsigned i=0;i<ARRAY_SIZE(gx);i++){
		char name[16];snprintf(name,sizeof(name),"level%u",i);
		F(node=fdt_add_subnode(tree,parent,name));C("qcom,gpu-freq",gx[i]);C("qcom,bus-freq",i?1U:0U);
	}
	F(node=fdt_add_subnode(tree,0,"gmu"));
	S("compatible","qcom,gpu-gmu");C("phandle",0x11U);
	F(cells(tree,node,"reg",gmu_reg,ARRAY_SIZE(gmu_reg)));F(fdt_setprop(tree,node,"reg-names",names,sizeof(names)));
	F(parent=fdt_add_subnode(tree,node,"qcom,gmu-pwrlevels"));
	for(unsigned i=0;i<ARRAY_SIZE(cx);i++){
		char name[16];snprintf(name,sizeof(name),"level%u",i);
		F(node=fdt_add_subnode(tree,parent,name));C("qcom,gmu-freq",cx[i]);
	}
	node=of_path_offset(tree,"/gmu");F(child=fdt_add_subnode(tree,node,"gmu_kernel"));node=child;
	S("compatible","qcom,smmu-gmu-kernel-cb");F(cells(tree,node,"iommus",iommu,ARRAY_SIZE(iommu)));
	F(node=fdt_add_subnode(tree,0,"smmu"));C("phandle",0x20U);C("#iommu-cells",1U);
	F(node=fdt_add_subnode(tree,0,"gfxcc"));
	S("compatible","qcom,gfxcc-sdm845-v2");C("qcom,gpu_cc_gx_gfx3d_clk_src-opp-handle",0x10U);
	F(node=fdt_add_subnode(tree,0,"gpucc"));
	S("compatible","qcom,gpucc-sdm845-v2");C("qcom,gpu_cc_gmu_clk_src-opp-handle",0x11U);
	F(node=fdt_add_subnode(tree,0,"zap"));S("compatible","qcom,pil-tz-generic");C("qcom,pas-id",13U);
	#undef S
	#undef C
	#undef F
	return 0;
}
static int external(void){
	file*source=NULL;
	void*data=NULL;
	size_t size=0;
	int error=file_open(NULL,&source,"/tests/adreno-legacy.dtb",FILE_READ);
	if(error==ENOENT)return 0;
	if(error)return error;
	error=file_read_all(source,&data,&size);file_unref(source);
	if(error)return error;
	fdt tree=data;
	adreno_dt_binding binding;
	adreno_dt_level gx[15],cx[3];
	unsigned ng,nc;
	uint32_t master,slave;
	if(size<sizeof(struct fdt_header)||fdt_check_header(tree)||fdt_totalsize(tree)>size){error=EINVAL;goto out;}
	of_node gpu={.fdt=&tree,.node=of_node_offset_by_compatible(tree,-1,"qcom,kgsl-3d0")},zap;
	if(gpu.node<0||(error=adreno_dt_parse(&gpu,&binding))||!binding.legacy){error=EINVAL;goto out;}
	if((error=adreno_dt_legacy_levels(&gpu,true,binding.info->legacy_gx,gx,ARRAY_SIZE(gx),&ng))||
		(error=adreno_dt_legacy_levels(&binding.gmu,false,binding.info->legacy_cx,cx,ARRAY_SIZE(cx),&nc))||
		(error=adreno_dt_legacy_bus(&gpu,&master,&slave))||(error=adreno_dt_legacy_zap(&gpu,&zap)))goto out;
	device gmu={.of=binding.gmu};of_node nodes[1];unsigned count;
	if((error=adreno_dt_gmu_iommu_sources(&gmu,nodes,ARRAY_SIZE(nodes),&count)))goto out;
	if(ng!=7U||nc!=2U||master!=26U||slave!=512U||gx[ng-1].khz!=710000U||gx[ng-1].level!=416U){error=EINVAL;goto out;}
	log_debug("Adreno legacy external DT: %u GX, %u CX levels, memory %u -> %u, PAS13",ng,nc,master,slave);
out:
	free(data);
	return error;
}
static int adreno_legacy_selftest(void){
	fdt tree=zalloc(16384);
	unsigned passed=0,failed=0,count=0;
	adreno_dt_binding binding;
	adreno_dt_level levels[4];
	of_node nodes[1],zap;
	uint32_t master,slave;
	#define check(c,s) do{if(c)passed++;else{failed++;log_error("FAIL: %s",s);}}while(0)
	#define require(c,s) do{check(c,s);if(!(c))goto out;}while(0)
	require(tree!=NULL,"allocate legacy Adreno DT fixture");
	int error=fixture(tree);
	require(!error,"construct original-style GPU and GMU bindings");
	of_node gpu={.fdt=&tree,.node=of_path_offset(tree,"/gpu")};
	check(!adreno_dt_parse(&gpu,&binding)&&binding.legacy&&binding.pdc.address==0xb280000U&&
		binding.pdc_seq.address==0xb480000U&&binding.rscc.address==0x508d000U,
		"derive legacy GMU, PDC and RSCC windows from the combined resource");
	device gmu={.of={.fdt=&tree,.node=of_path_offset(tree,"/gmu")}};
	check(!adreno_dt_gmu_check(&gmu.of),"validate the legacy GMU's supported GPU owner");
	check(!adreno_dt_gmu_iommu_sources(&gmu,nodes,ARRAY_SIZE(nodes),&count)&&count==1U&&
		nodes[0].node==of_path_offset(tree,"/gmu/gmu_kernel"),"select the GMU kernel context child");
	of_phandle_args args;
	check(!of_parse_phandle_with_fixed_args(&nodes[0],"iommus",1U,0,&args)&&args.args[0]==5U,
		"retain the stream ID from the GMU child binding");
	const adreno_info*info=adreno_info_lookup(0x06030001U);
	check(!adreno_dt_legacy_levels(&gpu,true,info->legacy_gx,levels,ARRAY_SIZE(levels),&count)&&
		count==3U&&levels[0].khz==257000U&&levels[0].level==64U&&levels[1].level==256U&&
		levels[2].level==416U&&levels[1].bandwidth==800U,
		"map frequency ceilings to sourced ARC levels and retire the off entry");
	check(!adreno_dt_legacy_levels(&gmu.of,false,info->legacy_cx,levels,ARRAY_SIZE(levels),&count)&&
		count==2U&&levels[0].level==48U&&levels[1].level==128U,"decode the separate GMU frequency table");
	check(!adreno_dt_legacy_bus(&gpu,&master,&slave)&&master==26U&&slave==512U,
		"retain firmware memory endpoint IDs");
	check(!adreno_dt_legacy_zap(&gpu,&zap)&&zap.node==of_path_offset(tree,"/zap"),
		"reuse the standalone PAS13 owner");
	check(adreno_dt_legacy_levels(&gpu,true,info->legacy_gx,levels,2U,&count)==E2BIG,
		"reject an undersized output table");
	int node=of_path_offset(tree,"/gpu/qcom,gpu-pwrlevels/level2");
	fdt_setprop_u32(tree,node,"qcom,gpu-freq",715000000U);
	check(adreno_dt_legacy_levels(&gpu,true,info->legacy_gx,levels,ARRAY_SIZE(levels),&count)==ERANGE,
		"reject rates above the sourced voltage ceilings");
	fdt_setprop_u32(tree,node,"qcom,gpu-freq",515000000U);
	node=of_path_offset(tree,"/gfxcc");
	fdt_setprop_u32(tree,node,"qcom,gpu_cc_gx_gfx3d_clk_src-opp-handle",0x11U);
	check(adreno_dt_legacy_levels(&gpu,true,info->legacy_gx,levels,ARRAY_SIZE(levels),&count)==ENOENT,
		"reject a clock table associated with another device");
	fdt_setprop_u32(tree,node,"qcom,gpu_cc_gx_gfx3d_clk_src-opp-handle",0x10U);
	fdt_setprop_u32(tree,gpu.node,"qcom,msm-bus,num-paths",2U);
	check(adreno_dt_legacy_bus(&gpu,&master,&slave)==EINVAL,"reject ambiguous multi-path memory vectors");
	fdt_setprop_u32(tree,gpu.node,"qcom,msm-bus,num-paths",1U);
	const uint32_t short_reg[]={0x506a000U,0x30000U,0xb200000U,0x200000U};
	cells(tree,gmu.of.node,"reg",short_reg,ARRAY_SIZE(short_reg));
	check(adreno_dt_parse(&gpu,&binding)==ERANGE,"reject a truncated combined PDC window");
	check(!external(),"parse the supplied original downstream DT when present");
	check(!arc_levels(),"legacy ARC votes accept GX levels above the MX ceiling without changing Gen8 dependencies");
out:
	free(tree);
	log_info("Adreno legacy binding self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(adreno_legacy,"adreno-legacy","Legacy Adreno resource bindings",adreno_legacy_selftest,SELFTEST_DEFAULT);
