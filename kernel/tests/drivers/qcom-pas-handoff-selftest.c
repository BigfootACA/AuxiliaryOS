/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-pas-handoff-test"
#include<kernel/tests/selftest.h>
#include"../../drivers/remoteproc/qcom-q6v5-pas/qcom-q6v5-pas.h"

#define PAS_HANDOFF_ASSIGN_MAX 8U

typedef struct pas_handoff_fixture{
	qcom_pas pas;
	device dev;
	unsigned assigns,shutdowns,stops;
	int assign_errors[PAS_HANDOFF_ASSIGN_MAX];
	uint64_t assign_source[PAS_HANDOFF_ASSIGN_MAX];
	uint64_t assign_dest[PAS_HANDOFF_ASSIGN_MAX];
	uint64_t assign_phys[PAS_HANDOFF_ASSIGN_MAX];
	size_t assign_size[PAS_HANDOFF_ASSIGN_MAX];
	uint32_t last_shutdown;
	bool main_available;
	bool previous_running;
	int previous_left_error,previous_main_error,previous_dtb_error;
	unsigned previous_stops,previous_main_calls,previous_dtb_calls,previous_smem_calls;
	size_t unmap_results[4];
	unsigned unmap_calls;
}pas_handoff_fixture;

static pas_handoff_fixture*pas_handoff_fixture_of(remoteproc*rproc){
	qcom_pas*pas=rproc?rproc->private:NULL;
	return pas?container_of(pas,pas_handoff_fixture,pas):NULL;
}

static int pas_handoff_request_firmware(remoteproc*rproc,const firmware**out,const char*name){
	pas_handoff_fixture*f=pas_handoff_fixture_of(rproc);
	firmware*fw;
	if(!f||strcmp(name,"pas-handoff-main-test.mdt")||!f->main_available)return ENOENT;
	if(!(fw=zalloc(sizeof(*fw))))return ENOMEM;
	fw->data=(const uint8_t*)"x",fw->size=1;
	*out=fw;
	return 0;
}

static int pas_handoff_assign(qcom_pas*pas,uint64_t physical,size_t size,
	uint64_t*owners,const qcom_scm_vmperm*perm,unsigned count){
	pas_handoff_fixture*f=container_of(pas,pas_handoff_fixture,pas);
	uint64_t dest=0;
	unsigned index;
	int r;
	if(f->assigns>=PAS_HANDOFF_ASSIGN_MAX)return EOVERFLOW;
	index=f->assigns++;
	for(unsigned i=0;i<count;i++)dest|=UINT64_C(1)<<perm[i].vmid;
	f->assign_source[index]=*owners;
	f->assign_dest[index]=dest;
	f->assign_phys[index]=physical;
	f->assign_size[index]=size;
	if((r=f->assign_errors[index])!=0)return r;
	*owners=dest;
	return 0;
}

static int pas_handoff_region(qcom_pas*pas,unsigned index,uint64_t*physical,size_t*size){
	(void)pas;
	*physical=UINT64_C(0x80000000)+(uint64_t)index*UINT64_C(0x100000);
	*size=(size_t)UINT64_C(0x100000);
	return 0;
}

static int pas_handoff_shutdown(qcom_pas*pas,uint32_t pas_id){
	pas_handoff_fixture*f=container_of(pas,pas_handoff_fixture,pas);
	f->shutdowns++;
	f->last_shutdown=pas_id;
	return 0;
}

static size_t pas_handoff_iommu_unmap(qcom_pas*pas,uint64_t physical,size_t size){
	pas_handoff_fixture*f=container_of(pas,pas_handoff_fixture,pas);
	unsigned index=f->unmap_calls++;
	(void)physical;
	return index<ARRAY_SIZE(f->unmap_results)&&f->unmap_results[index]?f->unmap_results[index]:size;
}

static int pas_handoff_stop(remoteproc*rproc){
	pas_handoff_fixture*f=pas_handoff_fixture_of(rproc);
	if(f)f->stops++;
	return qcom_pas_stop(rproc);
}

static bool pas_handoff_holds_resources(remoteproc*rproc){
	return qcom_pas_holds_resources(rproc);
}

static int pas_handoff_previous_left_running(qcom_pas*pas,bool*running){
	pas_handoff_fixture*f=container_of(pas,pas_handoff_fixture,pas);
	*running=f->previous_running;
	return f->previous_left_error;
}

static int pas_handoff_previous_stop(qcom_pas*pas){
	pas_handoff_fixture*f=container_of(pas,pas_handoff_fixture,pas);
	f->previous_stops++;
	return 0;
}

