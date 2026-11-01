#include"qcom-q6v5-pas.h"
#include"../qcom-minidump.h"

static qcom_dump_memory pas_dump_memory(qcom_pas*pas){
	return (qcom_dump_memory){
		.mapped=pas->mem_region,.physical=pas->mem_phys,
		.device_address=pas->mem_reloc,.size=pas->mem_size,
		.stopped=pas->dump_ready&&!pas->main_started&&!pas->dtb_started,
		.accessible=!pas->assigned_count&&!pas->pas_context.firmware_bridged&&
			!pas->dtb_context.firmware_bridged,
	};
}

int qcom_pas_dump_read(remoteproc*rproc,uint64_t address,void*out,size_t size){
	qcom_pas*pas=rproc?rproc->private:NULL;
	qcom_dump_memory memory;
	if(!pas)return EINVAL;
	memory=pas_dump_memory(pas);
	return qcom_dump_read_memory(&memory,false,address,out,size);
}

int qcom_pas_coredump(remoteproc*rproc){
	qcom_pas*pas=rproc?rproc->private:NULL;
	qcom_dump_memory memory;
	const void*toc;
	size_t size=0;
	if(!pas||!pas->desc)return EINVAL;
	memory=pas_dump_memory(pas);
	if(!memory.stopped||!memory.accessible)return EACCES;
	if(!pas->desc->minidump_id)return remoteproc_coredump_capture(rproc);
	toc=qcom_smem_get(QCOM_SMEM_HOST_ANY,QCOM_MINIDUMP_SMEM_ID,&size);
	return qcom_minidump_capture(rproc,pas->desc->minidump_id,toc,size,&memory);
}
