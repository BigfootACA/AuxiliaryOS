/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-scm-dload-test"
#include"../../drivers/soc/firmware/qcom-scm/scm-state.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/of-tree.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<smccc.h>
#include<libfdt.h>

typedef struct qcom_scm_dload_fixture{
	qcom_scm_test_transport transport;
	uint64_t calls[8][8];
	uint32_t tcsr;
	unsigned count;
	unsigned dload_count;
	unsigned sdi_count;
	int sdi_error;
	int boot_error;
	int read_error;
	int final_read_error;
	int write_error;
	unsigned final_read_failures;
	unsigned write_failures;
	unsigned boot_failures;
	bool final_read_once;
	bool write_once;
	bool boot_once;
	bool write_noop;
	unsigned read_count;
}qcom_scm_dload_fixture;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uint64_t qcom_scm_dload_smc_id(uint32_t service,uint32_t command){
	return ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_64,
		ARM_SMCCC_OWNER_SIP,QCOM_SCM_SMC_FNID(service,command));
}

static void qcom_scm_dload_smc(void*context,const uint64_t args[8],uint64_t result[4]){
	qcom_scm_dload_fixture*fixture=context;
	unsigned index=fixture->count++;
	memzero(result,sizeof(uint64_t)*4U);
	if(index<ARRAY_SIZE(fixture->calls))memcpy(fixture->calls[index],args,sizeof(fixture->calls[index]));
	if(args[0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_READ)){
		fixture->dload_count++;
		fixture->read_count++;
		if(fixture->read_error||
			(fixture->final_read_error&&fixture->read_count>1U&&
				(!fixture->final_read_once||fixture->final_read_failures))){
			result[0]=(uint64_t)(int64_t)(fixture->read_error?:fixture->final_read_error);
			if(fixture->final_read_once&&fixture->final_read_failures)
				fixture->final_read_failures--;
		}else result[1]=fixture->tcsr;
	}else if(args[0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_WRITE)){
		fixture->dload_count++;
		if(fixture->write_error&&
			(!fixture->write_once||fixture->write_failures)){
			result[0]=(uint64_t)(int64_t)fixture->write_error;
			if(fixture->write_once&&fixture->write_failures)fixture->write_failures--;
		}else if(!fixture->write_noop)fixture->tcsr=(uint32_t)args[3];
	}else if(args[0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_BOOT,
		QCOM_SCM_BOOT_SET_DLOAD_MODE)){
		fixture->dload_count++;
		if(fixture->boot_error&&
			(!fixture->boot_once||fixture->boot_failures)){
			result[0]=(uint64_t)(int64_t)fixture->boot_error;
			if(fixture->boot_once&&fixture->boot_failures)fixture->boot_failures--;
		}
	}else if((args[0]&0xffffU)==QCOM_SCM_SMC_FNID(QCOM_SCM_SVC_BOOT,QCOM_SCM_BOOT_SDI_CONFIG)){
		fixture->sdi_count++;
		result[0]=args[0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_BOOT,QCOM_SCM_BOOT_SDI_CONFIG)?
			(uint64_t)(int64_t)fixture->sdi_error:(uint64_t)(int64_t)QCOM_SCM_ERROR;
		result[1]=1;
	}else if((args[0]&0xff00U)==QCOM_SCM_SVC_PWR<<8){
		result[1]=0xfeedU;
	}
}

static void qcom_scm_dload_fixture_reset(qcom_scm_dload_fixture*fixture,uint32_t tcsr){
	memzero(fixture->calls,sizeof(fixture->calls));
	fixture->tcsr=tcsr,fixture->count=0;
	fixture->dload_count=fixture->sdi_count=0;
	fixture->sdi_error=fixture->boot_error=fixture->read_error=fixture->final_read_error=fixture->write_error=0;
	fixture->final_read_failures=fixture->write_failures=fixture->boot_failures=0;
	fixture->final_read_once=false;
	fixture->write_once=fixture->boot_once=false;
	fixture->read_count=0;
	fixture->write_noop=false;
	fixture->transport=(qcom_scm_test_transport){
		.context=fixture,.smc=qcom_scm_dload_smc,
	};
}

static bool qcom_scm_dload_parse_tests(void){
	static const struct{
		const char*value;
		uint32_t mode;
	}cases[]={
		{"off",QCOM_SCM_DLOAD_NODUMP},
		{"0",QCOM_SCM_DLOAD_NODUMP},
		{"N",QCOM_SCM_DLOAD_NODUMP},
		{"full",QCOM_SCM_DLOAD_FULLDUMP},
		{"on",QCOM_SCM_DLOAD_FULLDUMP},
		{"1",QCOM_SCM_DLOAD_FULLDUMP},
		{"Y",QCOM_SCM_DLOAD_FULLDUMP},
		{"false",QCOM_SCM_DLOAD_NODUMP},
		{"TRUE",QCOM_SCM_DLOAD_FULLDUMP},
		{"mini",QCOM_SCM_DLOAD_MINIDUMP},
		{"full,mini",QCOM_SCM_DLOAD_BOTHDUMP},
	};
	uint32_t mode;
	bool success=true;
	for(unsigned index=0;index<ARRAY_SIZE(cases);index++){
		mode=UINT32_MAX;
		if(qcom_scm_parse_download_mode(cases[index].value,&mode)||mode!=cases[index].mode){
			log_error("download mode value %s parsed as %u",cases[index].value,mode);
			success=false;
		}
	}
	if(qcom_scm_parse_download_mode("bogus",&mode)!=EINVAL||
		qcom_scm_parse_download_mode("fulljunk",&mode)!=EINVAL||
		qcom_scm_parse_download_mode("yesplease",&mode)!=EINVAL||
		qcom_scm_parse_download_mode("01",&mode)!=EINVAL||
		qcom_scm_parse_download_mode("",&mode)!=EINVAL||
		qcom_scm_parse_download_mode(NULL,&mode)!=EINVAL){
		log_error("invalid download mode values were accepted");
		success=false;
	}
	return check(success,"Linux download mode names and aliases");
}

