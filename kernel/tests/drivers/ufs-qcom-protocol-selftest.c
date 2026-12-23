/* SPDX-License-Identifier: GPL-2.0 */
#include"../../drivers/storage/ufs/ufs-qcom/ufs-qcom.h"
#include "../../drivers/soc/qcom/ice/qcom-ice.h"
#include<kernel/storage/ufs-readonly.h>
#include<kernel/tests/selftest.h>
#include<kernel/pci/pci.h>
#include"../../drivers/pci/pci-internal.h"

static device ufs_release_test_dma;
static device ufs_pci_test_dma;
static uint8_t ufs_pci_test_registers[0x1000];

static uint64_t ufs_pci_test_resource_len(const pci_dev*dev,unsigned bar){
	(void)dev,(void)bar;
	return sizeof(ufs_pci_test_registers);
}

static int ufs_pci_test_enable(pci_dev*dev){(void)dev;return 0;}
static void ufs_pci_test_set_master(pci_dev*dev){(void)dev;}
static void ufs_pci_test_clear_master(pci_dev*dev){(void)dev;}
static void ufs_pci_test_disable(pci_dev*dev){(void)dev;}
static void*ufs_pci_test_iomap(pci_dev*dev,unsigned bar){
	(void)dev,(void)bar;
	return ufs_pci_test_registers;
}
static device*ufs_pci_test_dma_device(const pci_dev*dev){return dev?dev->dev:NULL;}

#define pci_resource_len ufs_pci_test_resource_len
#define pci_enable_device ufs_pci_test_enable
#define pci_set_master ufs_pci_test_set_master
#define pci_clear_master ufs_pci_test_clear_master
#define pci_disable_device ufs_pci_test_disable
#define pci_iomap ufs_pci_test_iomap
#define pci_dma_device ufs_pci_test_dma_device
#define ufs_pci_probe_cleanup ufs_pci_test_probe_cleanup
#define ufs_pci_probe ufs_pci_test_probe
#define ufs_pci_quiesce ufs_pci_test_quiesce
#define ufs_pci_remove ufs_pci_test_remove
#define ufs_pci_ids ufs_pci_test_ids
#define ufs_pci_driver ufs_pci_test_driver
#undef REGISTER_PCI_DRIVER
#define REGISTER_PCI_DRIVER(_driver)
#include"../../drivers/storage/ufs/ufs-pci.c"
#undef REGISTER_PCI_DRIVER
#undef ufs_pci_driver
#undef ufs_pci_ids
#undef ufs_pci_remove
#undef ufs_pci_quiesce
#undef ufs_pci_probe
#undef ufs_pci_probe_cleanup
#undef pci_dma_device
#undef pci_iomap
#undef pci_disable_device
#undef pci_clear_master
#undef pci_set_master
#undef pci_enable_device
#undef pci_resource_len

static uint8_t ufs_test_descriptors[QCOM_UFS_DESC_SIZE] __attribute__((aligned(1024)));
static qcom_ufs_utrd ufs_test_mcq_sq[QCOM_UFS_MCQ_DEPTH] __attribute__((aligned(128)));
static qcom_ufs_cqe ufs_test_mcq_cq[QCOM_UFS_MCQ_DEPTH] __attribute__((aligned(128)));
static uint8_t ufs_test_bounce[RPMB_FRAME_SIZE];
static uint8_t ufs_test_data[64];
static uint8_t ufs_test_rpmb_frame[RPMB_FRAME_SIZE];
static uint8_t ufs_test_report_luns[QCOM_UFS_REPORT_LUNS_SIZE];
static uint8_t ufs_test_registers[0x1000];
static uint8_t ufs_test_tree_storage[512];
static fdt ufs_test_tree;

static struct {
	unsigned calls,sense,out,in,sequence;
	uint8_t fail_op;
	bool short_sense,descriptor;
}ufs_test_rpmb;

static int ufs_test_rpmb_queue(scsi_command*cmd){
	uint8_t*data=cmd->data;
	int r=qcom_ufs_rpmb_validate(cmd);
	if(r||cmd->device->target||cmd->device->lun!=0xc4)return r?r:EINVAL;
	ufs_test_rpmb.calls++;
	ufs_test_rpmb.sequence=ufs_test_rpmb.sequence<<8|cmd->cdb[0];
	if(cmd->cdb[0]==0x03)ufs_test_rpmb.sense++;
	if(cmd->cdb[0]==0xb5)ufs_test_rpmb.out++;
	if(cmd->cdb[0]==0xa2)ufs_test_rpmb.in++;
	if(cmd->cdb[0]==ufs_test_rpmb.fail_op)return EIO;
	cmd->resid=0;
	if(cmd->cdb[0]==0x03){
		memzero(data,cmd->data_len);
		if(ufs_test_rpmb.descriptor){
			data[0]=0x72,data[1]=6,data[2]=0x29;
			cmd->resid=14;
		}else{
			data[0]=0x70,data[2]=6,data[7]=10,data[12]=0x29;
			if(ufs_test_rpmb.short_sense)cmd->resid=5;
		}
	}
	return 0;
}

static const scsi_host_template ufs_test_rpmb_template={.queuecommand=ufs_test_rpmb_queue};

static void ufs_test_put_be16(uint8_t*destination,uint16_t value){
	value=ufs_be16(value);
	memcpy(destination,&value,sizeof(value));
}

static void ufs_test_put_be32(uint8_t*destination,uint32_t value){
	value=ufs_be32(value);
	memcpy(destination,&value,sizeof(value));
}

static int ufs_pci_probe_behavior_test(void){
	pci_dev pdev={0};
	pci_driver driver={0};
	qcom_ufs*q;
	int r;
	(void)&ufs_pci_test_driver;
	memzero(&ufs_pci_test_dma,sizeof(ufs_pci_test_dma));
	memzero(ufs_pci_test_registers,sizeof(ufs_pci_test_registers));
	strlcpy(ufs_pci_test_dma.id,"ufs-pci-behavior",sizeof(ufs_pci_test_dma.id));
	pdev.dev=&ufs_pci_test_dma;
	mmio_write32(ufs_pci_test_registers+UFS_REG_CAPABILITIES,0);
	mmio_write32(ufs_pci_test_registers+UFS_REG_UTRL_DOORBELL,BIT(0));
	r=ufs_pci_test_probe(&pdev,NULL);
	q=pci_get_drvdata(&pdev);
	if(r!=ETIMEDOUT||!q||!dma_device_has_mappings(&ufs_pci_test_dma)){
		log_error("FAIL: PCI probe did not retain a UFS binding with live DMA: r=%d q=%p",r,q);
		if(q){
			if(dma_device_has_mappings(&ufs_pci_test_dma)){
				mmio_write32(ufs_pci_test_registers+UFS_REG_UTRL_DOORBELL,0);
				(void)ufs_pci_test_remove(&pdev);
			}else free(q),pci_set_drvdata(&pdev,NULL);
		}
		return EIO;
	}
	driver.quiesce=ufs_pci_test_quiesce;
	pdev.driver=&driver;
	r=pci_quiesce_bound_device(&pdev);
	if(r!=ETIMEDOUT||pci_get_drvdata(&pdev)!=q||
		!dma_device_has_mappings(&ufs_pci_test_dma)){
		log_error("FAIL: PCI quiesce dropped live UFS DMA or binding: r=%d",r);
		mmio_write32(ufs_pci_test_registers+UFS_REG_UTRL_DOORBELL,0);
		(void)ufs_pci_test_remove(&pdev);
		return EIO;
	}
	mmio_write32(ufs_pci_test_registers+UFS_REG_UTRL_DOORBELL,0);
	ufs_pci_test_remove(&pdev);
	if(pci_get_drvdata(&pdev)||dma_device_has_mappings(&ufs_pci_test_dma)){
		log_error("FAIL: UFS PCI retry did not release retained DMA");
		return EIO;
	}
	return 0;
}

