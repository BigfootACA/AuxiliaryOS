/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm UFS MCQ resource window and DMA validation. */
#include"../../drivers/storage/ufs/ufs-qcom/ufs-qcom.h"
#include<kernel/tests/selftest.h>

#define MCQ_TEST_TREE 4096
#define MCQ_TEST_REGS 0x1000
#define MCQ_TEST_WINDOW_STRIDE 0x200U
#define MCQ_TEST_MAX_WINDOWS 8U

static const driver mcq_test_driver={
	.id="ufs-mcq-test",.name="Qualcomm UFS MCQ test",.type=DRIVER_GENERIC,
};

typedef struct mcq_test{
	fdt tree;
	uint8_t tree_storage[MCQ_TEST_TREE];
	uint8_t registers[MCQ_TEST_REGS];
	uint8_t sq[QCOM_UFS_MCQ_DEPTH*sizeof(qcom_ufs_utrd)];
	uint8_t cq[QCOM_UFS_MCQ_DEPTH*sizeof(qcom_ufs_cqe)];
	uint8_t descriptors[QCOM_UFS_DESC_SIZE];
	uint8_t bounce[64];
	qcom_ufs q;
	unsigned passed,failed;
}mcq_test;

typedef struct mcq_window{
	uint32_t base;
	uint32_t length;
	const char*name;
}mcq_window;

static void mcq_check(mcq_test*t,bool ok,const char*what){
	if(ok)t->passed++;
	else t->failed++,log_error("FAIL: %s",what);
}

/*
 * Each reg window gets its own slice of the register buffer for MMIO
 * accesses, while ->real keeps the bus address used by the binding.
 */
static device* mcq_test_device(mcq_test*t,int node){
	device*dev=device_create_by_driver(&mcq_test_driver);
	device_mem**tail;
	uint64_t base,length;
	unsigned index;
	if(!dev)return NULL;
	dev->of=(of_node){.fdt=&t->tree,.node=node};
	tail=&dev->res;
	for(index=0;fdt_get_reg(t->tree,node,(int)index,&base,&length);index++){
		device_mem*resource=zalloc(sizeof(*resource));
		if(!resource||index>=MCQ_TEST_MAX_WINDOWS){
			free(resource);
			device_mem_free_all(dev);
			free(dev);
			return NULL;
		}
		resource->base=(uintptr_t)(t->registers+index*MCQ_TEST_WINDOW_STRIDE);
		resource->real=base,resource->length=length;
		*tail=resource,tail=&resource->next;
	}
	return dev;
}

static int mcq_test_add_node(mcq_test*t,const char*path,
			     const mcq_window*windows,unsigned count){
	static char names[MCQ_TEST_MAX_WINDOWS*16];
	fdt32_t cells[MCQ_TEST_MAX_WINDOWS*2];
	unsigned at=0;
	int node;
	if(count>MCQ_TEST_MAX_WINDOWS)return EINVAL;
	names[0]=0;
	for(unsigned i=0;i<count;i++){
		size_t length;
		cells[2*i]=cpu_to_fdt32(windows[i].base);
		cells[2*i+1]=cpu_to_fdt32(windows[i].length);
		if(!windows[i].name)continue;
		length=strlen(windows[i].name)+1U;
		if(at+length>sizeof(names))return EINVAL;
		memcpy(names+at,windows[i].name,length);
		at+=length;
	}
	if((node=fdt_add_subnode(t->tree,0,path))<0)return node;
	if(fdt_setprop_u32(t->tree,node,"#address-cells",1)||
	   fdt_setprop_u32(t->tree,node,"#size-cells",1)||
	   fdt_setprop(t->tree,node,"reg",cells,count*2*sizeof(uint32_t)))
		return EINVAL;
	if(at&&fdt_setprop(t->tree,node,"reg-names",names,at))
		return EINVAL;
	return node;
}

static void mcq_test_reset(mcq_test*t,unsigned capabilities){
	memzero(t->registers,sizeof(t->registers));
	memzero(t->sq,sizeof(t->sq));
	memzero(t->cq,sizeof(t->cq));
	t->q=(qcom_ufs){
		.base=t->registers,
		.length=sizeof(t->registers),
		.physical=0x10000000U,
		.capabilities=capabilities,
		.mcq_sq=(qcom_ufs_utrd*)t->sq,
		.mcq_sq_dma=0x400000U,
		.mcq_cq=(qcom_ufs_cqe*)t->cq,
		.mcq_cq_dma=0x401000U,
		.hci_version=UFS_HCI_VERSION_20,
	};
}