static bool qcom_scm_dload_select_tests(void){
	static const struct{
		const char*line;
		qcom_scm_dload_source source;
		uint32_t mode;
	}cases[]={
		{"",QCOM_SCM_DLOAD_DEFAULT,QCOM_SCM_DLOAD_FULLDUMP},
		{"loglevel=6",QCOM_SCM_DLOAD_DEFAULT,QCOM_SCM_DLOAD_FULLDUMP},
		{"qcom_scm.download_mode=off",QCOM_SCM_DLOAD_EXPLICIT,QCOM_SCM_DLOAD_NODUMP},
		{"qcom_scm.download_mode=0",QCOM_SCM_DLOAD_EXPLICIT,QCOM_SCM_DLOAD_NODUMP},
		{"qcom_scm.download_mode=mini",QCOM_SCM_DLOAD_EXPLICIT,QCOM_SCM_DLOAD_MINIDUMP},
		{"x=1 qcom_scm.download_mode=FULL,MINI",QCOM_SCM_DLOAD_INVALID,QCOM_SCM_DLOAD_NODUMP},
		{"qcom_scm.download_mode=fulljunk",QCOM_SCM_DLOAD_INVALID,QCOM_SCM_DLOAD_NODUMP},
		{"qcom_scm.download_mode",QCOM_SCM_DLOAD_INVALID,QCOM_SCM_DLOAD_NODUMP},
		{"qcom_scm.download_mode=off qcom_scm.download_mode=off",QCOM_SCM_DLOAD_INVALID,QCOM_SCM_DLOAD_NODUMP},
		{"qcom_scm.download_mode=off qcom_scm.download_mode=full",QCOM_SCM_DLOAD_INVALID,QCOM_SCM_DLOAD_NODUMP},
		{"qcom_scm.download_mode_extra=full",QCOM_SCM_DLOAD_DEFAULT,QCOM_SCM_DLOAD_FULLDUMP},
	};
	bool success=true;
	for(unsigned index=0;index<ARRAY_SIZE(cases);index++){
		uint32_t mode=UINT32_MAX;
		qcom_scm_dload_source source=qcom_scm_select_download_mode(cases[index].line,&mode);
		if(source!=cases[index].source||mode!=cases[index].mode){
			log_error("download mode selection %s -> source %u mode %u",cases[index].line,
				source,mode);
			success=false;
		}
	}
	return check(success,"exact download mode command-line token selection");
}

static bool qcom_scm_dload_tcsr_tests(void){
	static const uint32_t modes[]={
		QCOM_SCM_DLOAD_NODUMP,QCOM_SCM_DLOAD_FULLDUMP,
		QCOM_SCM_DLOAD_MINIDUMP,QCOM_SCM_DLOAD_BOTHDUMP,
	};
	const uint64_t address=0x1fc19000U;
	qcom_scm_state scm={
		.dload_address=address,
		.convention=QCOM_SCM_CONVENTION_ARM_64,
	};
	qcom_scm_dload_fixture fixture={0};
	const uint32_t old=0x8000000fU;
	bool success=true;
	for(unsigned index=0;index<ARRAY_SIZE(modes);index++){
		uint32_t expected=(old&~QCOM_SCM_DLOAD_MASK)|(modes[index]<<4);
		int r;
		qcom_scm_dload_fixture_reset(&fixture,old);
		r=qcom_scm_set_download_mode_state_with_transport(&scm,modes[index],
			&fixture.transport,NULL);
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
		if(modes[index]){
			if(r!=EPERM||fixture.count){
				log_error("off-only TCSR mode %u returned %d with %u calls",
					modes[index],r,fixture.count);
				success=false;
			}
			continue;
		}
#endif
		if(r||
			fixture.count!=3U||fixture.tcsr!=expected||
			fixture.calls[0][0]!=qcom_scm_dload_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_READ)||
			fixture.calls[0][1]!=QCOM_SCM_ARGS(1)||fixture.calls[0][2]!=address||
			fixture.calls[1][0]!=qcom_scm_dload_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_WRITE)||
			fixture.calls[1][1]!=QCOM_SCM_ARGS(2)||fixture.calls[1][2]!=address||
			fixture.calls[1][3]!=expected||
			fixture.calls[2][0]!=qcom_scm_dload_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_READ)){
			log_error("TCSR mode %u wrote %#x, expected %#x",modes[index],fixture.tcsr,expected);
			success=false;
		}
	}
	qcom_scm_dload_fixture_reset(&fixture,old);
	fixture.write_error=QCOM_SCM_ERROR;
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_FULLDUMP,
		&fixture.transport,NULL)!=EPERM||fixture.count)
#else
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_FULLDUMP,
		&fixture.transport,NULL)!=EIO||fixture.count!=2U)
