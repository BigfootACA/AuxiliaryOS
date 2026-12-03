/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Host checks of which owner the DT dispatcher picks for a node. */

#include"dispatch.c"
#include<stdio.h>

const uint8_t panel_embedded_data[] __attribute__((aligned(8)))={0};
const uint64_t panel_embedded_size=0;

static void selftest_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){}

static const driver_acpi_ops hookless={.dt_order=ACPI_DT_KTZ8866};
static const driver_acpi_ops own_ops={.dt_order=ACPI_DT_KTZ8866,.dt_end=selftest_end};
static const driver_acpi_ops lent_ops={.dt_order=ACPI_DT_KTZ8866,.dt_end=selftest_end};

static const of_match own_matches[]={{"ktz,ktz8866",NULL},{NULL,NULL}};
static const of_match lent_matches[]={{"kinetic,ktz8866",NULL},{NULL,NULL}};

typedef struct selftest_case{
	const char*name;
	const char*path;
	acpi_dt_owner owners[2];
	size_t count;
	const driver_acpi_ops*expected;
}selftest_case;

static const selftest_case cases[]={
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
	return failures?1:0;
}