static void mcq_test_in_register_windows(mcq_test*t){
	mcq_test_reset(t,UFS_CAP_MCQ);
	qcom_ufs_write(&t->q,UFS_REG_MCQ_CAPABILITIES,2U<<16);
	qcom_ufs_write(&t->q,2U*0x200U+UFS_MCQ_REG_SQDAO,0x500U);
	qcom_ufs_write(&t->q,2U*0x200U+UFS_MCQ_REG_SQISAO,0x540U);
	qcom_ufs_write(&t->q,2U*0x200U+UFS_MCQ_REG_CQDAO,0x580U);
	qcom_ufs_write(&t->q,2U*0x200U+UFS_MCQ_REG_CQISAO,0x5c0U);
}

static int mcq_test_tree(mcq_test*t,const mcq_window*windows,unsigned count){
	t->tree=t->tree_storage;
	if(fdt_create_empty_tree(t->tree,sizeof(t->tree_storage))||
	   fdt_setprop_u32(t->tree,0,"#address-cells",1)||
	   fdt_setprop_u32(t->tree,0,"#size-cells",1))
		return EINVAL;
	return mcq_test_add_node(t,"ufs@10000000",windows,count);
}

static void mcq_test_register_windows(mcq_test*t){
	mcq_test_in_register_windows(t);
	mcq_check(t,!qcom_ufs_setup_mcq(&t->q)&&t->q.mcq_enabled&&
		  t->q.mcq_regions[QCOM_UFS_MCQ_CONFIG].offset==0x400U&&
		  t->q.mcq_regions[QCOM_UFS_MCQ_SQD].offset==0x500U&&
		  t->q.mcq_regions[QCOM_UFS_MCQ_CQIS].offset==0x5c0U&&
		  t->q.mcq_depth==QCOM_UFS_MCQ_DEPTH,
		  "MCQ windows inside the controller register span are accepted");
	mcq_check(t,qcom_ufs_setup_mcq(&t->q)==EBUSY,
		  "an enabled single queue is not reconfigured underneath DMA");
	t->q.mcq_enabled=false;
	qcom_ufs_release_mcq(&t->q);

	mcq_test_in_register_windows(t);
	qcom_ufs_write(&t->q,2U*0x200U+UFS_MCQ_REG_SQDAO,0x504U);
	qcom_ufs_write(&t->q,2U*0x200U+UFS_MCQ_REG_SQISAO,0x500U);
	mcq_check(t,qcom_ufs_setup_mcq(&t->q)==ERANGE&&!t->q.mcq_enabled,
		  "overlapping MCQ windows are rejected");

	mcq_test_in_register_windows(t);
	qcom_ufs_write(&t->q,2U*0x200U+UFS_MCQ_REG_CQDAO,0x1000U);
	mcq_check(t,qcom_ufs_setup_mcq(&t->q)==ERANGE&&!t->q.mcq_enabled,
		  "an MCQ window past the register span is rejected");

	mcq_test_in_register_windows(t);
	qcom_ufs_write(&t->q,2U*0x200U+UFS_MCQ_REG_CQDAO,0x582U);
	mcq_check(t,qcom_ufs_setup_mcq(&t->q)==ERANGE&&!t->q.mcq_enabled,
		  "a misaligned MCQ window is rejected");

	mcq_test_in_register_windows(t);
	t->q.mcq_sq_dma=0x400001U;
	mcq_check(t,qcom_ufs_setup_mcq(&t->q)==EINVAL&&!t->q.mcq_enabled,
		  "an unaligned submission queue base is rejected");

	mcq_test_in_register_windows(t);
	t->q.mcq_sq_dma=UINT64_MAX-127U;
	mcq_check(t,qcom_ufs_setup_mcq(&t->q)==EOVERFLOW&&!t->q.mcq_enabled,
		  "a wrapping submission queue address is rejected");

	mcq_test_in_register_windows(t);
	t->q.mcq_sq_dma=0x100000000ULL;
	mcq_check(t,qcom_ufs_setup_mcq(&t->q)==EOVERFLOW&&!t->q.mcq_enabled,
		  "a 32-bit host rejects a submission queue above 4 GiB");

	mcq_test_in_register_windows(t);
	t->q.capabilities|=UFS_CAP_64_ADDRESSING;
	t->q.mcq_sq_dma=0x100000000ULL;
	mcq_check(t,!qcom_ufs_setup_mcq(&t->q)&&
		  qcom_ufs_mcq_read(&t->q,QCOM_UFS_MCQ_CONFIG,
				    UFS_MCQ_REG_SQLBA)==0U&&
		  qcom_ufs_mcq_read(&t->q,QCOM_UFS_MCQ_CONFIG,
				    UFS_MCQ_REG_SQUBA)==1U,
		  "a 64-bit host programs the high submission queue base");
	t->q.mcq_enabled=false;
	qcom_ufs_release_mcq(&t->q);
}