#endif
		success=false;
	qcom_scm_dload_fixture_reset(&fixture,old);
	fixture.final_read_error=QCOM_SCM_ERROR;
	{
		uint32_t bits=UINT32_MAX;
		int r=qcom_scm_set_download_mode_state_with_transport(&scm,
			QCOM_SCM_DLOAD_FULLDUMP,&fixture.transport,&bits);
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
		if(r!=EPERM||fixture.count||bits!=UINT32_MAX)
#else
		if(r!=EIO||fixture.count!=3U||bits!=UINT32_MAX)
#endif
			success=false;
	}
	qcom_scm_dload_fixture_reset(&fixture,old);
	fixture.write_noop=true;
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_FULLDUMP,
		&fixture.transport,NULL)!=EPERM||fixture.count||fixture.tcsr!=old)
#else
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_FULLDUMP,
		&fixture.transport,NULL)!=EIO||fixture.count!=3U||fixture.tcsr!=old)
#endif
		success=false;
	qcom_scm_dload_fixture_reset(&fixture,old);
	fixture.read_error=QCOM_SCM_ERROR;
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_FULLDUMP,
		&fixture.transport,NULL)!=EPERM||fixture.count)
#else
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_FULLDUMP,
		&fixture.transport,NULL)!=EIO||fixture.count!=1U)
#endif
		success=false;
	qcom_scm_dload_fixture_reset(&fixture,old);
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_BOTHDUMP,
		&fixture.transport,NULL)!=EPERM||fixture.count)
#else
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_BOTHDUMP,
		&fixture.transport,NULL)!=0)
#endif
		success=false;
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	if(qcom_scm_set_download_mode_state_with_transport(&scm,4U,&fixture.transport,NULL)!=EINVAL||
		fixture.count){
#else
	if(qcom_scm_set_download_mode_state_with_transport(&scm,4U,&fixture.transport,NULL)!=EINVAL||
		fixture.count!=3U){
#endif
		log_error("invalid mode sent IO: count %u",fixture.count);
		success=false;
	}
	return check(success,"TCSR read-modify-write for every mode without the BOOT service");
}

static void qcom_scm_dload_reg(fdt tree,int node,uint64_t base,uint64_t size){
	fdt32_t reg[]={
		cpu_to_fdt32((uint32_t)(base>>32)),cpu_to_fdt32((uint32_t)base),
		cpu_to_fdt32((uint32_t)(size>>32)),cpu_to_fdt32((uint32_t)size),
	};
	(void)fdt_setprop(tree,node,"reg",reg,sizeof(reg));
}

