/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-graphics-acpi-test"
#include"../../drivers/gpu/adreno/exec.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi-dt.h>
#include<kernel/tests/selftest.h>

/* The trigger the graphics device's interrupts are published with. */
extern const driver_acpi_ops qcom_mdss_acpi;

#define SPI_BASE 32U
#define MDSS_SPI 83U
#define GPU_SPI 300U
#define GMU_SPI 304U

static unsigned passed,failed;

static void check(bool good,const char*what){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static int engine(void*tree,int soc,const char*name,const char*compatible,const char*generic,uint32_t base,uint32_t spi){
	const fdt32_t reg[]={cpu_to_fdt32(base),cpu_to_fdt32(0x1000)};
	const fdt32_t interrupts[]={cpu_to_fdt32(0),cpu_to_fdt32(spi),cpu_to_fdt32(4)};
	int node=fdt_add_subnode(tree,soc,name);
	if(node<0||fdt_setprop_string(tree,node,"compatible",compatible)||
		(generic&&fdt_appendprop_string(tree,node,"compatible",generic)))return -1;
	return fdt_setprop(tree,node,"reg",reg,sizeof(reg))||
		fdt_setprop(tree,node,"interrupts",interrupts,sizeof(interrupts))?-1:0;
}

static int build(void*tree,size_t size,const char*gpu,uint32_t gmu_spi){
	int soc,node;
	if(fdt_create_empty_tree(tree,size)||fdt_setprop_u32(tree,0,"interrupt-parent",1U))return -1;
	if((soc=fdt_add_subnode(tree,0,"soc"))<0||fdt_setprop_u32(tree,soc,"#address-cells",1U)||
		fdt_setprop_u32(tree,soc,"#size-cells",1U)||fdt_setprop(tree,soc,"ranges",NULL,0))return -1;
	if((node=fdt_add_subnode(tree,soc,"interrupt-controller"))<0||
		fdt_setprop_string(tree,node,"compatible","arm,gic-v3")||fdt_setprop_u32(tree,node,"#interrupt-cells",3U)||
		fdt_setprop(tree,node,"interrupt-controller",NULL,0)||fdt_setprop_u32(tree,node,"phandle",1U))return -1;
	if(engine(tree,soc,"display","qcom,sm8750-mdss",NULL,0xae00000U,MDSS_SPI))return -1;
	if(engine(tree,soc,"gpu",gpu,"qcom,adreno",0x3d00000U,GPU_SPI))return -1;
	return engine(tree,soc,"gmu","qcom,adreno-gmu",NULL,0x3d6a000U,gmu_spi);
}

static bool interrupt(const aml_bytes*scope,uint32_t spi,uint8_t flags){
	aml_bytes wanted;
	const uint32_t gsi=SPI_BASE+spi;
	bool found;
	aml_bytes_init(&wanted);
	aml_gen_rd_interrupt(&wanted,AML_RD_INT_CONSUMER|flags,&gsi,1);
	found=!wanted.error&&scope->data&&memmem(scope->data,scope->size,wanted.data,wanted.size);
	aml_bytes_free(&wanted);
	return found;
}

static bool generate(const char*gpu,uint32_t gmu_spi,aml_bytes*scope){
	static uint64_t storage[512];
	acpi_dt_context*ctx=zalloc(sizeof(*ctx));
	aml_bytes_init(scope);
	if(!ctx||build(storage,sizeof(storage),gpu,gmu_spi)){free(ctx);return false;}
	ctx->fdt=storage;
	acpi_namespace_init(&ctx->namespace);
	qcom_mdss_acpi.dt_describe(scope,ctx,fdt_path_offset(storage,"/soc/display"),0);
	acpi_namespace_free(&ctx->namespace);
	free(ctx);
	return !scope->error&&scope->size>0;
}

/* The trigger follows what the GPU driver knows of the line, under both names a tree may use. */
static bool follows(const char*compatible,bool pulse){
	aml_bytes scope;
	bool good=generate(compatible,GMU_SPI,&scope)&&interrupt(&scope,GPU_SPI,pulse?AML_RD_INT_EDGE:0)&&
		!interrupt(&scope,GPU_SPI,pulse?0:AML_RD_INT_EDGE)&&interrupt(&scope,MDSS_SPI,0)&&interrupt(&scope,GMU_SPI,0);
	aml_bytes_free(&scope);
	if(!good)log_error("%s: the published triggers are wrong",compatible);
	return good;
}

static int qcom_graphics_acpi_selftest(void){
	aml_bytes scope;
	const char*pulsed=NULL;
	bool good=true,level=false;
	passed=failed=0;
	FOREACH_INITDATA(INITDATA_ADRENO_GPU,item){
		const adreno_info*info=item.data->value;
		bool pulse=info->backend&&info->backend->irq_pulse;
		if(!info->compatible)continue;
		if(pulse)pulsed=info->compatible;
		else level=true;
		if(!follows(info->compatible,pulse))good=false;
		if(info->binding&&info->binding->downstream_gpu&&!follows(info->binding->downstream_gpu,pulse))good=false;
	}
	check(pulsed&&level,"know GPUs with a pulse and GPUs with a level");
	check(good,"publish each GPU's line with the trigger its driver takes it with");
	bool built=pulsed&&generate(pulsed,GPU_SPI,&scope);
	check(built&&interrupt(&scope,GPU_SPI,0)&&!interrupt(&scope,GPU_SPI,AML_RD_INT_EDGE),
		"a line the GPU shares with the GMU stays a level");
	if(pulsed)aml_bytes_free(&scope);
	log_info("Qualcomm graphics ACPI self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_graphics_acpi,"qcom-graphics-acpi","Qualcomm graphics device interrupt triggers",
	qcom_graphics_acpi_selftest,SELFTEST_DEFAULT);
