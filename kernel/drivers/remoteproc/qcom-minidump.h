#ifndef KERNEL_QCOM_MINIDUMP_H
#define KERNEL_QCOM_MINIDUMP_H

#include<kernel/remoteproc/remoteproc.h>

#define QCOM_MINIDUMP_SMEM_ID 602U
#define QCOM_MINIDUMP_REGION_VALID UINT32_C(0x56414c49)
#define QCOM_MINIDUMP_ENCRYPTION_DONE UINT32_C(0x444f4e45)
#define QCOM_MINIDUMP_ENABLED UINT32_C(0x454e424c)

typedef struct qcom_dump_memory{
	const void*mapped;
	uint64_t physical,device_address;
	size_t size;
	bool stopped,accessible;
}qcom_dump_memory;

typedef struct qcom_minidump_region{
	char name[16];
	uint32_t sequence,valid;
	uint64_t address,size;
}qcom_minidump_region;

typedef struct qcom_minidump_subsystem{
	uint32_t status,enabled,encryption_status,encryption_required,region_count;
	uint64_t regions_base __attribute__((aligned(8)));
}qcom_minidump_subsystem;

typedef struct qcom_minidump_toc{
	uint32_t status,revision,enabled;
	qcom_minidump_subsystem subsystems[];
}qcom_minidump_toc;

extern int qcom_dump_read_memory(
	const qcom_dump_memory*memory,bool physical,uint64_t address,void*out,size_t size
);
extern int qcom_register_dump_segments(
	remoteproc*rproc,const firmware*image,uint64_t device_address,size_t memory_size
);
extern int qcom_minidump_capture(
	remoteproc*rproc,unsigned subsystem_id,const void*toc,size_t toc_size,
	const qcom_dump_memory*memory
);

#endif