static bool qcom_scm_dload_dt_tests(void){
	uint8_t*blob=zalloc(65536);
	fdt tree;
	of_node scm_node;
	device dev={0};
	qcom_scm_state scm={0};
	fdt32_t tuple[]={cpu_to_fdt32(2),cpu_to_fdt32(0x19000)};
	fdt32_t ranges[]={
		cpu_to_fdt32(0),cpu_to_fdt32(0x10000000),
		cpu_to_fdt32(0),cpu_to_fdt32(0x80000000),
		cpu_to_fdt32(0),cpu_to_fdt32(0x01000000),
	};
	fdt32_t bad_tuple[]={cpu_to_fdt32(0),cpu_to_fdt32(0x19000)};
	fdt32_t extra_tuple[]={cpu_to_fdt32(2),cpu_to_fdt32(0x19000),cpu_to_fdt32(0)};
	fdt32_t zero_tuple[]={cpu_to_fdt32(3),cpu_to_fdt32(0)};
	int root,soc,tcsr,zero_tcsr,node;
	int dt_error;
	bool success=true;
	if(!blob)return check(false,"allocate a DT dload fixture");
	tree=blob;
	if(fdt_create_empty_tree(blob,65536)){
		free(blob);
		return check(false,"create a DT dload fixture");
	}
	root=fdt_path_offset(tree,"/");
	fdt_setprop_u32(tree,root,"#address-cells",2);
	fdt_setprop_u32(tree,root,"#size-cells",2);
	soc=fdt_add_subnode(tree,root,"soc");
	fdt_setprop_u32(tree,soc,"#address-cells",2);
	fdt_setprop_u32(tree,soc,"#size-cells",2);
	fdt_setprop(tree,soc,"ranges",ranges,sizeof(ranges));
	tcsr=fdt_add_subnode(tree,soc,"tcsr@10000000");
	fdt_setprop_u32(tree,tcsr,"phandle",2);
	fdt_setprop_string(tree,tcsr,"compatible","syscon");
	fdt_setprop_string(tree,tcsr,"status","okay");
	qcom_scm_dload_reg(tree,tcsr,0x10000000U,0x30000U);
	node=fdt_add_subnode(tree,root,"scm");
	fdt_setprop(tree,node,"qcom,dload-mode",tuple,sizeof(tuple));
	tcsr=fdt_node_offset_by_phandle(tree,2);
	/* The fixture uses the normal OF API with real node handles. */
	scm_node=(of_node){.fdt=&tree,.node=node};
	dev.of=scm_node;
	scm.dev=&dev;
	success&=check(!qcom_scm_find_dload_address(&scm)&&
		scm.dload_address==0x80019000U,
		"translate a valid TCSR tuple through a non-identity range");
	{
		qcom_scm_state probe={
			.dev=&dev,.convention=QCOM_SCM_CONVENTION_ARM_64,
			.dload_service_available=true,.reboot_registered=true,
		};
		qcom_scm_dload_fixture fixture={0};
		qcom_scm_find_dload_address(&probe);
		qcom_scm_dload_fixture_reset(&fixture,0x8000000fU);
		qcom_scm_probe_download_mode(&probe,
			"qcom_scm.download_mode=full",&fixture.transport);
		success&=check(probe.dload_address==0x80019000U&&
			fixture.count==3U&&
			fixture.calls[0][0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_READ)&&
			fixture.calls[1][0]==qcom_scm_dload_smc_id(
				QCOM_SCM_SVC_IO,QCOM_SCM_IO_WRITE)&&
			fixture.calls[2][0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_READ),
			"mainline tuple selects verified TCSR over BOOT fallback");
	}
	node=fdt_path_offset(tree,"/scm");
	fdt_setprop(tree,node,"qcom,dload-mode",extra_tuple,sizeof(extra_tuple));
	scm_node.node=node;dev.of=scm_node;
	success&=check(qcom_scm_find_dload_address(&scm)==EINVAL&&!
		scm.dload_address,"reject extra dload tuple cells");
	node=fdt_path_offset(tree,"/scm");
	fdt_setprop(tree,node,"qcom,dload-mode",tuple,sizeof(tuple));
	scm_node.node=node;dev.of=scm_node;
	{
		tcsr=fdt_node_offset_by_phandle(tree,2);
		int prop_error=fdt_setprop_inplace(tree,tcsr,"status","fail",sizeof("fail"));
		if(prop_error)log_error("failed to set disabled TCSR status: %d",prop_error);
	}
	dt_error=qcom_scm_find_dload_address(&scm);
	if(dt_error!=ENODEV)log_error("disabled TCSR returned %d",dt_error);
	success&=check(dt_error==ENODEV&&!
		scm.dload_address,"reject a disabled TCSR provider");
	{
		tcsr=fdt_node_offset_by_phandle(tree,2);
		int prop_error=fdt_setprop_inplace(tree,tcsr,"status","okay",sizeof("okay"));
		if(prop_error)log_error("failed to restore TCSR status: %d",prop_error);
	}
	{
		int prop_error=fdt_delprop(tree,tcsr,"reg");
		if(prop_error)log_error("failed to clear TCSR reg: %d",prop_error);
	}
	tcsr=fdt_node_offset_by_phandle(tree,2);
	node=fdt_path_offset(tree,"/scm");
	scm_node.node=node;dev.of=scm_node;
	dt_error=qcom_scm_find_dload_address(&scm);
	if(dt_error!=ENODEV)log_error("missing TCSR reg returned %d",dt_error);
	success&=check(dt_error==ENODEV&&!
		scm.dload_address,"reject a TCSR provider without reg");
	tcsr=fdt_path_offset(tree,"/soc/tcsr@10000000");
	qcom_scm_dload_reg(tree,tcsr,0x10000000U,0x30000U);
	node=fdt_path_offset(tree,"/scm");
	fdt_setprop(tree,node,"qcom,dload-mode",bad_tuple,sizeof(bad_tuple));
	scm_node.node=node;dev.of=scm_node;
	success&=check(qcom_scm_find_dload_address(&scm)==EINVAL&&!
		scm.dload_address,"reject a zero dload phandle");
	node=fdt_path_offset(tree,"/scm");
	fdt_setprop(tree,node,"qcom,dload-mode",tuple,sizeof(tuple));
	scm_node.node=node;dev.of=scm_node;
	tuple[1]=cpu_to_fdt32(0x19001);
	node=fdt_path_offset(tree,"/scm");
	fdt_setprop(tree,node,"qcom,dload-mode",tuple,sizeof(tuple));
	scm_node.node=node;dev.of=scm_node;
	success&=check(qcom_scm_find_dload_address(&scm)==ERANGE&&!
		scm.dload_address,"reject an unaligned dload register");
	zero_tcsr=fdt_add_subnode(tree,root,"zero-tcsr");
	fdt_setprop_u32(tree,zero_tcsr,"phandle",3);
	fdt_setprop_string(tree,zero_tcsr,"status","okay");
	qcom_scm_dload_reg(tree,zero_tcsr,0,0x30000U);
	fdt_setprop(tree,node,"qcom,dload-mode",zero_tuple,sizeof(zero_tuple));
	scm_node.node=node;dev.of=scm_node;
	dt_error=qcom_scm_find_dload_address(&scm);
	log_debug("zero translated fixture error=%d address=%#"FMT_H64,dt_error,scm.dload_address);
	success&=check(dt_error==ERANGE&&!
		scm.dload_address,"reject a translated zero dload address");
	{
		qcom_scm_state zero_probe={
			.dev=&dev,.convention=QCOM_SCM_CONVENTION_ARM_64,
			.dload_service_available=true,.reboot_registered=true,
		};
		qcom_scm_dload_fixture zero_fixture={0};
		qcom_scm_find_dload_address(&zero_probe);
		qcom_scm_dload_fixture_reset(&zero_fixture,0);
		qcom_scm_probe_download_mode(&zero_probe,
			"qcom_scm.download_mode=full",&zero_fixture.transport);
		success&=check(zero_probe.dload_dt_error==ERANGE&&
			zero_fixture.dload_count==0&&zero_fixture.sdi_count==0,
			"translated-zero probe blocks dload SMC with BOOT available");
	}
	node=fdt_path_offset(tree,"/scm");
	fdt_delprop(tree,node,"qcom,dload-mode");
	scm_node.node=node;dev.of=scm_node;
	dt_error=qcom_scm_find_dload_address(&scm);
	success&=check(!dt_error&&!
		scm.dload_address,"allow BOOT fallback only when the tuple is absent");
	{
		qcom_scm_state probe={
			.dev=&dev,.convention=QCOM_SCM_CONVENTION_ARM_64,
			.dload_service_available=true,.reboot_registered=true,
		};
		qcom_scm_dload_fixture fixture={0};
		fdt_setprop(tree,node,"qcom,dload-mode",extra_tuple,sizeof(extra_tuple));
		scm_node.node=node;dev.of=scm_node;
		dt_error=qcom_scm_find_dload_address(&probe);
		qcom_scm_dload_fixture_reset(&fixture,0);
		qcom_scm_probe_download_mode(&probe,
			"qcom_scm.download_mode=full",&fixture.transport);
		log_debug("malformed probe fixture error=%d state=%d calls=%u",
			dt_error,probe.dload_dt_error,fixture.count);
		success&=check(dt_error==EINVAL&&probe.dload_dt_error==EINVAL&&
			fixture.dload_count==0&&fixture.sdi_count==0,
			"malformed DT blocks BOOT fallback and dload IO");
		{
			kern_reboot_notify_data data={
				.mode=REBOOT_POWER_OFF,.data=&probe,
			};
			qcom_scm_reboot(&data);
			success&=check(fixture.dload_count==0&&fixture.sdi_count==0,
				"malformed DT keeps PRE clear away from firmware");
		}
		qcom_scm_shutdown_state(&probe,&fixture.transport);
		success&=check(fixture.dload_count==0&&fixture.sdi_count==0,
			"malformed DT keeps remove cleanup away from firmware");
		fdt_setprop(tree,node,"qcom,sdi-enabled",NULL,0);
		qcom_scm_dload_fixture_reset(&fixture,0);
		dt_error=qcom_scm_find_dload_address(&probe);
		qcom_scm_probe_download_mode(&probe,
			"qcom_scm.download_mode=full",&fixture.transport);
		success&=check(dt_error==EINVAL&&fixture.dload_count==0&&
			fixture.sdi_count==1,
			"malformed DT keeps independent SDI policy in probe");
		qcom_scm_shutdown_state(&probe,&fixture.transport);
		success&=check(fixture.dload_count==0&&fixture.sdi_count==2,
			"malformed DT keeps independent SDI policy in cleanup");
		fdt_delprop(tree,node,"qcom,sdi-enabled");
		qcom_scm_dload_fixture_reset(&fixture,0);
		dt_error=qcom_scm_find_dload_address(&probe);
		qcom_scm_probe_download_mode(&probe,
			"qcom_scm.download_mode=0",&fixture.transport);
		success&=check(dt_error==EINVAL&&probe.dload_requested==QCOM_SCM_DLOAD_NODUMP&&
			fixture.dload_count==0&&fixture.sdi_count==1,
			"malformed DT off policy disables independent SDI only");
		qcom_scm_shutdown_state(&probe,&fixture.transport);
		success&=check(fixture.dload_count==0&&fixture.sdi_count==2,
			"malformed DT off cleanup repeats only independent SDI");
	}
	free(blob);
	return check(success,"OF dload tuple validation");
}