static int ufs_qcom_protocol_selftest(void){
	static const struct {
		uint32_t version;
		unsigned int scsi_type;
		unsigned int management_type;
	} versions[] = {
		{ 0x00010000, 0, 2 },
		{ 0x00010100, 0, 2 },
		{ 0x00000200, 1, 1 },
		{ 0x00000210, 1, 1 },
		{ 0x00000300, 1, 1 },
		{ 0x00000400, 1, 1 },
		{ 0x00000410, 1, 1 },
	};
	static bool ran;
	static int result;
	static qcom_ufs q;
	qcom_ufs_utrd saved_utrd;
	blk_crypto_keyslot *keyslot;
	uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE] = { 0x1122334455667788ULL };
	uint32_t dun_low, dun_high;
	uint8_t expected_data[8];
	uint8_t boot_lun;
	scsi_command command={0};
	bool flag=false;
	uint64_t lun_mask=0;
	unsigned passed=0,failed=0;
	int r;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	if(ran)return result;
	ran=true;
	{
		static scsi_host boot_host={.hostdata=&q,.max_lun=1};
		static scsi_device boot_device={.host=&boot_host,.lun=UFS_UPIU_BOOT_WLUN_FIRST,.sector_size=512};
		scsi_command probe={.device=&boot_device};
		static const uint8_t denied[]={0x04,0x0a,0x2a,0x3b,0x41,0x42,0x89,0x8a,0x93,0xaa,0xff};
		bool refused=true;
		q.online=true,q.mcq_inflight=true;
		for(size_t index=0;index<ARRAY_SIZE(denied);index++){
			probe.cdb[0]=denied[index];
			probe.cdb_len=denied[index]<0x20?6:denied[index]<0x80?10:16;
			if(qcom_ufs_scsi_template.queuecommand(&probe)!=EROFS)refused=false;
		}
		check(refused,"boot LUN refuses mutating and unknown CDBs before queue submission");
		probe.cdb[0]=SCSI_OP_READ_10,probe.cdb_len=10,probe.cdb[8]=1;
		probe.data=ufs_test_data,probe.data_len=512,probe.direction=SCSI_DATA_TO_DEVICE;
		check(qcom_ufs_scsi_template.queuecommand(&probe)==EROFS,"boot read refuses outbound DMA");
		probe.direction=SCSI_DATA_FROM_DEVICE;
		check(qcom_ufs_scsi_template.queuecommand(&probe)==EBUSY,"valid boot read reaches the busy queue");
		q.online=false,q.mcq_inflight=false;
	}
	static gendisk whole,userdata,metadata,other;
	static blk_disk_identity identity={.scsi_valid=true};
	static scsi_host clear_host;
	static blk_crypto_key clear_key;
	static const char uuid[]="04030201-0605-0807-090a-0b0c0d0e0f10";
	static const uint8_t guid[]={1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
	whole.capacity=4096;
	whole.identity=&identity;
	userdata.parent=&whole;
	userdata.start_sector=8;
	userdata.capacity=64;
	userdata.partition.scheme=BLK_PARTITION_GPT;
	strlcpy(userdata.part_label,"userdata",sizeof(userdata.part_label));
	memcpy(userdata.partition.unique_guid,guid,sizeof(guid));
	check(qcom_ufs_readonly_userdata(&userdata,uuid)&&!qcom_ufs_readonly_userdata(&userdata,""),
	      "require the verified userdata GPT identity");
	metadata.parent=&whole;
	metadata.start_sector=72;
	metadata.capacity=16;
	metadata.partition=userdata.partition;
	metadata.partition.unique_guid[15]=17;
	strlcpy(metadata.part_label,"metadata",sizeof(metadata.part_label));
	static const char metadata_uuid[]="04030201-0605-0807-090a-0b0c0d0e0f11";
	check(qcom_ufs_readonly_metadata(&metadata,&userdata,metadata_uuid)&&
	      !qcom_ufs_readonly_metadata(&metadata,&userdata,uuid),
	      "metadata must match its own GPT identity");
	other.capacity=whole.capacity;
	other.identity=&identity;
	metadata.parent=&other;
	check(!qcom_ufs_readonly_metadata(&metadata,&userdata,metadata_uuid),
	      "metadata cannot come from a different disk");
	metadata.parent=&whole;
	metadata.start_sector=64;
	check(!qcom_ufs_readonly_metadata(&metadata,&userdata,metadata_uuid),
	      "metadata must not overlap userdata");
	identity.scsi_lun=1;
	check(!qcom_ufs_readonly_userdata(&userdata,uuid),"reject a matching UUID on the wrong LUN");
	identity.scsi_lun=0;
	userdata.capacity=4096;
	check(!qcom_ufs_readonly_userdata(&userdata,uuid),"reject a userdata extent outside its LUN");
	q.host=&clear_host;
	q.capabilities=UFS_CAP_LEGACY_REMOVED;
	q.crypto_profile.private=&q;
	mutex_init(&clear_host.lock,"ufs-clear-test");
	blk_readonly_init(&q.readonly);
	q.readonly_bound=true;
	q.readonly_key=&clear_key;
	q.readonly_programs=1;
	q.readonly_slot0_programmed=true;
	check(qcom_ufs_crypto_evict(&q.crypto_profile,&clear_key,0)==ENODEV&&
	      !q.readonly_clears&&q.readonly_evict_error==ENODEV&&blk_readonly_stopped(&q.readonly)&&
	      qcom_ufs_crypto_evict(&q.crypto_profile,&clear_key,0)==EBUSY,
	      "failed ICE clear leaves the keyslot unavailable and never counts as success");
	memset(&q,0,sizeof(q));
	check(qcom_ufs_hci_window_valid(0x200U)&&
	      qcom_ufs_hci_window_valid(0x2000U)&&
	      !qcom_ufs_hci_window_valid(UFS_REG_UIC_ARG3),
	      "generic UFSHCI accepts the standard register aperture size");
	q.descriptors=ufs_test_descriptors;
	q.descriptors_dma=0x100000U;
	q.base=ufs_test_registers;
	q.length=sizeof(ufs_test_registers);
	mmio_write32(q.base+UFS_REG_UIC_ERROR_PHY,UFS_UIC_ERROR_VALID|1U);
	check(!qcom_ufs_check_errors(&q,UFS_INT_UIC_ERROR,false),"a completed transfer tolerates a PHY lane indication");
	mmio_write32(q.base+UFS_REG_UIC_ERROR_PHY,UFS_UIC_ERROR_VALID|0x10U);
	check(qcom_ufs_check_uic_errors(&q,UFS_INT_UIC_ERROR,UFS_UIC_DME_SET,ufs_uic_mib(UFS_PA_TX_GEAR))==EIO,
	      "LINERESET fails an ordinary DME_SET attribute write");
	check(!qcom_ufs_check_uic_errors(&q,UFS_INT_UIC_ERROR,UFS_UIC_DME_SET,ufs_uic_mib(UFS_PA_POWER_MODE)),
	      "LINERESET is expected during PA_PWRMODE");
	check(!qcom_ufs_check_uic_errors(&q,UFS_INT_UIC_ERROR,UFS_UIC_DME_LINK_STARTUP,0),
	      "LINERESET is expected during link startup");
	mmio_write32(q.base+UFS_REG_UIC_ERROR_PHY,0);
	mmio_write32(q.base+UFS_REG_UIC_ERROR_PHY+4,UFS_UIC_ERROR_VALID|1U);
	check(!qcom_ufs_check_errors(&q,UFS_INT_UIC_ERROR,false),"a recovered data-link indication does not discard the response");
	mmio_write32(q.base+UFS_REG_UIC_ERROR_PHY+4,UFS_UIC_ERROR_VALID|0x2000U);
	check(qcom_ufs_check_errors(&q,UFS_INT_UIC_ERROR,false)==EIO,"PA_INIT still requires link recovery");
	mmio_write32(q.base+UFS_REG_UIC_ERROR_PHY+4,0);
	mmio_write32(q.base+UFS_REG_UIC_ERROR_PHY+8,UFS_UIC_ERROR_VALID|1U);
	check(qcom_ufs_check_errors(&q,UFS_INT_UIC_ERROR,false)==EIO,"network-layer errors still fail the transfer");
	mmio_write32(q.base+UFS_REG_UIC_ERROR_PHY+8,0);
	check(qcom_ufs_check_errors(&q,UFS_INT_CONTROLLER_FATAL,false)==EIO&&
	      qcom_ufs_check_errors(&q,UFS_INT_UIC_LINK_LOST,false)==EIO,"controller and link failures remain fatal");
	q.bounce=ufs_test_bounce;
	q.bounce_dma=0x200000U;
	q.utrd=(qcom_ufs_utrd*)ufs_test_descriptors;
	q.request=ufs_test_descriptors+QCOM_UFS_UCD_OFFSET;
	q.response=q.request+QCOM_UFS_RESPONSE_OFFSET;
	q.prd=(qcom_ufs_prd*)(q.request+QCOM_UFS_PRDT_OFFSET);
	q.mcq_sq=ufs_test_mcq_sq;
	q.mcq_sq_dma=0x300000U;
	q.mcq_cq=ufs_test_mcq_cq;
	q.mcq_cq_dma=0x301000U;
	q.hci_version = UFS_HCI_VERSION_10;
	{
		static qcom_ufs staged;
		memzero(&staged,sizeof(staged));
		static scsi_host host={.template=&qcom_ufs_scsi_template,.hostdata=&staged,
			.max_lun=SCSI_MAX_LUNS};
		static scsi_device device={.host=&host,.lun=4,.sector_size=512,.online=true,.users=1};
		static gendisk userdata={.start_sector=1000,.capacity=10000,
			.logical_block_size=512,.part_label="userdata",
			.partition={.scheme=BLK_PARTITION_GPT,.unique_guid={1}}};
		static uint8_t data[512]={0},cdb[10]={SCSI_OP_WRITE_10};
		static scsi_command write={.device=&device,.cdb_len=10,.data=data,.data_len=512,
			.direction=SCSI_DATA_TO_DEVICE};
		static blk_crypto_key key;
		static uint8_t owner;
		static qcom_ufs_fs_verifier*verifier;
		static qcom_ufs_fs_verified_token*token;
		static qcom_ufs_s11_window window={.new_end=10001,.old_end=11000,.target_lun=4,.range_count=4,
			.ranges={{10010,8},{10100,8},{10200,8},{10300,16}}};
		staged.host=&host,mutex_init(&host.lock,"ufs-test"),staged.request=q.request,staged.utrd=q.utrd,staged.prd=q.prd;
		staged.response=q.response;
		staged.descriptors=q.descriptors,staged.descriptors_dma=q.descriptors_dma;
		staged.bounce=q.bounce,staged.bounce_dma=q.bounce_dma,staged.hci_version=q.hci_version;
		host.devices=&device,device.disk.capacity=20000,device.disk.logical_block_size=512;
		device.disk.private=&device,device.disk.diskseq=0x4004,device.disk.media_generation=0x5004;
		device.disk.readonly_policy=&staged.readonly,device.disk.partitions[0]=&userdata;
		device.disk.registered=true,userdata.registered=true,device.users=1;
		userdata.parent=&device.disk;
		blk_readonly_init(&staged.readonly),staged.readonly.enabled=true;
		static qcom_ufs_fs_verified_info info={.fs_end=10000,.target_lun=4,
			.userdata_name_len=8,.userdata_name="userdata",.userdata_guid={1}};
		staged.readonly_bound=true,staged.readonly_key=&key;
		staged.readonly_lun=device.lun,staged.readonly_start=userdata.start_sector;
		staged.readonly_sectors=userdata.capacity;
		check(!qcom_ufs_readonly_arm_fs_verified(&device.disk,&key,&owner,&verifier),"trusted verifier arms UPIU S10");
		check(!qcom_ufs_readonly_begin_fs_verified(&device.disk,verifier,&info,&token),"trusted UPIU S10 starts");
		check(!qcom_ufs_readonly_commit_fs_verified(&device.disk,token),"trusted UPIU S10 commits");
		check(!qcom_ufs_readonly_open_s11_window(&device.disk,token,&window,&staged.readonly_window_handle),"UPIU S11 opens exact ranges");
		cdb[2]=0,cdb[3]=0,cdb[4]=0x27,cdb[5]=0x1a,cdb[8]=1,memcpy(write.cdb,cdb,sizeof(cdb));
		check(!qcom_ufs_readonly_queue(&staged,&write)&&
			!qcom_ufs_prepare_utrd(&staged,UFS_UTP_CMD_SCSI,UFS_UTP_DIR_HOST_TO_DEVICE,512,NULL,NULL),
			"UPIU S11 accepts a staging-range WRITE(10)");
		uint32_t bytes=ufs_be32(512);memzero(staged.request,QCOM_UFS_UPIU_SIZE);
		staged.request[0]=UFS_UPIU_COMMAND,staged.request[1]=UFS_UPIU_FLAG_WRITE;
		staged.request[2]=device.lun;
		memcpy(staged.request+12,&bytes,4),memcpy(staged.request+16,write.cdb,10);
		check(!qcom_ufs_readonly_issue(&staged,UFS_UTP_CMD_SCSI,
			UFS_UTP_DIR_HOST_TO_DEVICE,512,NULL,NULL),
			"UPIU S11 doorbell accepts the encoded staging write");
		staged.utrd->header[8]=UFS_OCS_SUCCESS,staged.response[6]=UFS_SCSI_STATUS_GOOD;
		write.resid=0,qcom_ufs_readonly_complete(&staged,&write,0);
		check(!qcom_ufs_readonly_close_window(staged.readonly_window_handle),"UPIU S11 closes after completion");
	}
	check(qcom_ufs_setup_lists(NULL)==EINVAL,"reject missing UFS request-list state");
	memzero(ufs_test_registers,sizeof(ufs_test_registers));
	q.capabilities = UFS_CAP_MCQ | UFS_CAP_LEGACY_REMOVED;
	qcom_ufs_write(&q, UFS_REG_MCQ_CAPABILITIES, 2U << 16);
	qcom_ufs_write(&q,2U*0x200U+UFS_MCQ_REG_SQDAO,0x500U);
	qcom_ufs_write(&q,2U*0x200U+UFS_MCQ_REG_SQISAO,0x540U);
	qcom_ufs_write(&q,2U*0x200U+UFS_MCQ_REG_CQDAO,0x580U);
	qcom_ufs_write(&q,2U*0x200U+UFS_MCQ_REG_CQISAO,0x5c0U);
	check(
		qcom_ufs_setup_lists(&q)==0&&q.mcq_enabled&&
		qcom_ufs_read(&q,2U*0x200U+UFS_MCQ_REG_SQLBA)==(uint32_t)q.mcq_sq_dma&&
		qcom_ufs_read(&q,0x500U+sizeof(uint32_t))==0&&
		qcom_ufs_read(&q,2U*0x200U+UFS_MCQ_REG_SQATTR)==
		(UFS_MCQ_QUEUE_ENABLE|(QCOM_UFS_MCQ_DEPTH*QCOM_UFS_MCQ_ENTRY_DWORDS-1U)),
		"configure one UFS MCQ submission and completion queue"
	);
	saved_utrd = *q.utrd;
	q.mcq_inflight = true;
	check(qcom_ufs_prepare_utrd(&q, UFS_UTP_CMD_SCSI,
				    UFS_UTP_DIR_HOST_TO_DEVICE, 64, NULL, NULL) == EBUSY &&
	      !memcmp(&saved_utrd, q.utrd, sizeof(saved_utrd)),
	      "preserve a descriptor still owned by an in-flight MCQ command");
	q.mcq_inflight = false;
	q.mcq_enabled = false;
	qcom_ufs_release_mcq(&q);
	q.capabilities = UFS_CAP_LEGACY_REMOVED;
	check(qcom_ufs_setup_lists(&q) == ENOTSUP,
	      "reject legacy request lists when single doorbell support is removed");
	q.quirks=QCOM_UFS_QUIRK_BROKEN_LSDBS_CAP;
	qcom_ufs_write(&q,UFS_REG_CONTROLLER_STATUS,
		UFS_HCS_UTRL_READY|UFS_HCS_UTMRL_READY|UFS_HCS_UIC_READY);
	check(!qcom_ufs_setup_lists(&q)&&!q.mcq_enabled&&
	      qcom_ufs_read(&q,UFS_REG_UTRL_RUN_STOP)==1U,
	      "start legacy lists despite the broken removed capability");
	q.quirks=0;
	q.capabilities = 0;
	memzero(ufs_test_registers,sizeof(ufs_test_registers));
	qcom_ufs_write(&q,UFS_REG_CONTROLLER_STATUS,UFS_HCS_UTRL_READY|UFS_HCS_UTMRL_READY|UFS_HCS_UIC_READY);
	check(
		qcom_ufs_setup_lists(&q)==0&&
		qcom_ufs_read(&q,UFS_REG_UTRL_BASE_L)==0x100000U&&
		qcom_ufs_read(&q,UFS_REG_UTMRL_BASE_L)==0x100400U&&
		qcom_ufs_read(&q,UFS_REG_UTRL_RUN_STOP)==1U&&qcom_ufs_read(&q,UFS_REG_UTMRL_RUN_STOP)==1U,
		"publish aligned UFS request lists before starting them"
	);
	check(ufs_uic_mib(UFS_PA_LOCAL_TX_LCC_ENABLE)==0x155e0000U,"encode PA local TX LCC with selector zero");
	check(qcom_ufs_validate_freq_table_count(18,9)==0,"accept one min/max frequency pair per UFS clock");
	check(qcom_ufs_validate_freq_table_count(-FDT_ERR_NOTFOUND,9)==0,"accept a missing optional UFS frequency table");
	check(qcom_ufs_validate_freq_table_count(17,9)==EINVAL,"reject a truncated UFS frequency table");
	check(qcom_ufs_validate_freq_table_count(-FDT_ERR_BADVALUE,9)==EINVAL,"reject a malformed UFS frequency table");
	memzero(ufs_test_registers,sizeof(ufs_test_registers));
	qcom_ufs_write(&q,UFS_REG_CONTROLLER_STATUS,UFS_HCS_UIC_READY);
	q.hw_version=0x40000000U;
	q.unipro_rate=201600000U;
	uint32_t cycles,cycles_40ns;
	check(qcom_ufs_unipro_clock_values(q.hw_version,q.unipro_rate,&cycles,&cycles_40ns)==0&&
		cycles==202&&cycles_40ns==8,
		"encode the 201.6 MHz UniPro clock as 202 cycles per microsecond");
	memzero(ufs_test_registers,sizeof(ufs_test_registers));
	qcom_ufs_write(&q,UFS_REG_CONTROLLER_STATUS,UFS_HCS_UIC_READY);
	q.unipro_rate=403200000U;
	check(qcom_ufs_configure_unipro_clock(&q)==EINVAL,
		"reject the doubled 403.2 MHz UniPro clock");
	check(qcom_ufs_prepare_utrd(&q,UFS_UTP_CMD_SCSI,UFS_UTP_DIR_DEVICE_TO_HOST,64,NULL,NULL)==0,"prepare one-entry UFS transfer descriptor");
	check(q.utrd->header[3]==(UFS_UTP_CMD_SCSI<<4|UFS_UTP_DIR_DEVICE_TO_HOST<<1),"encode SCSI command type and direction");
	check(ufs_le64(q.utrd->command_desc_base)==q.descriptors_dma+QCOM_UFS_UCD_OFFSET,"encode UFS command descriptor address");
	check(ufs_le16(q.utrd->prdt_length)==1&&ufs_le16(q.utrd->prdt_offset)==QCOM_UFS_PRDT_OFFSET/4U,"encode one PRDT entry");
	check(ufs_le64(q.prd->address)==q.bounce_dma&&ufs_le32(q.prd->size)==63,"encode PRDT address and byte count");
	check(qcom_ufs_prepare_utrd(&q,UFS_UTP_CMD_DEVICE_MANAGEMENT,UFS_UTP_DIR_NONE,0,NULL,NULL)==0,"prepare UFS device-management descriptor");
	check(q.utrd->header[3]==UFS_UTP_CMD_DEVICE_MANAGEMENT<<4,"encode UFS device-management command type");
	check(qcom_ufs_prepare_utrd(&q,UFS_UTP_CMD_DEVICE_MANAGEMENT+1U,UFS_UTP_DIR_NONE,0,NULL,NULL)==EINVAL,"reject invalid UFS command type");
	{
		static device snapshot_dev={.id="ufs-snapshot-test"};
		static scsi_host snapshot_host={.template=&qcom_ufs_scsi_template,.hostdata=&q};
		static scsi_device snapshot_scsi={.host=&snapshot_host,.lun=0};
		scsi_command snapshot_cmd={.device=&snapshot_scsi,.cdb_len=10};
		memzero(q.response,QCOM_UFS_UPIU_SIZE);
		q.response[0]=UFS_UPIU_RESPONSE,q.response[1]=0x5aU;
		q.utrd->header[8]=0x0bU;
		q.mode_sense_snapshot_valid=false;
		q.capabilities=0;
		qcom_ufs_write(&q,UFS_REG_INTERRUPT_STATUS,0x11223344U);
		qcom_ufs_write(&q,UFS_REG_CONTROLLER_STATUS,0x55667788U);
		qcom_ufs_write(&q,UFS_REG_UTRL_DOORBELL,0xa5U);
		snapshot_cmd.status=UFS_SCSI_STATUS_CHECK_CONDITION;
		qcom_ufs_scsi_template.mode_sense_snapshot(&snapshot_scsi,&snapshot_cmd);
		check(q.mode_sense_snapshot_valid&&
			q.mode_sense_snapshot_response[0]==UFS_UPIU_RESPONSE&&
			q.mode_sense_snapshot_response[1]==0x5aU&&
			q.mode_sense_snapshot_ocs==0x0bU&&
			q.mode_sense_snapshot_interrupt_status==0x11223344U&&
			q.mode_sense_snapshot_controller_status==0x55667788U&&
			q.mode_sense_snapshot_doorbell==0xa5U&&
			snapshot_cmd.status==UFS_SCSI_STATUS_CHECK_CONDITION,
			"snapshot a failed UFS MODE SENSE response before fallback");
		(void)snapshot_dev;
	}
	r = blk_crypto_profile_init(&q.crypto_profile, 1);
	check(!r, "allocate a software keyslot for UFS descriptor tests");
	if (!r) {
		keyslot = q.crypto_profile.slots;
		q.crypto_initialized = true;
		for (unsigned int i = 0; i < ARRAY_SIZE(versions); i++) {
			q.hci_version = versions[i].version;
			memzero(q.request, QCOM_UFS_UPIU_SIZE);
			q.request[0] = UFS_UPIU_NOP_OUT;
			check(qcom_ufs_prepare_utrd(&q, UFS_UTP_CMD_DEVICE_MANAGEMENT,
						    UFS_UTP_DIR_NONE, 0, NULL, NULL) == 0 &&
			      q.utrd->header[3] == versions[i].management_type << 4,
			      "encode NOP command type for the raw HCI version");
			check(qcom_ufs_prepare_query_flag(q.request, UFS_QUERY_READ_FLAG) == 0 &&
			      qcom_ufs_prepare_utrd(&q, UFS_UTP_CMD_DEVICE_MANAGEMENT,
						    UFS_UTP_DIR_NONE, 0, NULL, NULL) == 0 &&
			      q.utrd->header[3] == versions[i].management_type << 4 &&
			      q.request[0] == UFS_UPIU_QUERY_REQ,
			      "encode query command type for the raw HCI version");
			for (unsigned int direction = UFS_UTP_DIR_HOST_TO_DEVICE;
			     direction <= UFS_UTP_DIR_DEVICE_TO_HOST; direction++) {
				unsigned int expected = versions[i].scsi_type << 4 | direction << 1;

				check(qcom_ufs_prepare_utrd(&q, UFS_UTP_CMD_SCSI,
							    direction, 64, NULL, NULL) == 0 &&
				      q.utrd->header[3] == expected,
				      "encode SCSI command type and data direction per HCI version");
				r = qcom_ufs_prepare_utrd(&q, UFS_UTP_CMD_SCSI,
							  direction, 64, keyslot, dun);
				memcpy(&dun_low, q.utrd->header + 4, sizeof(dun_low));
				memcpy(&dun_high, q.utrd->header + 12, sizeof(dun_high));
				check(!r && q.utrd->header[3] == expected &&
				      q.utrd->header[2] == UFS_UTRD_CRYPTO_ENABLE &&
				      q.utrd->header[0] == blk_crypto_keyslot_index(keyslot) &&
				      ufs_le32(dun_low) == 0x55667788 &&
				      ufs_le32(dun_high) == 0x11223344,
				      "retain logical SCSI crypto eligibility after wire type encoding");
			}
			check(qcom_ufs_prepare_utrd(&q, UFS_UTP_CMD_NATIVE,
						    UFS_UTP_DIR_NONE, 0, NULL, NULL) == 0 &&
			      q.utrd->header[3] == 0x10,
			      "preserve the native storage command type across HCI versions");
			saved_utrd = *q.utrd;
			check(qcom_ufs_prepare_utrd(&q, UFS_UTP_CMD_DEVICE_MANAGEMENT,
						    UFS_UTP_DIR_HOST_TO_DEVICE, 64,
						    keyslot, dun) == EINVAL &&
			      !memcmp(&saved_utrd, q.utrd, sizeof(saved_utrd)),
			      "reject crypto on logical management commands before mutation");
			check(qcom_ufs_prepare_utrd(&q, UFS_UTP_CMD_NATIVE,
						    UFS_UTP_DIR_HOST_TO_DEVICE, 64,
						    keyslot, dun) == EINVAL,
			      "reject crypto on logical native commands");
			check(qcom_ufs_prepare_utrd(&q, UFS_UTP_CMD_SCSI,
						    UFS_UTP_DIR_NONE, 0, keyslot, dun) == EINVAL,
			      "reject encrypted SCSI without a data transfer");
			check(qcom_ufs_prepare_utrd(&q, UFS_UTP_CMD_SCSI,
						    UFS_UTP_DIR_DEVICE_TO_HOST, 64,
						    keyslot, NULL) == ENOTSUP,
			      "require a DUN for encrypted SCSI");
			dun[1] = 1;
			check(qcom_ufs_prepare_utrd(&q, UFS_UTP_CMD_SCSI,
						    UFS_UTP_DIR_DEVICE_TO_HOST, 64,
						    keyslot, dun) == EOVERFLOW,
			      "reject a DUN outside the UFS descriptor width");
			dun[1] = 0;
			q.crypto_initialized = false;
			check(qcom_ufs_prepare_utrd(&q, UFS_UTP_CMD_SCSI,
						    UFS_UTP_DIR_DEVICE_TO_HOST, 64,
						    keyslot, dun) == ENOTSUP,
			      "reject encrypted SCSI before crypto initialization");
			q.crypto_initialized = true;
			check(qcom_ufs_prepare_utrd(&q, UFS_UTP_CMD_SCSI,
						    UFS_UTP_DIR_DEVICE_TO_HOST, 64,
						    NULL, dun) == EINVAL,
			      "reject a DUN without a crypto keyslot");
		}
		q.crypto_initialized = false;
		check(blk_crypto_profile_destroy(&q.crypto_profile) == 0,
		      "release the software UFS test keyslot");
	}
	check(qcom_ufs_prepare_query_flag(q.request,UINT8_MAX)==EINVAL,"reject an invalid UFS flag query opcode");
	check(
		qcom_ufs_prepare_query_flag(q.request,UFS_QUERY_READ_FLAG)==0&&
		q.request[0]==UFS_UPIU_QUERY_REQ&&q.request[5]==UFS_QUERY_FUNC_READ&&
		q.request[12]==UFS_QUERY_READ_FLAG&&q.request[13]==UFS_QUERY_FDEVICEINIT,
		"encode a read fDeviceInit query UPIU"
	);
	check(
		qcom_ufs_prepare_query_flag(q.request,UFS_QUERY_SET_FLAG)==0&&
		q.request[0]==UFS_UPIU_QUERY_REQ&&q.request[5]==UFS_QUERY_FUNC_WRITE&&
		q.request[12]==UFS_QUERY_SET_FLAG&&q.request[13]==UFS_QUERY_FDEVICEINIT,
		"encode a set fDeviceInit query UPIU"
	);
	memzero(q.response,QCOM_UFS_UPIU_SIZE);
	q.response[0]=UFS_UPIU_QUERY_RSP;
	ufs_test_put_be32(q.response+20,1);
	check(qcom_ufs_parse_query_flag(q.response,UFS_QUERY_READ_FLAG,&flag)==0&&flag,"decode an asserted fDeviceInit flag");
	ufs_test_put_be32(q.response+20,0);
	check(qcom_ufs_parse_query_flag(q.response,UFS_QUERY_READ_FLAG,&flag)==0&&!flag,"decode a cleared fDeviceInit flag");
	q.response[0]=UFS_UPIU_NOP_IN;
	check(qcom_ufs_parse_query_flag(q.response,UFS_QUERY_READ_FLAG,&flag)==EPROTO,"reject a non-query UPIU response");
	q.response[0]=UFS_UPIU_QUERY_RSP;
	q.response[3]=1;
	check(qcom_ufs_parse_query_flag(q.response,UFS_QUERY_READ_FLAG,&flag)==EPROTO,"reject a mismatched UFS query task tag");
	q.response[3]=0;
	q.response[6]=1;
	check(qcom_ufs_parse_query_flag(q.response,UFS_QUERY_READ_FLAG,&flag)==EPROTO,"reject a failed UFS query response code");
	q.response[6]=0;
	check(qcom_ufs_parse_query_flag(q.response,UFS_QUERY_READ_FLAG,NULL)==EINVAL,"require storage for a read-flag result");
	check(qcom_ufs_prepare_query_attr(q.request,UFS_QUERY_READ_ATTR,
		UFS_QUERY_ATTR_IDN_BOOT_LU_EN,0,0,0)==0 &&
		q.request[0]==UFS_UPIU_QUERY_REQ && q.request[5]==UFS_QUERY_FUNC_READ &&
		q.request[12]==UFS_QUERY_READ_ATTR && q.request[13]==UFS_QUERY_ATTR_IDN_BOOT_LU_EN &&
		q.request[14]==0 && q.request[15]==0,
		"encode a bBootLunEn read attribute UPIU");
	check(qcom_ufs_prepare_query_attr(q.request,UFS_QUERY_WRITE_ATTR,
		UFS_QUERY_ATTR_IDN_BOOT_LU_EN,0,0,2)==0 &&
		q.request[5]==UFS_QUERY_FUNC_WRITE && q.request[12]==UFS_QUERY_WRITE_ATTR &&
		q.request[16]==0 && q.request[17]==0 && q.request[18]==0 && q.request[19]==2,
		"encode a restricted bBootLunEn write attribute UPIU");
	check(qcom_ufs_prepare_query_attr(q.request,UFS_QUERY_WRITE_ATTR,
		UFS_QUERY_ATTR_IDN_BOOT_LU_EN,0,0,0)==EINVAL &&
		qcom_ufs_prepare_query_attr(q.request,UFS_QUERY_WRITE_ATTR,
		UFS_QUERY_ATTR_IDN_BOOT_LU_EN,0,0,3)==EINVAL &&
		qcom_ufs_prepare_query_attr(q.request,UFS_QUERY_WRITE_ATTR,1,0,0,1)==EINVAL,
		"reject disabled, invalid and arbitrary UFS attributes");
	memzero(q.response,QCOM_UFS_UPIU_SIZE);
	q.response[0]=UFS_UPIU_QUERY_RSP;
	ufs_test_put_be32(q.response+20,2);
	check(qcom_ufs_parse_query_attr(q.response,UFS_QUERY_READ_ATTR,
		UFS_QUERY_ATTR_IDN_BOOT_LU_EN,0,0,&boot_lun)==0 && boot_lun==2,
		"decode a bBootLunEn readback");
	check(qcom_ufs_parse_query_attr(q.response,UFS_QUERY_WRITE_ATTR,
		UFS_QUERY_ATTR_IDN_BOOT_LU_EN,0,0,NULL)==0,
		"accept a bBootLunEn write response without using its value");
	ufs_test_put_be32(q.response+20,3);
	check(qcom_ufs_parse_query_attr(q.response,UFS_QUERY_READ_ATTR,
		UFS_QUERY_ATTR_IDN_BOOT_LU_EN,0,0,&boot_lun)==EPROTO,
		"reject an invalid bBootLunEn readback");
	memzero(ufs_test_report_luns,sizeof(ufs_test_report_luns));
	ufs_test_put_be32(ufs_test_report_luns,16);
	ufs_test_report_luns[9]=0;
	ufs_test_report_luns[17]=31;
	check(
		qcom_ufs_parse_report_luns(ufs_test_report_luns,24,SCSI_MAX_LUNS,&lun_mask)==0&&
		lun_mask==(UINT64_C(1)|(UINT64_C(1)<<31)),
		"decode an underflow-sized REPORT LUNS response"
	);
	ufs_test_put_be32(ufs_test_report_luns,24);
	ufs_test_report_luns[25]=UFS_UPIU_BOOT_WLUN_FIRST;
	check(
		qcom_ufs_parse_report_luns(ufs_test_report_luns,32,SCSI_MAX_LUNS,&lun_mask)==0&&
		lun_mask==(UINT64_C(1)|(UINT64_C(1)<<31)|
			SCSI_WLUN_BOOT_MASK(UFS_UPIU_BOOT_WLUN_FIRST)),
		"represent a UFS boot well-known LUN in the report mask"
	);
	ufs_test_report_luns[25]=UFS_UPIU_RPMB_WLUN;
	check(
		qcom_ufs_parse_report_luns(ufs_test_report_luns,32,SCSI_MAX_LUNS,&lun_mask)==0&&
		lun_mask==(UINT64_C(1)|(UINT64_C(1)<<31)),
		"keep RPMB out of ordinary block LUN publication"
	);
	check(
		qcom_ufs_parse_report_luns(ufs_test_report_luns,16,SCSI_MAX_LUNS,&lun_mask)==EPROTO,
		"reject a truncated REPORT LUNS list"
	);
	ufs_test_report_luns[8]=1;
	check(
		qcom_ufs_parse_report_luns(ufs_test_report_luns,24,SCSI_MAX_LUNS,&lun_mask)==EPROTO,
		"reject a non-ordinary REPORT LUNS address"
	);
	ufs_test_report_luns[8]=0,ufs_test_report_luns[17]=SCSI_MAX_LUNS;
	check(
		qcom_ufs_parse_report_luns(ufs_test_report_luns,24,SCSI_MAX_LUNS,&lun_mask)==EPROTO,
		"reject an out-of-range reported LUN"
	);
	ufs_test_report_luns[17]=0;
	check(
		qcom_ufs_parse_report_luns(ufs_test_report_luns,24,SCSI_MAX_LUNS,&lun_mask)==EPROTO,
		"reject a duplicate reported LUN"
	);
	command.data=ufs_test_data;
	command.data_len=8;
	command.direction=SCSI_DATA_FROM_DEVICE;
	memzero(q.response,QCOM_UFS_UPIU_SIZE);
	memcpy(ufs_test_bounce,"DATA",4);
	q.response[0]=UFS_UPIU_RESPONSE;
	q.response[1]=UFS_UPIU_FLAG_UNDERFLOW;
	q.response[7]=UFS_SCSI_STATUS_GOOD;
	command.status=0xff;
	ufs_test_put_be32(q.response+12,4);
	check(qcom_ufs_scsi_complete(&q,&command)==0&&!command.status&&command.resid==4&&!memcmp(command.data,"DATA",4),"copy only completed read bytes and report GOOD status");
	memset(expected_data, 0x5a, sizeof(expected_data));
	memcpy(command.data, expected_data, sizeof(expected_data));
	q.response[6]=1;
	check(qcom_ufs_scsi_complete(&q, &command) == EIO &&
	      command.resid == command.data_len &&
	      !memcmp(command.data, expected_data, sizeof(expected_data)),
	      "reject a failed UFS response paired with SCSI GOOD status");
	q.response[6]=0;
	q.response[1]=UFS_UPIU_FLAG_OVERFLOW;
	check(qcom_ufs_scsi_complete(&q,&command)==EOVERFLOW&&command.resid==command.data_len,"reject an overflowing response");
	command.cdb[0]=SCSI_OP_INQUIRY;
	memset(ufs_test_bounce,0x6b,sizeof(ufs_test_bounce));
	ufs_test_put_be32(q.response+12,0);
	check(qcom_ufs_scsi_complete(&q,&command)==0&&command.resid==0&&
		!memcmp(command.data,ufs_test_bounce,command.data_len),
		"accept an overflowing INQUIRY as a truncated successful response");
	command.cdb[0]=SCSI_OP_READ_10;
	memzero(q.response,QCOM_UFS_UPIU_SIZE);
	q.response[0]=UFS_UPIU_RESPONSE;
	q.response[6]=1;
	q.response[7]=UFS_SCSI_STATUS_CHECK_CONDITION;
	ufs_test_put_be16(q.response+10,6);
	ufs_test_put_be16(q.response+QCOM_UFS_RESPONSE_DATA_OFFSET,4);
	memcpy(q.response+QCOM_UFS_SENSE_DATA_OFFSET,"SENS",4);
	check(
		qcom_ufs_scsi_complete(&q,&command)==EIO&&command.status==UFS_SCSI_STATUS_CHECK_CONDITION&&
		command.sense_len==4&&!memcmp(command.sense,"SENS",4),
		"accept a failed UFS response carrying valid SCSI CHECK CONDITION sense data"
	);
	ufs_test_put_be16(q.response+10,3);
	check(
		qcom_ufs_scsi_complete(&q,&command)==EPROTO&&!command.sense_len&&!command.sense[0],
		"reject a sense length beyond the response data segment"
	);
	command.cdb[0]=SCSI_OP_INQUIRY;
	ufs_test_put_be16(q.response+10,0);
	check(qcom_ufs_scsi_complete(&q,&command)==ENODEV,"map absent-LUN inquiry response to ENODEV");
	/* Generation policy: version reads, quirks, gear and PHY gear. */
	{
		device dev={0};
		of_node node;
		static qcom_ufs hw;
		static const qcom_ufs_cfg generic_cfg={.generic=true};
		uint32_t limit;

		ufs_test_tree=ufs_test_tree_storage;
		fdt_create_empty_tree(ufs_test_tree,sizeof(ufs_test_tree_storage));
		node=(of_node){.fdt=&ufs_test_tree,.node=0};
		strlcpy(dev.id,"ufs-hw-test",sizeof(dev.id));
		dev.of=node;
		memzero(&hw,sizeof(hw));
		memzero(ufs_test_registers,sizeof(ufs_test_registers));
		hw.base=ufs_test_registers;
		hw.length=sizeof(ufs_test_registers);
		hw.dev=&dev;
		hw.cfg=&generic_cfg;
		mmio_write32(hw.base+UFS_REG_VERSION,UFS_HCI_VERSION_20);
		check(!qcom_ufs_detect_hardware(&hw)&&!hw.hw_version&&
		      hw.hci_version==UFS_HCI_VERSION_20&&!hw.quirks,
		      "generic UFSHCI does not require a Qualcomm HW_VERSION register");
		hw.cfg=NULL;

		mmio_write32(hw.base+QCOM_UFS_HW_VERSION,0x20000000U);
		mmio_write32(hw.base+UFS_REG_VERSION,0xdeadbeefU);
		check(!qcom_ufs_detect_hardware(&hw)&&
		      hw.hci_version==UFS_HCI_VERSION_20&&
		      (hw.quirks&QCOM_UFS_QUIRK_BROKEN_HCI_VERSION)&&
		      !(hw.quirks&QCOM_UFS_QUIRK_REINIT_MAX_GEAR),
		      "a v2 controller overrides its unusable UFSHCI version");
		check(qcom_ufs_hs_gear(&hw)==3,
		      "pre-v4 controllers are limited to the fixed HS-G3 gear");

		mmio_write32(hw.base+QCOM_UFS_HW_VERSION,0x30000000U);
		mmio_write32(hw.base+UFS_REG_VERSION,UFS_HCI_VERSION_20);
		check(!qcom_ufs_detect_hardware(&hw)&&
		      hw.hci_version==UFS_HCI_VERSION_20&&!hw.quirks,
		      "a v3 controller keeps its reported UFSHCI version");

		mmio_write32(hw.base+QCOM_UFS_HW_VERSION,0x40000000U);
		mmio_write32(hw.base+QCOM_UFS_PARAM0,4U<<4);
		check(!qcom_ufs_detect_hardware(&hw)&&
		      (hw.quirks&QCOM_UFS_QUIRK_REINIT_MAX_GEAR)&&
		      qcom_ufs_hs_gear(&hw)==4,
		      "a v4 controller reads its HS gear from PARAM0");
		check(!qcom_ufs_set_gear_limits(&hw)&&hw.gear==4&&hw.rate==2&&
		      qcom_ufs_phy_gear(&hw)==4,
		      "without a DT limit the controller gear is used for the PHY");

		mmio_write32(hw.base+QCOM_UFS_PARAM0,5U<<4);
		check(!qcom_ufs_set_gear_limits(&hw)&&hw.gear==5&&hw.rate==2,
		      "a v4 controller may negotiate HS-G5 at Rate-B");
		limit=3;
		fdt_setprop_u32(ufs_test_tree,0,"limit-hs-gear",limit);
		check(!qcom_ufs_set_gear_limits(&hw)&&hw.gear==3,
		      "limit-hs-gear lowers the negotiated gear");
		limit=5;
		fdt_setprop_u32(ufs_test_tree,0,"limit-hs-gear",limit);
		check(!qcom_ufs_set_gear_limits(&hw)&&hw.gear==5,
		      "a DT limit cannot raise the controller gear");
		fdt_delprop(ufs_test_tree,0,"limit-hs-gear");
		fdt_setprop_string(ufs_test_tree,0,"limit-gear-rate","rate-a");
		check(!qcom_ufs_set_gear_limits(&hw)&&hw.rate==1,
		      "limit-gear-rate selects Rate-A");
		fdt_setprop_string(ufs_test_tree,0,"limit-gear-rate","rate-b");
		check(!qcom_ufs_set_gear_limits(&hw)&&hw.rate==2,
		      "limit-gear-rate selects Rate-B");
		fdt_delprop(ufs_test_tree,0,"limit-gear-rate");

		static const qcom_ufs_cfg broken_legacy_cfg={.broken_legacy_doorbell=true};
		static const qcom_ufs_cfg sm8750_cfg={0};
		hw.cfg=&broken_legacy_cfg;
		mmio_write32(hw.base+QCOM_UFS_HW_VERSION,0x50000000U);
		mmio_write32(hw.base+UFS_REG_CAPABILITIES,UFS_CAP_LEGACY_REMOVED);
		mmio_write32(hw.base+QCOM_UFS_PARAM0,5U<<4);
		check(!qcom_ufs_detect_hardware(&hw)&&
		      !qcom_ufs_set_gear_limits(&hw)&&hw.gear==5&&hw.rate==1,
		      "a v5 HS-G5 link is restricted to Rate-A");
		check(qcom_ufs_has_legacy(&hw,hw.capabilities)&&
		      hw.capabilities==UFS_CAP_LEGACY_REMOVED,
		      "v5 keeps the raw capability while enabling legacy doorbells");
		mmio_write32(hw.base+QCOM_UFS_HW_VERSION,0x60000000U);
		check(!qcom_ufs_detect_hardware(&hw)&&qcom_ufs_has_legacy(&hw,hw.capabilities),
		      "v6 keeps legacy doorbells when the match data requests them");
		hw.cfg=&sm8750_cfg;
		check(!qcom_ufs_detect_hardware(&hw)&&!qcom_ufs_has_legacy(&hw,hw.capabilities),
		      "v6 without the SM8550 match flag honors the removed capability");
		hw.cfg=&broken_legacy_cfg;
		hw.mcq_enabled=true;
		check(!qcom_ufs_has_legacy(&hw,hw.capabilities),
		      "MCQ ignores legacy doorbells even with the broken match flag");
		hw.mcq_enabled=false;
		hw.cfg=&sm8750_cfg;
		mmio_write32(hw.base+QCOM_UFS_HW_VERSION,0x70000000U);
		check(!qcom_ufs_detect_hardware(&hw)&&!qcom_ufs_has_legacy(&hw,hw.capabilities),
		      "v7 honors the removed legacy doorbell capability");
		mmio_write32(hw.base+QCOM_UFS_HW_VERSION,0x40000000U);
		check(!qcom_ufs_detect_hardware(&hw)&&!qcom_ufs_has_legacy(&hw,hw.capabilities),
		      "v4 does not inherit the later capability quirk");
		mmio_write32(hw.base+QCOM_UFS_HW_VERSION,0x50000000U);
		check(!qcom_ufs_detect_hardware(&hw),"restore the v5 gear policy fixture");
		fdt_setprop_string(ufs_test_tree,0,"limit-gear-rate","rate-b");
		check(!qcom_ufs_set_gear_limits(&hw)&&hw.rate==1,
		      "limit-gear-rate cannot lift the v5 HS-G5 Rate-A limit");
		fdt_delprop(ufs_test_tree,0,"limit-gear-rate");

		mmio_write32(hw.base+QCOM_UFS_HW_VERSION,0x20000000U);
		check(qcom_ufs_detect_hardware(&hw)==0&&qcom_ufs_phy_gear(&hw)==2,
		      "a pre-v4 PHY is always initialised at HS-G2");

		mmio_write32(hw.base+QCOM_UFS_HW_VERSION,0x50000000U);
		mmio_write32(hw.base+QCOM_UFS_PARAM0,5U<<4);
		mmio_write32(hw.base+QCOM_UFS_DEBUG_SPARE_CFG,3U<<4);
		check(!qcom_ufs_detect_hardware(&hw)&&
		      !(hw.quirks&QCOM_UFS_QUIRK_REINIT_MAX_GEAR)&&
		      !qcom_ufs_set_gear_limits(&hw)&&hw.gear==5&&
		      qcom_ufs_phy_gear(&hw)==4,
		      "a v5 host with a UFS 3.1 device powers the PHY at HS-G4");
		mmio_write32(hw.base+QCOM_UFS_DEBUG_SPARE_CFG,4U<<4);
		check(!qcom_ufs_detect_hardware(&hw)&&
		      qcom_ufs_phy_gear(&hw)==5,
		      "a UFS 4.0 device lets the v5 PHY run at HS-G5");
		mmio_write32(hw.base+QCOM_UFS_DEBUG_SPARE_CFG,0U);
		check(!qcom_ufs_detect_hardware(&hw)&&
		      (hw.quirks&QCOM_UFS_QUIRK_REINIT_MAX_GEAR),
		      "an unknown device version keeps the reinit quirk");

		check(qcom_ufs_hibern8_result(0,UFS_TX_FSM_HIBERN8)==0,
		      "a HIBERN8 MPHY state passes the post-enable check");
		check(qcom_ufs_hibern8_result(0,0)==EIO&&
		      qcom_ufs_hibern8_result(0,5)==5,
		      "an invalid MPHY state is reported with its value");
		check(qcom_ufs_hibern8_result(ETIMEDOUT,UFS_TX_FSM_HIBERN8)==ETIMEDOUT,
		      "a DME failure is propagated unchanged");
		check(QCOM_UFS_HBRN8_POLL_US<=100000U,
		      "the HIBERN8 poll is bounded to 100 ms");
		check(!qcom_ufs_dev_init_retry(3,0)&&
		      !qcom_ufs_dev_init_retry(3,ETIMEDOUT)&&
		      qcom_ufs_dev_init_retry(3,EIO)&&
		      !qcom_ufs_dev_init_retry(1,EIO),
		      "device init retries transport errors but not timeouts");
	}
	{
		clk_hw lifecycle_hw={.name="ufs-lifecycle-clock"};
		clk lifecycle_clk={.hw=&lifecycle_hw};
		memzero(&q,sizeof(q));
		q.clocks[0]=&lifecycle_clk,q.clock_count=1;
		q.enabled_clock_mask=BIT(0);
		check(!clk_prepare_enable(&lifecycle_clk)&&
		      lifecycle_hw.enable_count==1&&lifecycle_hw.prepare_count==1,
		      "prepare an enabled UFS core clock");
		qcom_ufs_disable_clocks(&q);
		check(!lifecycle_hw.enable_count&&!lifecycle_hw.prepare_count&&
		      !q.enabled_clock_mask,
		      "release balances a prepared UFS core clock");
		q.lane_clocks[0]=1;
		check(!qcom_ufs_enable_lane_clocks(&q)&&
		      lifecycle_hw.enable_count==1&&
		      (q.enabled_clock_mask&BIT(0)),
		      "re-enable the UFS lane clock after quiesce");
		qcom_ufs_disable_clocks(&q);
		check(!lifecycle_hw.enable_count&&!lifecycle_hw.prepare_count&&
		      !q.enabled_clock_mask,
		      "disable and re-enable leave the clock reference balanced");
		check(qcom_ufs_release_dma_safe(0)&&
			!qcom_ufs_release_dma_safe(ETIMEDOUT),
			"retain UFS DMA objects when controller quiesce fails");
		{
			static qcom_ufs release;
			memzero(&release,sizeof(release));
			memzero(&ufs_release_test_dma,sizeof(ufs_release_test_dma));
			memzero(ufs_test_registers,sizeof(ufs_test_registers));
			release.dev=&ufs_release_test_dma;
			release.base=ufs_test_registers;
			release.length=sizeof(ufs_test_registers);
			release.mmio_active=true;
			check(!qcom_ufs_alloc_dma(&release)&&release.descriptors&&
				release.bounce&&release.mcq_sq&&release.mcq_cq&&
				dma_device_has_mappings(&ufs_release_test_dma),
				"allocate live UFS DMA for the release test");
			mmio_write32(ufs_test_registers+UFS_REG_CAPABILITIES,0);
			mmio_write32(ufs_test_registers+UFS_REG_UTRL_DOORBELL,BIT(0));
			check(qcom_ufs_release(&release)==ETIMEDOUT&&
				release.descriptors&&release.bounce&&
				release.mcq_sq&&release.mcq_cq&&
				dma_device_has_mappings(&ufs_release_test_dma),
				"retain live UFS DMA when controller quiesce fails");
			mmio_write32(ufs_test_registers+UFS_REG_UTRL_DOORBELL,0);
			check(!qcom_ufs_release(&release)&&!release.descriptors&&
				!release.bounce&&!release.mcq_sq&&!release.mcq_cq&&
				!dma_device_has_mappings(&ufs_release_test_dma),
				"release UFS DMA after a retried quiesce succeeds");
		}
	}
	{
		qcom_ice ice = {
			.provider = true, .ready = true,
			.hardware_supported = true, .users = 1,
		};
		int release;

		/*
		 * Fault injection: an active profile refuses destroy; ICE must
		 * still be dropped and the retry must finish the cleanup.
		 */
		memzero(&q, sizeof(q));
		spinlock_init(&ice.lock);
		mutex_init(&ice.state_lock, "ufs-release-ice");
		q.crypto_initialized = true;
		q.ice = &ice;
		check(!blk_crypto_profile_init(&q.crypto_profile, 1),
		      "allocate a UFS crypto profile for the release test");
		q.crypto_profile.active_users = 1;
		release = qcom_ufs_release(&q);
		check(release == EBUSY && !q.ice && !ice.users &&
		      q.crypto_initialized,
		      "a failed profile destroy still drops the UFS ICE reference");
		q.crypto_profile.active_users = 0;
		check(!qcom_ufs_release(&q) && !q.crypto_initialized &&
		      !q.crypto_profile.initialized,
		      "a retried UFS release completes the interrupted cleanup");
	}
	check(!ufs_pci_probe_behavior_test(),
		"retain a PCI UFS binding when probe cleanup must be retried");

	unsigned key=0,asc=0,ascq=0;
	memzero(command.sense,sizeof(command.sense));
	command.sense[0]=0x70,command.sense[2]=5,command.sense[12]=0x24,command.sense[13]=1;
	command.sense_len=14;
	check(qcom_ufs_decode_sense(&command,&key,&asc,&ascq)&&key==5&&asc==0x24&&ascq==1,
		"decode fixed-format key ASC ASCQ without exporting sense payload");
	command.sense_len=13;
	check(!qcom_ufs_decode_sense(&command,&key,&asc,&ascq)&&
		qcom_ufs_decode_sense(&command,&key,&asc,NULL),
		"require the ASCQ byte without changing existing shorter sense consumers");
	command.sense[0]=0x72,command.sense[1]=6,command.sense[2]=0x29,command.sense[3]=2;
	command.sense_len=4;
	check(qcom_ufs_decode_sense(&command,&key,&asc,&ascq)&&key==6&&asc==0x29&&ascq==2,
		"decode descriptor-format key ASC ASCQ");
	command.sense_len=3;
	check(!qcom_ufs_decode_sense(&command,&key,&asc,&ascq)&&
		qcom_ufs_decode_sense(&command,&key,&asc,NULL),
		"reject truncated descriptor ASCQ but preserve key ASC consumers");
	command.sense_len=0;
	check(!qcom_ufs_decode_sense(&command,&key,&asc,&ascq)&&!qcom_ufs_decode_sense(NULL,&key,&asc,&ascq),
		"refuse empty or absent sense before reading fields");
	memzero(&command,sizeof(command));
	command.cdb_len=6,command.cdb[0]=0x03,command.cdb[4]=0x12;
	command.data=ufs_test_data,command.data_len=18,command.direction=SCSI_DATA_FROM_DEVICE;
	check(!qcom_ufs_rpmb_validate(&command),"permit only the exact startup REQUEST SENSE shape");
	for(unsigned byte=0;byte<6;byte++)for(unsigned bit=0;bit<8;bit++){
		command.cdb[byte]^=BIT(bit);
		check(qcom_ufs_rpmb_validate(&command)==EINVAL,"reject every changed startup CDB bit");
		command.cdb[byte]^=BIT(bit);
	}
	command.cdb_len=5;
	check(qcom_ufs_rpmb_validate(&command)==EINVAL,"reject a truncated startup CDB");
	command.cdb_len=12;
	check(qcom_ufs_rpmb_validate(&command)==EINVAL,"reject an extended startup CDB");
	command.cdb_len=6,command.direction=SCSI_DATA_TO_DEVICE;
	check(qcom_ufs_rpmb_validate(&command)==EINVAL,"reject startup sense with outbound DMA");
	command.direction=SCSI_DATA_FROM_DEVICE,command.data_len=17;
	check(qcom_ufs_rpmb_validate(&command)==EINVAL,"reject a short startup allocation");
	command.data_len=19;
	check(qcom_ufs_rpmb_validate(&command)==EINVAL,"reject a larger startup allocation");
	command.data_len=18,command.crypt_keyslot=(blk_crypto_keyslot*)&command;
	check(qcom_ufs_rpmb_validate(&command)==EINVAL,"reject encrypted RPMB startup sense");
	command.crypt_keyslot=NULL,command.data=NULL;
	check(qcom_ufs_rpmb_validate(&command)==EINVAL,"reject a missing startup data buffer");
	static device rpmb_dev={.id="ufs-rpmb-test"};
	static scsi_host host={.template=&ufs_test_rpmb_template,.registered=true,.online=true};
	host.hostdata=&q;
	mutex_init(&host.lock,"ufs-rpmb-test");
	memzero(ufs_test_descriptors,sizeof(ufs_test_descriptors));
	q.dev=&rpmb_dev,q.host=&host,q.online=true;
	q.bounce=ufs_test_bounce,q.bounce_dma=0x200000U;
	q.utrd=(qcom_ufs_utrd*)ufs_test_descriptors;
	q.request=ufs_test_descriptors+QCOM_UFS_UCD_OFFSET;
	q.response=q.request+QCOM_UFS_RESPONSE_OFFSET;
	q.prd=(qcom_ufs_prd*)(q.request+QCOM_UFS_PRDT_OFFSET);
	memzero(ufs_test_rpmb_frame,sizeof(ufs_test_rpmb_frame));
	ufs_test_rpmb_frame[511]=3;
	check(qcom_ufs_rpmb_submit(&q,true,ufs_test_rpmb_frame,RPMB_FRAME_SIZE)==EROFS&&
		!ufs_test_rpmb.calls&&!q.rpmb_sense_done,"reject RPMB writes before even startup sense");
	ufs_test_rpmb_frame[511]=4,ufs_test_rpmb_frame[507]=1;
#ifdef CONFIG_FULL_SELFTEST
	q.report_luns_test_fail_alloc=1;
	check(qcom_ufs_report_luns(&q,&lun_mask)==ENOMEM&&!host.lock.held,
		"REPORT LUNS state allocation failure leaves the host unlocked");
	q.report_luns_test_fail_alloc=2;
	check(qcom_ufs_report_luns(&q,&lun_mask)==ENOMEM&&!host.lock.held,
		"REPORT LUNS data allocation failure frees its state");
	q.rpmb_test_fail_alloc=1;
	check(qcom_ufs_rpmb_submit(&q,true,ufs_test_rpmb_frame,RPMB_FRAME_SIZE)==ENOMEM&&
		!q.rpmb_sense_done&&!ufs_test_rpmb.calls&&!host.lock.held,
		"RPMB allocation failure leaves startup unattempted and host unlocked");
#endif
	check(!qcom_ufs_rpmb_submit(&q,true,ufs_test_rpmb_frame,RPMB_FRAME_SIZE)&&
		!qcom_ufs_rpmb_submit(&q,false,ufs_test_rpmb_frame,RPMB_FRAME_SIZE)&&
		ufs_test_rpmb.sequence==0x03b5a2&&ufs_test_rpmb.sense==1&&ufs_test_rpmb.out==1&&ufs_test_rpmb.in==1,
		"clear startup UA once before the first OUT then IN with no extra command");
	check(!qcom_ufs_rpmb_submit(&q,true,ufs_test_rpmb_frame,RPMB_FRAME_SIZE)&&ufs_test_rpmb.sense==1&&
		ufs_test_rpmb.calls==4,"do not repeat startup sense on later RPMB commands");
	q.rpmb_sense_done=false;
	ufs_test_rpmb=(typeof(ufs_test_rpmb)){.fail_op=0x03};
	check(qcom_ufs_rpmb_submit(&q,true,ufs_test_rpmb_frame,RPMB_FRAME_SIZE)==EIO&&
		qcom_ufs_rpmb_submit(&q,true,ufs_test_rpmb_frame,RPMB_FRAME_SIZE)==EIO&&
		ufs_test_rpmb.calls==1&&!ufs_test_rpmb.out,"cache startup failure and block RPMB without retry");
	q.rpmb_sense_done=false;
	ufs_test_rpmb=(typeof(ufs_test_rpmb)){.short_sense=true};
	check(qcom_ufs_rpmb_submit(&q,true,ufs_test_rpmb_frame,RPMB_FRAME_SIZE)==EPROTO&&
		qcom_ufs_rpmb_submit(&q,true,ufs_test_rpmb_frame,RPMB_FRAME_SIZE)==EPROTO&&
		ufs_test_rpmb.calls==1&&!ufs_test_rpmb.out,"stop on truncated startup sense without retry");
	q.rpmb_sense_done=false;
	ufs_test_rpmb=(typeof(ufs_test_rpmb)){.descriptor=true};
	check(!qcom_ufs_rpmb_submit(&q,true,ufs_test_rpmb_frame,RPMB_FRAME_SIZE)&&
		ufs_test_rpmb.sequence==0x03b5,"accept a complete descriptor-format startup response");
	q.rpmb_sense_done=false;
	ufs_test_rpmb=(typeof(ufs_test_rpmb)){.fail_op=0xb5};
	check(qcom_ufs_rpmb_submit(&q,true,ufs_test_rpmb_frame,RPMB_FRAME_SIZE)==EIO&&
		ufs_test_rpmb.calls==2&&ufs_test_rpmb.sequence==0x03b5,"never retry a failed RPMB OUT");
	result=failed?EIO:0;
	log_info("=== Qualcomm UFS protocol self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return result;
}

REGISTER_DRIVER_SELFTEST(ufs_qcom_protocol,"ufs-qcom-protocol","Qualcomm UFS protocol self test",ufs_qcom_protocol_selftest,SELFTEST_DEFAULT);