static void mcq_test_named_windows(mcq_test*t){
	static const mcq_window small_mcq[]={
		{0x10000000U,MCQ_TEST_REGS,"std"},
		{0x10000400U,0x20U,"mcq"},
	};
	static const mcq_window full[]={
		{0x10000000U,MCQ_TEST_REGS,"std"},
		{0x10000400U,0x40U,"mcq"},
		{0x10002000U,0x100U,"mcq_sqd"},
		{0x10002100U,0xcU,"mcq_sqis"},
		{0x10002200U,0x100U,"mcq_cqd"},
		{0x10002300U,0xcU,"mcq_cqis"},
	};
	device*dev;
	int node;

	if((node=mcq_test_tree(t,full,6))<0||
	   !(dev=mcq_test_device(t,node))){
		mcq_check(t,false,"build the named MCQ window tree");
		return;
	}
	mcq_test_reset(t,UFS_CAP_MCQ);
	t->q.dev=dev;
	/* The named window starts at the second register slice. */
	t->q.mcq_regions[QCOM_UFS_MCQ_CONFIG]=(struct qcom_ufs_mcq_region){
		.base=t->registers+MCQ_TEST_WINDOW_STRIDE,
		.length=QCOM_UFS_MCQ_QCFG_SIZE,
		.offset=0x400U,
	};
	qcom_ufs_write(&t->q,UFS_REG_MCQ_CAPABILITIES,2U<<16);
	qcom_ufs_mcq_write(&t->q,QCOM_UFS_MCQ_CONFIG,UFS_MCQ_REG_SQDAO,0x2000U);
	qcom_ufs_mcq_write(&t->q,QCOM_UFS_MCQ_CONFIG,UFS_MCQ_REG_SQISAO,0x2100U);
	qcom_ufs_mcq_write(&t->q,QCOM_UFS_MCQ_CONFIG,UFS_MCQ_REG_CQDAO,0x2200U);
	qcom_ufs_mcq_write(&t->q,QCOM_UFS_MCQ_CONFIG,UFS_MCQ_REG_CQISAO,0x2300U);
	mcq_check(t,!qcom_ufs_setup_mcq(&t->q)&&t->q.mcq_enabled&&
		  t->q.mcq_regions[QCOM_UFS_MCQ_CONFIG].offset==0x400U&&
		  t->q.mcq_regions[QCOM_UFS_MCQ_SQD].offset==0x2000U&&
		  t->q.mcq_regions[QCOM_UFS_MCQ_CQIS].offset==0x2300U,
		  "named mcq and runtime windows resolve to their reg entries");
	t->q.mcq_enabled=false;
	qcom_ufs_release_mcq(&t->q);
	device_mem_free_all(dev);
	free(dev);

	if((node=mcq_test_tree(t,small_mcq,2))<0||
	   !(dev=mcq_test_device(t,node))){
		mcq_check(t,false,"build the short MCQ window tree");
		return;
	}
	mcq_test_reset(t,UFS_CAP_MCQ);
	t->q.dev=dev;
	qcom_ufs_write(&t->q,UFS_REG_MCQ_CAPABILITIES,2U<<16);
	/* The 0x40-byte config view does not fit the 0x20-byte window. */
	mcq_check(t,qcom_ufs_setup_mcq(&t->q)==ERANGE&&!t->q.mcq_enabled,
		  "a named MCQ window smaller than the config block is rejected");
	device_mem_free_all(dev);
	free(dev);
}

static void mcq_test_legacy(mcq_test*t){
	mcq_test_reset(t,UFS_CAP_MCQ|UFS_CAP_LEGACY_REMOVED);
	/* No reachable MCQ capability window without runtime resources. */
	qcom_ufs_write(&t->q,UFS_REG_MCQ_CAPABILITIES,0x40U<<16);
	mcq_check(t,qcom_ufs_setup_mcq(&t->q)==ENODEV&&!t->q.mcq_enabled,
		  "legacy-removed hardware fails when no MCQ window exists");
	mcq_check(t,qcom_ufs_setup_lists(&t->q)==ENODEV,
		  "legacy-removed hardware never reports a silent success");
}