static bool qcom_scm_dload_downstream_dt_tests(void){
	uint8_t*blob=zalloc(65536);
	fdt tree;
	device dev={0};
	qcom_scm_state scm={0};
	fdt32_t tuple[]={cpu_to_fdt32(2),cpu_to_fdt32(0x19000)};
	fdt32_t reg[]={cpu_to_fdt32(0x01fc0000),cpu_to_fdt32(0x30000)};
	int root,soc,tcsr,node;
	bool success=true;
	if(!blob)return check(false,"allocate downstream DT dload fixture");
	tree=blob;
	if(fdt_create_empty_tree(blob,65536)){
		free(blob);
		return check(false,"create downstream DT dload fixture");
	}
	root=fdt_path_offset(tree,"/");
	fdt_setprop_u32(tree,root,"#address-cells",1);
	fdt_setprop_u32(tree,root,"#size-cells",1);
	soc=fdt_add_subnode(tree,root,"soc");
	fdt_setprop_u32(tree,soc,"#address-cells",1);
	fdt_setprop_u32(tree,soc,"#size-cells",1);
	fdt_setprop(tree,soc,"ranges",NULL,0);
	tcsr=fdt_add_subnode(tree,soc,"tcsr@1fc0000");
	fdt_setprop_u32(tree,tcsr,"phandle",2);
	fdt_setprop_string(tree,tcsr,"compatible","syscon");
	fdt_setprop_string(tree,tcsr,"status","okay");
	fdt_setprop(tree,tcsr,"reg",reg,sizeof(reg));
	node=fdt_add_subnode(tree,root,"scm");
	fdt_setprop(tree,node,"qcom,dload-mode",tuple,sizeof(tuple));
	dev.of=(of_node){.fdt=&tree,.node=node};
	scm.dev=&dev;
	success&=check(!qcom_scm_find_dload_address(&scm)&&
		scm.dload_address==0x01fd9000U,
		"translate downstream one-cell TCSR tuple");
	{
		qcom_scm_state probe={
			.dev=&dev,.convention=QCOM_SCM_CONVENTION_ARM_64,
			.dload_service_available=true,.reboot_registered=true,
		};
		qcom_scm_dload_fixture fixture={0};
		qcom_scm_find_dload_address(&probe);
		qcom_scm_dload_fixture_reset(&fixture,0x8000000fU);
		qcom_scm_probe_download_mode(&probe,
			"qcom_scm.download_mode=full",&fixture.transport);
		success&=check(probe.dload_address==0x01fd9000U&&
			fixture.count==3U&&
			fixture.calls[0][0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_READ)&&
			fixture.calls[1][0]==qcom_scm_dload_smc_id(
				QCOM_SCM_SVC_IO,QCOM_SCM_IO_WRITE)&&
			fixture.calls[2][0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_IO,QCOM_SCM_IO_READ),
			"downstream tuple selects verified TCSR over BOOT fallback");
	}
	{
		static const char pshold_names[]="pshold\0tcsr-boot-misc-detect";
		fdt32_t pshold_reg[]={
			cpu_to_fdt32(0x004ab000),cpu_to_fdt32(0x1000),
			cpu_to_fdt32(0x01fd3000),cpu_to_fdt32(0x1000),
		};
		int pshold_soc=fdt_path_offset(tree,"/soc");
		int pshold=fdt_add_subnode(tree,pshold_soc,"qcom,pshold@4ab000");
		fdt_setprop_string(tree,pshold,"compatible","qcom,pshold");
		fdt_setprop_string(tree,pshold,"status","disabled");
		fdt_setprop(tree,pshold,"reg",pshold_reg,sizeof(pshold_reg));
		fdt_setprop(tree,pshold,"reg-names",pshold_names,sizeof(pshold_names));
		node=fdt_path_offset(tree,"/scm");
		fdt_delprop(tree,node,"qcom,dload-mode");
		dev.of=(of_node){.fdt=&tree,.node=node};
		scm=(qcom_scm_state){.dev=&dev};
		success&=check(!qcom_scm_find_dload_address(&scm)&&!scm.dload_address,
			"ignore disabled qcom,pshold fallback node");
		pshold=fdt_path_offset(tree,"/soc/qcom,pshold@4ab000");
		fdt_setprop_string(tree,pshold,"status","okay");
		node=fdt_path_offset(tree,"/scm");
		dev.of=(of_node){.fdt=&tree,.node=node};
		scm=(qcom_scm_state){.dev=&dev};
		success&=check(!qcom_scm_find_dload_address(&scm)&&
			scm.dload_address==0x01fd3000U,
			"resolve downstream tcsr-boot-misc-detect from qcom,pshold");
	}
	free(blob);
	return check(success,"downstream one-cell dload tuple validation");
}

