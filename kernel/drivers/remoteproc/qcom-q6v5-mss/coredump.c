#include"qcom-q6v5-mss.h"
#include"../qcom-minidump.h"

static qcom_dump_memory mss_dump_memory(qcom_mss*mss){
	uint64_t hlos=UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
	return (qcom_dump_memory){
		.mapped=mss->mpss_region,.physical=mss->mpss_phys,
		.device_address=mss->mpss_reloc,.size=mss->mpss_size,
		.stopped=mss->dump_ready&&!mss->mba_booted&&!mss->modem_authenticated&&
			!mss->reset_released,
		.accessible=mss->mpss_perm==hlos&&mss->mba_perm==hlos,
	};
}

int mss_dump_read(remoteproc*rproc,uint64_t address,void*out,size_t size){
	qcom_mss*mss=rproc?rproc->private:NULL;
	qcom_dump_memory memory;
	if(!mss)return EINVAL;
	memory=mss_dump_memory(mss);
	return qcom_dump_read_memory(&memory,false,address,out,size);
}

int mss_coredump(remoteproc*rproc){
	qcom_mss*mss=rproc?rproc->private:NULL;
	qcom_dump_memory memory;
	if(!mss)return EINVAL;
	memory=mss_dump_memory(mss);
	if(!memory.stopped||!memory.accessible)return EACCES;
	return remoteproc_coredump_capture(rproc);
}
