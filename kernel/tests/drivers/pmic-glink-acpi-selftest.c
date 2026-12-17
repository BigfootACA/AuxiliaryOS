/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "pmic-glink-acpi-test"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi-dt.h>
#include<kernel/tests/selftest.h>

/*
 * PMGK on an MCA board: a supported charge pump (SC8541) goes into _CRS as
 * before; any other pump (here sc8585_master) or none gives no pump I2C and
 * the buck-only _DSD marker; a non-MCA PMIC GLINK gets neither. Gauge (0x55)
 * and pump (0x6e) share one bus: the pump's I2C descriptor is the one whose
 * slave address 0x006e precedes the controller path.
 */
extern const driver_acpi_ops qcom_pmic_glink_acpi;

static const uint8_t dsd_uuid[16]={
	0x14,0xd8,0xff,0xda,0xba,0x6e,0x8c,0x4d,0x8a,0x91,0xbc,0x9b,0xbf,0x4a,0xa3,0x01,
};

static unsigned passed,failed;

static void check(bool good,const char*what){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static bool contains(const aml_bytes*aml,const void*needle,size_t n){
	if(!aml->data||aml->size<n)return false;
	for(size_t i=0;i+n<=aml->size;i++)if(!memcmp(aml->data+i,needle,n))return true;
	return false;
}

static bool has(const aml_bytes*aml,const char*text){
	return contains(aml,text,strlen(text));
}

static bool pump_i2c(const aml_bytes*aml){
	static const uint8_t pump[]={0x6e,0x00,'\\','_','S','B'};
	return contains(aml,pump,sizeof(pump));
}

static int build(void*tree,size_t size,const char*glink,const char*pump){
	int root,bus,node;
	if(fdt_create_empty_tree(tree,size))return -1;
	root=0;
	if((node=fdt_add_subnode(tree,root,"pmic-glink"))<0||fdt_setprop_string(tree,node,"compatible",glink))return -1;
	if((bus=fdt_add_subnode(tree,root,"i2c0"))<0)return -1;
	if((node=fdt_add_subnode(tree,bus,"gauge@55"))<0||fdt_setprop_string(tree,node,"compatible","ti,bq27z561")||
		fdt_setprop_u32(tree,node,"reg",0x55))return -1;
	if(pump&&((node=fdt_add_subnode(tree,bus,"pump@6e"))<0||fdt_setprop_string(tree,node,"compatible",pump)||
		fdt_setprop_u32(tree,node,"reg",0x6e)))return -1;
	return 0;
}

static bool generate(const char*glink,const char*pump,aml_bytes*scope){
	static uint64_t storage[256];
	acpi_dt_context*ctx=zalloc(sizeof(*ctx));
	int glink_node;
	aml_bytes_init(scope);
	if(!ctx||build(storage,sizeof(storage),glink,pump)){free(ctx);return false;}
	ctx->fdt=storage;
	acpi_namespace_init(&ctx->namespace);
	(void)acpi_namespace_record(&ctx->namespace,fdt_path_offset(storage,"/i2c0"),DSDT_SYSTEM_BUS,"I2C0");
	glink_node=fdt_path_offset(storage,"/pmic-glink");
	qcom_pmic_glink_acpi.dt_begin(scope,ctx);
	qcom_pmic_glink_acpi.dt_describe(scope,ctx,glink_node,0);
	qcom_pmic_glink_acpi.dt_end(scope,ctx,1);
	acpi_namespace_free(&ctx->namespace);
	free(ctx);
	return scope->size>0;
}

static int pmic_glink_acpi_selftest(void){
	aml_bytes scope;
	passed=failed=0;
	bool built=generate("xiaomi,mca-pmic-glink","southchip,sc8541",&scope);
	check(built&&has(&scope,"PMGK")&&pump_i2c(&scope)&&!has(&scope,"qcom,mca-mode"),
		"an MCA board with an SC8541 hands the pump I2C to PMGK and no marker");
	aml_bytes_free(&scope);
	built=generate("xiaomi,mca-pmic-glink","sc8585_master",&scope);
	check(built&&has(&scope,"PMGK")&&!pump_i2c(&scope)&&has(&scope,"qcom,mca-mode")&&has(&scope,"buck-only")&&
		contains(&scope,dsd_uuid,sizeof(dsd_uuid))&&has(&scope,"CLFN0007"),
		"an MCA board with another pump gets no pump I2C, the buck-only marker, and its gauge");
	aml_bytes_free(&scope);
	built=generate("xiaomi,mca-pmic-glink",NULL,&scope);
	check(built&&!pump_i2c(&scope)&&has(&scope,"buck-only"),"an MCA board without a pump is buck-only too");
	aml_bytes_free(&scope);
	built=generate("qcom,pmic-glink","southchip,sc8541",&scope);
	check(built&&has(&scope,"PMGK")&&!pump_i2c(&scope)&&!has(&scope,"qcom,mca-mode")&&!has(&scope,"CLFN0007"),
		"a non-MCA PMIC GLINK gets neither pump I2C nor the marker");
	aml_bytes_free(&scope);
	log_info("PMIC GLINK ACPI self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(pmic_glink_acpi,"pmic-glink-acpi","PMIC GLINK PMGK charge pump and buck-only marker",
	pmic_glink_acpi_selftest,SELFTEST_DEFAULT);