static bool qcom_scm_dload_guard_tests(void){
	qcom_scm_state scm={
		.dload_address=0x1fc19000U,
		.convention=QCOM_SCM_CONVENTION_ARM_64,
		.reboot_registered=true,
	};
	qcom_scm_dload_fixture fixture={0};
	bool success=true;
	qcom_scm_dload_fixture_reset(&fixture,0x8000000fU);
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	success&=check(qcom_scm_set_download_mode_state_with_transport(&scm,
		QCOM_SCM_DLOAD_FULLDUMP,&fixture.transport,NULL)==EPERM&&fixture.count==0,
		"off-only setter rejects non-zero mode before SCM IO");
	qcom_scm_dload_fixture_reset(&fixture,0x8000000fU);
	qcom_scm_probe_download_mode(&scm,"",&fixture.transport);
	success&=check(fixture.dload_count==3U&&
		(fixture.tcsr&QCOM_SCM_DLOAD_MASK)==0&&scm.dload_panic_mode==0,
		"off-only probe clears rejected default before leaving it unarmed");
#else
	success&=check(!qcom_scm_set_download_mode_state_with_transport(&scm,
		QCOM_SCM_DLOAD_FULLDUMP,&fixture.transport,NULL)&&fixture.count==3U&&
		fixture.tcsr==0x8000001fU,
		"normal setter accepts non-zero mode with verified readback");
#endif
	return check(success,"download mode off-only guard behavior");
}

static bool qcom_scm_dload_cmdline_probe_tests(void){
	qcom_scm_state scm={
		.dload_address=0x1fc19000U,
		.convention=QCOM_SCM_CONVENTION_ARM_64,
		.reboot_registered=true,
	};
	qcom_scm_dload_fixture fixture={0};
	uint32_t expected_mode;
	qcom_scm_dload_source source;
	bool success=true;
	source=qcom_scm_select_download_mode(cmdline_get(),&expected_mode);
	qcom_scm_dload_fixture_reset(&fixture,0x8000000fU);
	qcom_scm_probe_download_mode(&scm,cmdline_get(),&fixture.transport);
	if(source==QCOM_SCM_DLOAD_INVALID)expected_mode=QCOM_SCM_DLOAD_NODUMP;
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	success&=check(fixture.dload_count==3U&&
		(fixture.tcsr&QCOM_SCM_DLOAD_MASK)==0,
		"off-only primary probe clears rejected non-zero policy");
#else
	success&=check(fixture.dload_count == 3U && fixture.tcsr ==
		((0x8000000fU&~QCOM_SCM_DLOAD_MASK)|(expected_mode<<4)),
		"primary probe applies the exact command-line policy");
#endif
	success&=check(fixture.sdi_count==(expected_mode==QCOM_SCM_DLOAD_NODUMP),
		"primary probe applies the matching independent SDI policy");
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	success&=check(scm.dload_source==source&&scm.dload_requested==expected_mode&&
		scm.dload_panic_mode==QCOM_SCM_DLOAD_NODUMP,
		"off-only primary probe records rejected mode without arming panic");
#else
	success&=check(scm.dload_source==source&&scm.dload_requested==expected_mode&&
		scm.dload_panic_mode==expected_mode,
		"primary probe records source and verified mode");
#endif
	log_debug("qcom-scm dload probe fixture source=%u requested=%u mode=%u tcsr=%#x calls=%u",
		source,scm.dload_requested,scm.dload_panic_mode,fixture.tcsr,fixture.count);
	return check(success,"command-line driven primary download mode probe");
}