static int pas_handoff_previous_shutdown(qcom_pas*pas,unsigned pas_id){
	pas_handoff_fixture*f=container_of(pas,pas_handoff_fixture,pas);
	if(pas_id==pas->desc->dtb_pas_id){
		f->previous_dtb_calls++;
		return f->previous_dtb_calls==1U?f->previous_dtb_error:0;
	}
	f->previous_main_calls++;
	return f->previous_main_calls==1U?f->previous_main_error:0;
}

static int pas_handoff_previous_release_smem(qcom_pas*pas){
	pas_handoff_fixture*f=container_of(pas,pas_handoff_fixture,pas);
	f->previous_smem_calls++;
	return 0;
}

static const qcom_pas_previous_ops pas_handoff_previous_ops={
	.left_running=pas_handoff_previous_left_running,
	.stop=pas_handoff_previous_stop,
	.shutdown=pas_handoff_previous_shutdown,
	.release_smem=pas_handoff_previous_release_smem,
};

static const remoteproc_ops pas_handoff_ops={
	.request_firmware=pas_handoff_request_firmware,
	.load=qcom_pas_load,
	.start=qcom_pas_start,
	.stop=pas_handoff_stop,
	.unprepare=qcom_pas_release_metadata,
	.holds_resources=pas_handoff_holds_resources,
	.holds_only_kept_resources=qcom_pas_holds_only_kept_resources,
};

static const qcom_pas_data pas_handoff_desc={
	.pas_id=1,
	.dtb_pas_id=2,
	.dtb_firmware_name="pas-handoff-dtb-test.mdt",
	.region_assign_idx=2,
	.region_assign_count=1,
	.region_assign_shared=true,
	.region_assign_vmid=QCOM_SCM_VMID_CDSP,
};

static int pas_handoff_init(pas_handoff_fixture*f,const char*name,bool main_available){
	int r;
	memzero(f,sizeof(*f));
	strlcpy(f->dev.id,"pas-handoff-test",sizeof(f->dev.id));
	f->main_available=main_available;
	f->pas.dev=&f->dev;
	f->pas.desc=&pas_handoff_desc;
	f->pas.firmware_name="pas-handoff-main-test.mdt";
	f->pas.dtb_firmware_name=pas_handoff_desc.dtb_firmware_name;
	f->pas.mem_size=0x200000;
	f->pas.dtb_mem_size=0x100000;
	f->pas.mem_region=(void*)&f->dev;
	f->pas.dtb_mem_region=(void*)&f->pas;
	f->pas.previous_ops=&pas_handoff_previous_ops;
	f->pas.test_assign_mem=pas_handoff_assign;
	f->pas.test_region=pas_handoff_region;
	f->pas.test_shutdown=pas_handoff_shutdown;
	f->pas.test_iommu_unmap=pas_handoff_iommu_unmap;
	if((r=remoteproc_init(&f->pas.rproc,&f->dev,name,&pas_handoff_ops,
		f->pas.firmware_name,&f->pas,false))!=0)return r;
	return remoteproc_register(&f->pas.rproc);
}

static void pas_handoff_cleanup(pas_handoff_fixture*f){
	if(f->pas.rproc.registered)(void)remoteproc_unregister(&f->pas.rproc);
}