static void mcq_test_complete(mcq_test*t,uint64_t descriptor,uint8_t ocs){
	unsigned head=t->q.mcq_cq_head;
	t->q.mcq_cq[head]=(qcom_ufs_cqe){
		.command_desc_base=descriptor,
		.overall_status=ocs,
	};
	qcom_ufs_mcq_write(&t->q,QCOM_UFS_MCQ_CQD,sizeof(uint32_t),
			   ((head+1U)%t->q.mcq_depth)*sizeof(qcom_ufs_cqe));
}

static void mcq_test_execution(mcq_test*t){
	scsi_host*host=zalloc(sizeof(*host));
	scsi_device*device=zalloc(sizeof(*device));
	scsi_command*command=zalloc(sizeof(*command));
	size_t sq_bytes=QCOM_UFS_MCQ_DEPTH*sizeof(qcom_ufs_utrd);
	size_t cq_bytes=QCOM_UFS_MCQ_DEPTH*sizeof(qcom_ufs_cqe);
	size_t dma_size=QCOM_UFS_DESC_SIZE+sq_bytes+cq_bytes+64U;
	dma_addr_t dma_base=0;
	uint8_t*dma_mem=NULL;
	uint64_t descriptor;
	unsigned depth,i;
	bool wrapped=true;
	int r;

	if(!host||!device||!command){
		mcq_check(t,false,"allocate MCQ SCSI test state");
		goto out;
	}
	mcq_test_in_register_windows(t);
	dma_mem=dma_alloc_coherent(NULL,dma_size,&dma_base);
	if(!dma_mem){
		mcq_check(t,false,"allocate MCQ coherent test memory");
		goto out;
	}
	t->q.descriptors=dma_mem;
	t->q.descriptors_dma=dma_base;
	t->q.mcq_sq=(qcom_ufs_utrd*)(dma_mem+QCOM_UFS_DESC_SIZE);
	t->q.mcq_sq_dma=dma_base+QCOM_UFS_DESC_SIZE;
	t->q.mcq_cq=(qcom_ufs_cqe*)(dma_mem+QCOM_UFS_DESC_SIZE+sq_bytes);
	t->q.mcq_cq_dma=dma_base+QCOM_UFS_DESC_SIZE+sq_bytes;
	t->q.bounce=dma_mem+QCOM_UFS_DESC_SIZE+sq_bytes+cq_bytes;
	t->q.bounce_dma=t->q.mcq_cq_dma+cq_bytes;
	if(qcom_ufs_setup_mcq(&t->q)){
		mcq_check(t,false,"prepare MCQ queues for ring execution");
		qcom_ufs_release_mcq(&t->q);
		goto out;
	}
	depth=t->q.mcq_depth;
	t->q.utrd=(qcom_ufs_utrd*)t->q.descriptors;
	t->q.request=t->q.descriptors+QCOM_UFS_UCD_OFFSET;
	t->q.response=t->q.request+QCOM_UFS_RESPONSE_OFFSET;
	t->q.prd=(qcom_ufs_prd*)(t->q.request+QCOM_UFS_PRDT_OFFSET);
	t->q.online=true;
	host->hostdata=&t->q,host->max_lun=32;
	device->host=host;
	command->device=device,command->cdb[0]=0x25U,command->cdb_len=6;
	t->q.host=host;
	descriptor=t->q.descriptors_dma+QCOM_UFS_UCD_OFFSET;

	/* The fake device completes each command from the next CQ entry. */
	for(i=0;i<depth+1U;i++){
		mcq_test_complete(t,descriptor,UFS_OCS_SUCCESS);
		r=qcom_ufs_scsi_template.queuecommand(command);
		if(r!=EPROTO||t->q.mcq_inflight||
		   t->q.mcq_sq_tail!=(i+1U)%depth||
		   t->q.mcq_cq_head!=(i+1U)%depth||
		   qcom_ufs_mcq_read(&t->q,QCOM_UFS_MCQ_CQD,sizeof(uint32_t))!=
		   t->q.mcq_cq_head*sizeof(qcom_ufs_cqe))
			wrapped=false;
	}
	mcq_check(t,wrapped,
		  "MCQ submission and completion rings wrap after the queue depth");

	mcq_test_complete(t,descriptor+0x80U,UFS_OCS_SUCCESS);
	mcq_check(t,qcom_ufs_scsi_template.queuecommand(command)==EPROTO&&
		  t->q.mcq_inflight,
		  "a foreign completion keeps the single queue inflight");
	mcq_check(t,qcom_ufs_setup_mcq(&t->q)==EBUSY&&
		  qcom_ufs_setup_lists(&t->q)==EBUSY,
		  "reconfiguration is refused while a completion is outstanding");

	qcom_ufs_write(&t->q,UFS_REG_CONTROLLER_ENABLE,UFS_HCE_ENABLE);
	t->q.mmio_active=true;
	mcq_check(t,qcom_ufs_quiesce(&t->q)==0&&!t->q.mcq_enabled&&
		  !t->q.mcq_inflight&&
		  qcom_ufs_read(&t->q,UFS_REG_CONTROLLER_ENABLE)==0U&&
		  !(qcom_ufs_read(&t->q,UFS_REG_MEM_CFG)&UFS_MEM_CFG_MCQ_ENABLE)&&
		  qcom_ufs_mcq_read(&t->q,QCOM_UFS_MCQ_CONFIG,
				    UFS_MCQ_REG_SQATTR)==0U&&
		  qcom_ufs_mcq_read(&t->q,QCOM_UFS_MCQ_CONFIG,
				    UFS_MCQ_REG_CQATTR)==0U,
		  "quiesce stops MCQ DMA and drops the outstanding completion");
	mcq_check(t,!qcom_ufs_setup_lists(&t->q)&&t->q.mcq_enabled&&
		  t->q.mcq_depth==depth,
		  "MCQ queues are rebuilt after quiesce");
	mcq_check(t,!qcom_ufs_quiesce(&t->q)&&!t->q.mcq_enabled,
		  "a rebuilt MCQ queue can be stopped again");
	t->q.mmio_active=false;
	t->q.online=false;
	qcom_ufs_release_mcq(&t->q);
out:
	if(dma_mem)dma_free_coherent(NULL,dma_size,dma_mem,dma_base);
	free(command);
	free(device);
	free(host);
}