static bool qcom_scm_dload_off_error_tests(void){
	qcom_scm_state scm={
		.dload_address=0x1fc19000U,
		.convention=QCOM_SCM_CONVENTION_ARM_64,
		.reboot_registered=true,
	};
	qcom_scm_dload_fixture fixture={0};
	bool success=true;
	qcom_scm_dload_fixture_reset(&fixture,0x8000002fU);
	fixture.write_error=QCOM_SCM_ERROR;
	fixture.write_once=true;
	fixture.write_failures=1U;
	qcom_scm_probe_download_mode(&scm,"qcom_scm.download_mode=0",
		&fixture.transport);
	success&=check(fixture.dload_count==5U&&
		(fixture.tcsr&QCOM_SCM_DLOAD_MASK)==0&&scm.dload_panic_mode==0,
		"explicit off write failure retries the same mechanism before leaving probe");
	qcom_scm_dload_fixture_reset(&fixture,0x8000002fU);
	fixture.final_read_error=QCOM_SCM_ERROR;
	fixture.final_read_once=true;
	fixture.final_read_failures=1U;
	qcom_scm_probe_download_mode(&scm,"qcom_scm.download_mode=0",
		&fixture.transport);
	success&=check(fixture.dload_count==6U&&
		(fixture.tcsr&QCOM_SCM_DLOAD_MASK)==0&&scm.dload_panic_mode==0,
		"explicit off final-read failure retries the same mechanism before leaving probe");
	{
		qcom_scm_state boot_scm={
			.dload_service_available=true,
			.convention=QCOM_SCM_CONVENTION_ARM_64,
			.reboot_registered=true,
		};
		qcom_scm_dload_fixture_reset(&fixture,0);
		fixture.boot_error=QCOM_SCM_ERROR;
		qcom_scm_probe_download_mode(&boot_scm,"qcom_scm.download_mode=0",
			&fixture.transport);
		success&=check(fixture.dload_count==2U&&fixture.sdi_count==1&&
			fixture.calls[0][0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_BOOT,
				QCOM_SCM_BOOT_SET_DLOAD_MODE)&&
			fixture.calls[1][0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_BOOT,
				QCOM_SCM_BOOT_SET_DLOAD_MODE),
			"explicit off BOOT failure retries BOOT without switching mechanisms");
	}
	return check(success,"explicit off error rollback and retry");
}

static bool qcom_scm_dload_fallback_tests(void){
	qcom_scm_state scm={
		.dload_service_available=true,
		.convention=QCOM_SCM_CONVENTION_ARM_64,
	};
	qcom_scm_dload_fixture fixture={0};
	bool success=true;
	qcom_scm_dload_fixture_reset(&fixture,0);
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_MINIDUMP,
		&fixture.transport,NULL)!=EPERM||fixture.count){
		log_error("off-only BOOT fallback accepted a non-zero mode");
		success=false;
	}
#else
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_MINIDUMP,&fixture.transport,NULL)||
		fixture.count!=1U||
		fixture.calls[0][0]!=qcom_scm_dload_smc_id(QCOM_SCM_SVC_BOOT,QCOM_SCM_BOOT_SET_DLOAD_MODE)||
		fixture.calls[0][1]!=QCOM_SCM_ARGS(2)||
		fixture.calls[0][2]!=QCOM_SCM_BOOT_SET_DLOAD_MODE||
		fixture.calls[0][3]!=QCOM_SCM_BOOT_SET_DLOAD_MODE){
		log_error("BOOT_SET_DLOAD_MODE used the wrong arguments");
		success=false;
	}
#endif
	qcom_scm_dload_fixture_reset(&fixture,0);
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_NODUMP,&fixture.transport,NULL)||
		fixture.count!=1U||fixture.calls[0][2]!=QCOM_SCM_BOOT_SET_DLOAD_MODE||
		fixture.calls[0][3]!=0U){
		log_error("BOOT_SET_DLOAD_MODE did not clear the mode");
		success=false;
	}
	return check(success,"BOOT_SET_DLOAD_MODE arguments match Linux");
}

static bool qcom_scm_dload_absent_tests(void){
	qcom_scm_state scm={.convention=QCOM_SCM_CONVENTION_ARM_64};
	qcom_scm_dload_fixture fixture={0};
	bool success=true;
	qcom_scm_dload_fixture_reset(&fixture,0);
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_NODUMP,&fixture.transport,NULL)||
		fixture.count){
		log_error("disabling without a mechanism touched firmware");
		success=false;
	}
	qcom_scm_dload_fixture_reset(&fixture,0);
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_BOTHDUMP,
		&fixture.transport,NULL)!=EPERM||fixture.count)
#else
	if(qcom_scm_set_download_mode_state_with_transport(&scm,QCOM_SCM_DLOAD_BOTHDUMP,
		&fixture.transport,NULL)!=EOPNOTSUPP||fixture.count)
#endif
		success=false;
	if(qcom_scm_set_download_mode_state_with_transport(NULL,QCOM_SCM_DLOAD_NODUMP,NULL,NULL)!=EINVAL)
		success=false;
	return check(success,"default is full and an absent mechanism is a no-op");
}

