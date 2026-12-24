/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Host checks of which owner the DT dispatcher picks for a node. */

#include"dispatch.c"
#include<stdio.h>

const uint8_t panel_embedded_data[] __attribute__((aligned(8)))={0};
const uint64_t panel_embedded_size=0;
const uint8_t machine_embedded_data[] __attribute__((aligned(8)))={0};
const uint64_t machine_embedded_size=0;

static void selftest_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){}

static const driver_acpi_ops hookless={.dt_order=ACPI_DT_KTZ8866};
static const driver_acpi_ops own_ops={.dt_order=ACPI_DT_KTZ8866,.dt_end=selftest_end};
static const driver_acpi_ops lent_ops={.dt_order=ACPI_DT_KTZ8866,.dt_end=selftest_end};

static const of_match own_matches[]={{"ktz,ktz8866",NULL},{NULL,NULL}};
static const of_match lent_matches[]={{"kinetic,ktz8866",NULL},{NULL,NULL}};
static const of_match generic_matches[]={{"i2c-backlight",NULL},{NULL,NULL}};
static const of_match bt_matches[]={{"qcom,peach-bt",NULL},{NULL,NULL}};
static const of_match bt_alias[]={{"qcom,wcn7860-bt",NULL},{NULL,NULL}};
static const of_match aw_matches[]={{"awinic,aw99706",NULL},{NULL,NULL}};
static const of_match probe_matches[]={{"awinic,aw99706",NULL},{"i2c-backlight",NULL},{NULL,NULL}};

typedef struct selftest_case{
	const char*name;
	const char*path;
	acpi_dt_owner owners[2];
	size_t count;
	const driver_acpi_ops*expected;
}selftest_case;

static const selftest_case cases[]={
	{"generic-probe-extra-compatible","/bus/lent-more@76",{{probe_matches,NULL,false},{aw_matches,&lent_ops,true}},2,&lent_ops},
	{"unaddressed-real-stops","/bus/bt@2a",{{bt_matches,NULL,false},{bt_alias,&lent_ops,true}},2,NULL},
	{"generic-probe-both-names","/bus/lent@76",{{probe_matches,NULL,false},{aw_matches,&lent_ops,true}},2,&lent_ops},
	{"generic-probe-11","/bus/lent@11",{{generic_matches,NULL,false},{lent_matches,&lent_ops,false}},2,&lent_ops},
	{"generic-probe-76","/bus/lent@76",{{generic_matches,NULL,false},{aw_matches,&lent_ops,true}},2,&lent_ops},
	{"generic-no-alias","/bus/elsewhere@2c",{{generic_matches,NULL,false},{aw_matches,&lent_ops,true}},2,NULL},
	{"generic-real-hook","/bus/lent@76",{{generic_matches,&own_ops,false},{aw_matches,&lent_ops,true}},2,&own_ops},
	{"lent-compatible-claims","/bus/lent@11",{{lent_matches,&lent_ops,false}},1,&lent_ops},
	{"own-hookless-stops","/bus/own@20",{{own_matches,&hookless,false},{lent_matches,&lent_ops,false}},2,NULL},
	{"own-describe-only-first","/bus/own@20",{{own_matches,&own_ops,true},{lent_matches,&lent_ops,false}},2,&own_ops},
	{"own-real-first","/bus/own@20",{{own_matches,&own_ops,true},{own_matches,&lent_ops,false}},2,&lent_ops},
	{"unknown-address-unclaimed","/bus/elsewhere@2c",{{lent_matches,&lent_ops,false}},1,NULL},
	{"unmatched-unclaimed","/bus/none@30",{{lent_matches,&lent_ops,false}},1,NULL},
};

static const char*ops_name(const driver_acpi_ops*ops){
	if(!ops)return "none";
	if(ops==&own_ops)return "own";
	if(ops==&lent_ops)return "lent";
	return "other";
}

static int reserve_mailbox(void*context,uint64_t*address){
	*address=*(uint64_t*)context;
	return 0;
}

static bool has_name(const aml_bytes*body,const char*name){
	size_t len=strlen(name);
	for(size_t i=0;i+len<=body->size;i++)
		if(!memcmp(body->data+i,name,len))return true;
	return false;
}

static bool glink_test(void*blob,const char*name,uint64_t page,bool ucsi,bool dp){
	acpi_dt_services services={.context=&page,.reserve_page=page?reserve_mailbox:NULL};
	acpi_dt_context context;
	if(acpi_dt_context_create(&context,blob,&services))return false;
	acpi_dt_run_drivers(&context);
	aml_bytes*body=&context.devices;
	bool pass=!body->error&&has_name(body,"QCOMF189")&&has_name(body,"QCOMF18A")&&
		has_name(body,"USBC000")==ucsi&&has_name(body,"USBN")==ucsi&&
		has_name(body,"CLFN000C")==dp&&has_name(body,"UPAN")==dp&&
		has_name(body,"GPAN")==dp&&has_name(body,"PACK")==dp;
	acpi_dt_context_destroy(&context);
	printf("%s glink-%s: ucsi=%d altmode=%d\n",pass?"PASS":"FAIL",name,ucsi,dp);
	return pass;
}

int main(int argc,char**argv){
	FILE*file;
	static uint8_t blob[65536];
	size_t size,failures=0;
	if(argc!=2||!(file=fopen(argv[1],"rb"))){
		fprintf(stderr,"usage: %s <dtb>\n",argv[0]);
		return 2;
	}
	size=fread(blob,1,sizeof(blob),file);
	fclose(file);
	if(!size||size==sizeof(blob)||fdt_check_header(blob)||acpi_dt_index_build(blob)){
		fprintf(stderr,"%s: not a usable tree\n",argv[1]);
		return 2;
	}
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		const selftest_case*test=cases+i;
		int node=fdt_path_offset(blob,test->path);
		const driver_acpi_ops*actual=node>=0?driver_for(blob,node,test->owners,test->count):NULL;
		bool pass=node>=0&&actual==test->expected;
		printf("%s %s: %s, expected %s\n",pass?"PASS":"FAIL",test->name,ops_name(actual),ops_name(test->expected));
		failures+=!pass;
	}
	acpi_dt_index_release();
	failures+=!glink_test(blob,"both",0x1000,true,true);
	failures+=!glink_test(blob,"no-mailbox",0,false,true);
	failures+=!glink_test(blob,"wide-mailbox",1ULL<<32,false,true);
	if(fdt_open_into(blob,blob,sizeof(blob)))return 2;
	int node=fdt_path_offset(blob,"/pmic-glink/altmode");
	if(node<0||fdt_setprop_string(blob,node,"status","disabled"))return 2;
	failures+=!glink_test(blob,"no-altmode",0x1000,true,false);
	node=fdt_path_offset(blob,"/pmic-glink/ucsi");
	if(node<0||fdt_setprop_string(blob,node,"status","disabled"))return 2;
	failures+=!glink_test(blob,"neither",0x1000,false,false);
	return failures?1:0;
}