static int qcom_pas_handoff_selftest(void){
	pas_handoff_fixture*f=zalloc(sizeof(*f));
	unsigned passed=0,failed=0;
	const uint64_t hlos=UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
	const uint64_t cdsp=UINT64_C(1)<<QCOM_SCM_VMID_CDSP;
	int r;
	if(!f)return ENOMEM;
	#define check(c,s) do{if(c)passed++;else{failed++;log_error("FAIL: %s",s);}}while(0)
	if((r=pas_handoff_init(f,"pas-handoff-assigned",true))!=0){
		check(false,"initialize an assigned PAS handoff fixture");
		goto out;
	}
	r=remoteproc_boot(&f->pas.rproc);
	check(r==ENOENT&&remoteproc_get_state(&f->pas.rproc)==REMOTEPROC_FAILED,
		"a PAS load failing after assignment leaves the remote failed");
	check(f->pas.assigned_count==1U&&f->assigns==1U&&
		f->assign_source[0]==hlos&&f->assign_dest[0]==(hlos|cdsp)&&
		f->assign_phys[0]==UINT64_C(0x80200000)&&f->assign_size[0]==0x100000,
		"the failed load keeps one shared SCM assignment");
	check(f->stops==0U&&f->shutdowns==0U&&!f->pas.main_started&&!f->pas.dtb_started,
		"the failed load never authenticates the remote");
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(!r&&f->stops==1U&&f->assigns==2U&&!f->pas.assigned_count,
		"handoff releases the failed remote's SCM assignment once");
	check(f->assign_source[1]==(hlos|cdsp)&&f->assign_dest[1]==hlos&&
		f->assign_phys[1]==UINT64_C(0x80200000)&&f->assign_size[1]==0x100000&&
		f->shutdowns==0U,
		"handoff returns the shared region to HLOS without an auth stop");
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(!r&&f->stops==1U&&f->assigns==2U,
		"a second handoff does not repeat the SCM assignment change");
	pas_handoff_cleanup(f);
	if((r=pas_handoff_init(f,"pas-handoff-empty",false))!=0){
		check(false,"initialize an empty PAS handoff fixture");
		goto out;
	}
	r=remoteproc_boot(&f->pas.rproc);
	check(r==ENOENT&&remoteproc_get_state(&f->pas.rproc)==REMOTEPROC_FAILED,
		"a missing PAS firmware leaves the remote failed");
	check(f->assigns==0U&&!f->pas.assigned_count,
		"a failed firmware request holds no SCM assignment");
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(!r&&f->stops==0U&&f->assigns==0U&&f->shutdowns==0U,
		"handoff of a failed remote holding nothing makes no SCM call");
	pas_handoff_cleanup(f);
	if((r=pas_handoff_init(f,"pas-handoff-started",true))!=0){
		check(false,"initialize a started PAS handoff fixture");
		goto out;
	}
	f->pas.assigned_count=1U;
	f->pas.region_assign_phys[0]=UINT64_C(0x80200000);
	f->pas.region_assign_size[0]=0x100000;
	f->pas.region_assign_owners[0]=hlos|cdsp;
	f->pas.main_started=true;
	f->pas.rproc.state=REMOTEPROC_FAILED;
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(!r&&f->stops==1U&&f->shutdowns==1U&&f->last_shutdown==1U&&
		f->assigns==1U&&!f->pas.assigned_count&&!f->pas.main_started,
		"handoff auth-stops failed hardware that actually started");
	check(f->assign_source[0]==(hlos|cdsp)&&f->assign_dest[0]==hlos,
		"the started hardware region returns to HLOS after its PAS stop");
	pas_handoff_cleanup(f);
	if((r=pas_handoff_init(f,"pas-handoff-prev-probe",true))!=0){
		check(false,"initialize an unreadable previous PAS fixture");
		goto out;
	}
	f->previous_left_error=EIO;
	r=remoteproc_boot(&f->pas.rproc);
	check(r==EIO&&remoteproc_get_state(&f->pas.rproc)==REMOTEPROC_FAILED&&
		f->pas.previous_main_pending&&f->pas.previous_dtb_pending&&
		f->previous_main_calls==0U&&f->previous_dtb_calls==0U,
		"an unreadable previous PAS stays pending for fail-closed cleanup");
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(!r&&f->stops==1U&&f->previous_stops==0U&&
		f->previous_main_calls==1U&&f->previous_dtb_calls==1U&&f->previous_smem_calls==1U&&
		!f->pas.previous_main_pending&&!f->pas.previous_dtb_pending,
		"handoff shuts down a previous PAS whose ready state could not be read");
	pas_handoff_cleanup(f);
	if((r=pas_handoff_init(f,"pas-handoff-short-unmap",true))!=0){
		check(false,"initialize a short-unmap PAS handoff fixture");
		goto out;
	}
	f->pas.mem_iommu_mapped=true;
	f->pas.rproc.state=REMOTEPROC_FAILED;
	f->unmap_results[0]=0x1000;
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(r==EIO&&f->stops==1U&&f->unmap_calls==1U&&f->pas.mem_iommu_mapped&&
		qcom_pas_holds_resources(&f->pas.rproc),
		"a short unmap keeps the mapping held and fails handoff");
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(!r&&f->stops==2U&&f->unmap_calls==2U&&!f->pas.mem_iommu_mapped&&
		!qcom_pas_holds_resources(&f->pas.rproc),
		"a later handoff retries and completes the short unmap");
	pas_handoff_cleanup(f);
	if((r=pas_handoff_init(f,"pas-handoff-prev-main",true))!=0){
		check(false,"initialize a pending previous PAS fixture");
		goto out;
	}
	f->previous_running=true;
	f->previous_main_error=EIO;
	r=remoteproc_boot(&f->pas.rproc);
	check(r==EIO&&remoteproc_get_state(&f->pas.rproc)==REMOTEPROC_FAILED&&
		f->pas.previous_main_pending&&f->pas.previous_dtb_pending&&
		!f->pas.assigned_count&&f->assigns==0U&&
		f->previous_stops==1U&&f->previous_main_calls==1U,
		"a previous PAS shutdown failure stays pending before assignment");
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(!r&&f->stops==1U&&
		!f->pas.previous_main_pending&&!f->pas.previous_dtb_pending&&
		f->previous_main_calls==2U&&f->previous_dtb_calls==1U&&
		f->previous_smem_calls==1U&&f->previous_stops==1U&&
		f->assigns==0U&&!f->pas.assigned_count,
		"handoff stops pending previous PAS state without new SCM assignments");
	pas_handoff_cleanup(f);
	if((r=pas_handoff_init(f,"pas-handoff-prev-dtb",true))!=0){
		check(false,"initialize a pending previous DTB PAS fixture");
		goto out;
	}
	f->previous_running=true;
	f->previous_dtb_error=EBUSY;
	r=remoteproc_boot(&f->pas.rproc);
	check(r==EBUSY&&remoteproc_get_state(&f->pas.rproc)==REMOTEPROC_FAILED&&
		!f->pas.previous_main_pending&&f->pas.previous_dtb_pending&&
		!f->pas.assigned_count&&f->assigns==0U&&f->previous_dtb_calls==1U,
		"a pending previous DTB shutdown stays tracked before assignment");
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(!r&&f->stops==1U&&!f->pas.previous_dtb_pending&&
		f->previous_dtb_calls==2U&&f->assigns==0U&&!f->pas.assigned_count,
		"handoff retries a pending previous DTB shutdown once");
	pas_handoff_cleanup(f);
	if((r=pas_handoff_init(f,"pas-handoff-offline-prev",true))!=0){
		check(false,"initialize an offline pending PAS fixture");
		goto out;
	}
	f->pas.previous_main_pending=true;
	f->pas.previous_dtb_pending=true;
	f->previous_main_error=EIO;
	f->pas.rproc.state=REMOTEPROC_OFFLINE;
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(r==EIO&&f->stops==1U&&f->pas.previous_main_pending&&
		f->pas.previous_dtb_pending,
		"an offline remote blocks handoff when the previous PAS will not stop");
	pas_handoff_cleanup(f);
	if((r=pas_handoff_init(f,"pas-handoff-kept",true))!=0){
		check(false,"initialize a kept-region PAS handoff fixture");
		goto out;
	}
	f->assign_errors[0]=EINVAL;
	r=remoteproc_boot(&f->pas.rproc);
	check(r==ENOENT&&remoteproc_get_state(&f->pas.rproc)==REMOTEPROC_FAILED&&
		f->pas.assigned_count==1U&&f->pas.region_assign_kept[0]&&f->assigns==1U,
		"a TZ-refused shared assignment leaves a kept region tracked");
	f->assign_errors[1]=EIO;
	r=qcom_pas_unassign_memory(&f->pas);
	check(r==EIO&&f->assigns==2U&&f->pas.assigned_count==1U&&f->pas.region_assign_kept[0]&&
		qcom_pas_holds_resources(&f->pas.rproc),
		"a refused kept-region return stays held and returns the error");
	f->assign_errors[2]=EIO;
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(!r&&f->stops==1U&&f->assigns==3U&&f->pas.assigned_count==1U&&
		f->pas.region_assign_kept[0]&&qcom_pas_holds_resources(&f->pas.rproc),
		"handoff allows a stopped remote to retain a refused kept region");
	f->pas.rproc.state=REMOTEPROC_OFFLINE;
	f->assign_errors[3]=EIO;
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(!r&&f->stops==2U&&f->assigns==4U&&f->pas.assigned_count==1U&&
		f->pas.region_assign_kept[0],
		"an offline remote retries its retained kept region before handoff");
	f->pas.rproc.state=REMOTEPROC_FAILED;
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(!r&&f->stops==3U&&f->assigns==5U&&!f->pas.assigned_count&&
		!f->pas.region_assign_kept[0]&&!qcom_pas_holds_resources(&f->pas.rproc),
		"a later handoff returns the kept region once TZ accepts it");
	pas_handoff_cleanup(f);
	if((r=pas_handoff_init(f,"pas-handoff-non-kept",true))!=0){
		check(false,"initialize a non-kept PAS handoff fixture");
		goto out;
	}
	f->pas.assigned_count=1U;
	f->pas.region_assign_phys[0]=UINT64_C(0x80200000);
	f->pas.region_assign_size[0]=0x100000;
	f->pas.region_assign_owners[0]=hlos|cdsp;
	f->assign_errors[0]=EIO;
	f->pas.rproc.state=REMOTEPROC_OFFLINE;
	r=f->pas.rproc.handoff.offline(&f->pas.rproc.handoff);
	check(r==EIO&&f->stops==1U&&f->pas.assigned_count==1U&&
		!qcom_pas_holds_only_kept_resources(&f->pas.rproc),
		"an offline remote blocks handoff while a non-kept region remains");
	pas_handoff_cleanup(f);
out:
	free(f);
	log_info("Qualcomm PAS handoff self test: %u passed, %u failed",passed,failed);
	#undef check
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(qcom_pas_handoff,"qcom-pas-handoff",
	"Qualcomm PAS failed-boot handoff cleanup",qcom_pas_handoff_selftest,SELFTEST_DEFAULT);