static bool qcom_scm_dload_notifier_tests(void){
	const uint64_t address=0x1fc19000U;
	qcom_scm_state scm={
		.dload_address=address,
		.convention=QCOM_SCM_CONVENTION_ARM_64,
	};
	qcom_scm_dload_fixture fixture={0};
	bool success=true;
	{
		qcom_scm_state unregistered={
			.dload_address=address,.convention=QCOM_SCM_CONVENTION_ARM_64,
			.reboot_registered=false,
		};
		qcom_scm_dload_fixture_reset(&fixture,0x8000000fU);
		qcom_scm_probe_download_mode(&unregistered,"",&fixture.transport);
		success&=check(fixture.tcsr==0x8000000fU&&
			unregistered.dload_panic_mode==0&&fixture.dload_count==3,
			"probe backstop forces off before PRE registration");
	}
	scm.dload_panic_mode=QCOM_SCM_DLOAD_MINIDUMP;
	qcom_scm_dload_fixture_reset(&fixture,0x8000000fU);
	qcom_scm_panic_state(&scm,&fixture.transport);
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
		success&=check(fixture.count==0U&&
			(fixture.tcsr&QCOM_SCM_DLOAD_MASK)==0,
			"off-only guard rejects panic reassert without IO");
#else
	if(fixture.count!=3U||fixture.tcsr!=0x8000002fU){
		log_error("panic did not re-assert minidump: count %u tcsr %#x",fixture.count,fixture.tcsr);
		success=false;
	}
#endif
	qcom_scm_dload_fixture_reset(&fixture,0x8000000fU);
	fixture.read_error=QCOM_SCM_ERROR;
	qcom_scm_panic_state(&scm,&fixture.transport);
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
		success&=check(fixture.count==0U,
			"off-only guard rejects panic read path before IO");
#else
	success&=check(fixture.count==1U,"panic reassert reports a failed read");
#endif
	{
		kern_reboot_notify_data data={
			.mode=REBOOT_REBOOT_WARM,
			.data=&scm,
			.flags=REBOOT_NOTIFY_WATCHDOG_BACKSTOP,
		};
		qcom_scm_dload_fixture_reset(&fixture,0x8000002fU);
		scm.dload_panic_mode=QCOM_SCM_DLOAD_MINIDUMP;
		qcom_scm_reboot(&data);
		success&=check(fixture.count==0U&&scm.dload_panic_mode==QCOM_SCM_DLOAD_MINIDUMP,
			"watchdog backstop preserves crash-dump state");
	}
	qcom_scm_dload_fixture_reset(&fixture,0x8000003fU);
	fixture.write_error=QCOM_SCM_ERROR;
	fixture.write_once=true;
	fixture.write_failures=1U;
	qcom_scm_shutdown_state(&scm,&fixture.transport);
	success&=check(fixture.dload_count==5U&&
		(fixture.tcsr&QCOM_SCM_DLOAD_MASK)==0&&fixture.sdi_count==1,
		"PRE retries a transient write failure and clears dump bits");
	qcom_scm_dload_fixture_reset(&fixture,0x8000003fU);
	fixture.final_read_error=QCOM_SCM_ERROR;
	fixture.final_read_once=true;
	fixture.final_read_failures=1U;
	qcom_scm_shutdown_state(&scm,&fixture.transport);
	success&=check(fixture.dload_count==6U&&
		(fixture.tcsr&QCOM_SCM_DLOAD_MASK)==0&&fixture.sdi_count==1,
		"PRE retries a transient readback failure and clears dump bits");
	qcom_scm_dload_fixture_reset(&fixture,0x8000003fU);
	qcom_scm_shutdown_state(&scm,&fixture.transport);
	success&=check(fixture.dload_count==3U&&
		(fixture.tcsr&QCOM_SCM_DLOAD_MASK)==0&&fixture.sdi_count==1,
		"clean shutdown clears both dump bits before the action");
	scm.dload_panic_mode=QCOM_SCM_DLOAD_NODUMP;
	return check(success,"panic re-asserts and clean shutdown clears the mode");
}

static int qcom_scm_dload_selftest(void){
	passed=failed=0;
	(void)qcom_scm_dload_parse_tests();
	(void)qcom_scm_dload_select_tests();
	(void)qcom_scm_dload_tcsr_tests();
	(void)qcom_scm_dload_dt_tests();
	(void)qcom_scm_dload_downstream_dt_tests();
	(void)qcom_scm_dload_cmdline_probe_tests();
	(void)qcom_scm_dload_off_error_tests();
	(void)qcom_scm_dload_guard_tests();
	(void)qcom_scm_dload_fallback_tests();
	(void)qcom_scm_dload_absent_tests();
	(void)qcom_scm_dload_notifier_tests();
	qcom_scm_state scm={.convention=QCOM_SCM_CONVENTION_ARM_64};
	qcom_scm_dload_fixture fixture={0};
	qcom_scm_dload_fixture_reset(&fixture,0);
	check(!qcom_scm_disable_sdi_state_with_transport(&scm,&fixture.transport)&&
		fixture.count==1&&fixture.calls[0][1]==QCOM_SCM_ARGS(2)&&
		fixture.calls[0][2]==1&&fixture.calls[0][3]==0,
		"disable secure watchdog debug through the atomic SDI firmware ABI");
	fixture.sdi_error=QCOM_SCM_ERROR;
	check(qcom_scm_disable_sdi_state_with_transport(&scm,&fixture.transport)==EIO,
		"propagate a rejected SDI disable request");
	qcom_scm_dload_fixture_reset(&fixture,0);
	check(!qcom_scm_power_call_state_with_transport(&scm,QCOM_SCM_PWR_DISABLE_PMIC_ARBITER,&fixture.transport)&&
		fixture.count==1&&fixture.calls[0][0]==qcom_scm_dload_smc_id(QCOM_SCM_SVC_PWR,QCOM_SCM_PWR_DISABLE_PMIC_ARBITER)&&
		fixture.calls[0][1]==QCOM_SCM_ARGS(1)&&!fixture.calls[0][2],
		"atomic PMIC arbiter shutdown uses transport status without a result payload");
	log_info("Qualcomm SCM download mode self test: %u passed, %u failed",
		passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_scm_dload,"qcom-scm-dload",
	"Qualcomm SCM download mode selection and notifier behavior",
	qcom_scm_dload_selftest,SELFTEST_DEFAULT);