static void mcq_test_handoff(mcq_test*t){
	device*dev=zalloc(sizeof(*dev));
	if(!dev){
		mcq_check(t,false,"allocate the UFS handoff device");
		return;
	}
	dev->data=&t->q;
	mcq_test_reset(t,UFS_CAP_MCQ);
	qcom_ufs_write(&t->q,UFS_REG_CAPABILITIES,UFS_CAP_LEGACY_REMOVED);
	qcom_ufs_write(&t->q,UFS_REG_CONTROLLER_ENABLE,0);
	t->q.mmio_active=true;
	t->q.mcq_inflight=true;
	mcq_check(t,qcom_ufs_handoff_stop(dev)==EBUSY,
		  "handoff refuses an outstanding MCQ completion");
	t->q.mcq_inflight=false;
	mcq_check(t,qcom_ufs_handoff_stop(dev)==0,
		  "handoff stops an idle MCQ controller");
	qcom_ufs_write(&t->q,UFS_REG_UTMRL_DOORBELL,BIT(0));
	mcq_check(t,qcom_ufs_handoff_stop(dev)==EBUSY,
		  "handoff refuses a pending management doorbell");
	qcom_ufs_write(&t->q,UFS_REG_UTMRL_DOORBELL,0);
	qcom_ufs_write(&t->q,UFS_REG_CAPABILITIES,0);
	qcom_ufs_write(&t->q,UFS_REG_UTRL_DOORBELL,BIT(0));
	mcq_check(t,qcom_ufs_handoff_stop(dev)==EBUSY,
		  "handoff refuses a pending legacy doorbell");
	qcom_ufs_write(&t->q,UFS_REG_UTRL_DOORBELL,0);
	mcq_check(t,qcom_ufs_handoff_stop(dev)==0,
		  "handoff accepts a drained legacy controller");
	t->q.mmio_active=false;
	free(dev);
}

static int mcq_selftest(void){
	mcq_test*t=zalloc(sizeof(*t));
	unsigned failed;
	if(!t)return ENOMEM;
	t->tree=t->tree_storage;
	mcq_test_register_windows(t);
	mcq_test_named_windows(t);
	mcq_test_execution(t);
	mcq_test_legacy(t);
	mcq_test_handoff(t);
	log_info("=== Qualcomm UFS MCQ self test: %u passed, %u failed ===",
		 t->passed,t->failed);
	failed=t->failed;
	free(t);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ufs_qcom_mcq,"ufs-qcom-mcq",
			 "Qualcomm UFS MCQ windows",mcq_selftest,
			 SELFTEST_DEFAULT);
