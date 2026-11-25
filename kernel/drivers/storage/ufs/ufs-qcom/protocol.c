/* SPDX-License-Identifier: GPL-2.0 */
#include"ufs-qcom.h"
#include<kernel/storage/scsi-readonly.h>
#include<crc.h>
#include<stdio.h>

static int qcom_ufs_dme_get(qcom_ufs*q,uint32_t attr,bool peer,uint32_t*out){
	return qcom_ufs_uic(q,peer?UFS_UIC_DME_PEER_GET:UFS_UIC_DME_GET,ufs_uic_mib(attr),0,0,out);
}

static int qcom_ufs_dme_set(qcom_ufs*q,uint32_t attr,uint32_t value){
	return qcom_ufs_uic(q,UFS_UIC_DME_SET,ufs_uic_mib(attr),0,value,NULL);
}

static int qcom_ufs_hce_start(qcom_ufs*q){
	uint32_t enable=UFS_HCE_ENABLE;
	int r=EIO;
	if(q->readonly_bound||q->readonly_window_open)return blk_readonly_refuse(&q->readonly);
	if(q->crypto_initialized)enable|=UFS_HCE_CRYPTO_GENERAL_ENABLE;
	for(unsigned attempt=0;attempt<3;attempt++){
		qcom_ufs_write(q,UFS_REG_CONTROLLER_ENABLE,0);
		if((r=qcom_ufs_wait(q,UFS_REG_CONTROLLER_ENABLE,UFS_HCE_ENABLE,0,100))!=0)continue;
		qcom_ufs_write(q,UFS_REG_INTERRUPT_ENABLE,0);
		qcom_ufs_write(q,UFS_REG_INTERRUPT_STATUS,UINT32_MAX);
		if(q->ice&&(r=qcom_ice_enable(q->ice))!=0)return r;
		qcom_ufs_write(q,UFS_REG_CONTROLLER_ENABLE,enable);
		usleep(100);
		if((r=qcom_ufs_wait(q,UFS_REG_CONTROLLER_ENABLE,UFS_HCE_ENABLE,UFS_HCE_ENABLE,1000))==0)break;
	}
	if(r){
		dev_error(
			q->dev,"UFS controller enable failed: HCE %#x HCS %#x",
			qcom_ufs_read(q,UFS_REG_CONTROLLER_ENABLE),qcom_ufs_read(q,UFS_REG_CONTROLLER_STATUS)
		);
		return r;
	}
	if(!q->crypto_initialized)return 0;
	return blk_crypto_reprogram_all_keys(&q->crypto_profile);
}

static int qcom_ufs_disable_local_lcc(qcom_ufs*q){
	if(q->hci_version==UFS_HCI_VERSION_10||q->hci_version==UFS_HCI_VERSION_11)return 0;
	return qcom_ufs_uic(q,UFS_UIC_DME_SET,ufs_uic_mib(UFS_PA_LOCAL_TX_LCC_ENABLE),0,0,NULL);
}

int qcom_ufs_check_hibern8(qcom_ufs*q){
	uint32_t fsm=0;
	unsigned spins=QCOM_UFS_HBRN8_POLL_US;
	int r;
	for(;;){
		r=qcom_ufs_dme_get(q,UFS_MPHY_TX_FSM_STATE,false,&fsm);
		if(r||fsm==UFS_TX_FSM_HIBERN8)break;
		if(!q->base)break;
		if(!--spins)break;
		usleep(1);
	}
	r=qcom_ufs_hibern8_result(r,fsm);
	if(r)
		dev_error(q->dev,"UFS MPHY TX FSM is not in HIBERN8: %s (state %#x)",
			  strerror(r),fsm);
	return r;
}

int qcom_ufs_setup_lists(qcom_ufs*q){
	dma_addr_t utrd,utmrd;
	uint32_t ready=UFS_HCS_UTRL_READY|UFS_HCS_UTMRL_READY|UFS_HCS_UIC_READY;
	int r;
	if(unlikely(!q||!q->base))return EINVAL;
	if (q->mcq_inflight)
		return EBUSY;
	if(q->capabilities&UFS_CAP_MCQ){
		r=qcom_ufs_setup_mcq(q);
		if(!r)return 0;
		if(r!=ENOTSUP)return r;
	}
	if (q->capabilities & UFS_CAP_LEGACY_REMOVED)
		return ENOTSUP;
	if(unlikely(q->length<UFS_REG_UTMRL_RUN_STOP+sizeof(uint32_t)))return ERANGE;
	if (q->capabilities & UFS_CAP_MCQ) {
		if (q->length < UFS_REG_MEM_CFG + sizeof(uint32_t))
			return ERANGE;
		qcom_ufs_write(q, UFS_REG_MEM_CFG,
			       qcom_ufs_read(q, UFS_REG_MEM_CFG) & ~UFS_MEM_CFG_MCQ_ENABLE);
	}
	if(unlikely(q->descriptors_dma>UINT64_MAX-QCOM_UFS_UTMRD_OFFSET))return EOVERFLOW;
	utrd=q->descriptors_dma;
	utmrd=q->descriptors_dma+QCOM_UFS_UTMRD_OFFSET;
	qcom_ufs_write(q,UFS_REG_UTRL_BASE_L,(uint32_t)utrd);
	qcom_ufs_write(q,UFS_REG_UTRL_BASE_H,(uint32_t)(utrd>>32));
	qcom_ufs_write(q,UFS_REG_UTMRL_BASE_L,(uint32_t)utmrd);
	qcom_ufs_write(q,UFS_REG_UTMRL_BASE_H,(uint32_t)(utmrd>>32));
	mem_barrier();
	if((r=qcom_ufs_wait(q,UFS_REG_CONTROLLER_STATUS,ready,ready,500))!=0)return r;
	qcom_ufs_write(q,UFS_REG_UTRL_RUN_STOP,1);
	qcom_ufs_write(q,UFS_REG_UTMRL_RUN_STOP,1);
	mem_barrier();
	return 0;
}

static int qcom_ufs_prepare_utrd_locked(qcom_ufs *q,
					unsigned int command_type,
					unsigned int direction,
					size_t length,
					blk_crypto_keyslot *keyslot,
					const uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE])
{
	dma_addr_t ucd;
	unsigned int slot, wire_type = command_type;
	if(unlikely(!q||!q->utrd||!q->prd))return EINVAL;
	if(unlikely(command_type>UFS_UTP_CMD_DEVICE_MANAGEMENT))return EINVAL;
	if(unlikely(direction>UFS_UTP_DIR_DEVICE_TO_HOST||(length&&direction==UFS_UTP_DIR_NONE)))return EINVAL;
	if(unlikely(length>QCOM_UFS_BOUNCE_SIZE))return E2BIG;
	if(unlikely(keyslot&&command_type!=UFS_UTP_CMD_SCSI))return EINVAL;
	if(unlikely(keyslot&&(!length||direction==UFS_UTP_DIR_NONE)))return EINVAL;
	if (q->hci_version != UFS_HCI_VERSION_10 &&
	    q->hci_version != UFS_HCI_VERSION_11)
		wire_type = UFS_UTP_CMD_NATIVE;
	ucd=q->descriptors_dma+QCOM_UFS_UCD_OFFSET;
	memzero(q->utrd,sizeof(*q->utrd));
	q->utrd->header[3] = (uint8_t)((wire_type << 4) | (direction << 1));
	q->utrd->header[8]=UFS_OCS_INVALID;
	if(keyslot){
		uint32_t lower,upper;
		if(unlikely(!q->crypto_initialized||!dun))return ENOTSUP;
		slot=blk_crypto_keyslot_index(keyslot);
		if(unlikely(slot>=q->crypto_profile.num_slots||slot>UINT8_MAX))
			return EINVAL;
		for(unsigned i=1;i<BLK_CRYPTO_DUN_ARRAY_SIZE;i++)
			if(unlikely(dun[i]))return EOVERFLOW;
		lower=ufs_le32((uint32_t)dun[0]);
		upper=ufs_le32((uint32_t)(dun[0]>>32));
		q->utrd->header[0]=(uint8_t)slot;
		q->utrd->header[2]=UFS_UTRD_CRYPTO_ENABLE;
		memcpy(q->utrd->header+4,&lower,sizeof(lower));
		memcpy(q->utrd->header+12,&upper,sizeof(upper));
	}else if(unlikely(dun))return EINVAL;
	q->utrd->command_desc_base=ufs_le64(ucd);
	q->utrd->response_upiu_length=ufs_le16(QCOM_UFS_UPIU_SIZE/4U);
	q->utrd->response_upiu_offset=ufs_le16(QCOM_UFS_RESPONSE_OFFSET/4U);
	q->utrd->prdt_length=ufs_le16(length?1U:0U);
	q->utrd->prdt_offset=ufs_le16(QCOM_UFS_PRDT_OFFSET/4U);
	if(length){
		q->prd->address=ufs_le64(q->bounce_dma);
		q->prd->reserved=0;
		q->prd->size=ufs_le32((uint32_t)length-1U);
	}
	return 0;
}

int qcom_ufs_prepare_utrd(qcom_ufs *q, unsigned int command_type,
			  unsigned int direction, size_t length,
			  blk_crypto_keyslot *keyslot,
			  const uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE])
{
	if (unlikely(!q || !q->utrd || !q->prd))
		return EINVAL;
	if (q->mcq_inflight)
		return EBUSY;
	return qcom_ufs_prepare_utrd_locked(q, command_type, direction, length,
					   keyslot, dun);
}

static void qcom_ufs_sync_for_cpu(qcom_ufs*q,unsigned direction,size_t length){
	dma_sync_single_for_cpu(q->dev,q->descriptors_dma,QCOM_UFS_DESC_SIZE,DMA_BIDIRECTIONAL);
	if(length&&direction==UFS_UTP_DIR_DEVICE_TO_HOST)
		dma_sync_single_for_cpu(q->dev,q->bounce_dma,length,DMA_FROM_DEVICE);
}

static uint32_t qcom_ufs_doorbell(qcom_ufs *q)
{
	if (q->mcq_enabled)
		return qcom_ufs_mcq_read(q, QCOM_UFS_MCQ_SQD, sizeof(uint32_t));
	if (!(q->capabilities & UFS_CAP_LEGACY_REMOVED))
		return qcom_ufs_read(q, UFS_REG_UTRL_DOORBELL);
	return 0;
}

static void qcom_ufs_log_transfer_failure(qcom_ufs*q,const char*stage,int error){
	dev_error(
		q->dev,
		"%s failed: %s, IS %#x HCS %#x doorbell %#x OCS %#x response %02x/%02x/%02x/%02x",
		stage,strerror(error),qcom_ufs_read(q,UFS_REG_INTERRUPT_STATUS),
		qcom_ufs_read(q, UFS_REG_CONTROLLER_STATUS), qcom_ufs_doorbell(q),
		q->utrd->header[8]&0x0fU,q->response[0],q->response[1],q->response[2],q->response[3]
	);
}

static int qcom_ufs_complete_mcq(qcom_ufs*q,unsigned direction,size_t length){
	qcom_ufs_cqe*cqe;
	dma_addr_t command_desc;
	uint32_t status,tail;
	uintn_t flags;
	int r;
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+QCOM_UFS_COMMAND_TIMEOUT_MS:0;
	uint64_t spins=(uint64_t)QCOM_UFS_COMMAND_TIMEOUT_MS*100000U;
	for(;;){
		tail = qcom_ufs_mcq_read(q, QCOM_UFS_MCQ_CQD, sizeof(uint32_t));
		if(tail%sizeof(*q->mcq_cq)||tail>=q->mcq_depth*sizeof(*q->mcq_cq))return EPROTO;
		q->mcq_cq_tail=tail/sizeof(*q->mcq_cq);
		if(q->mcq_cq_tail!=q->mcq_cq_head)break;
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!spins--))return ETIMEDOUT;
		cpu_relax();
	}
	dma_sync_single_for_cpu(q->dev, q->mcq_cq_dma,
				   sizeof(*q->mcq_cq) * q->mcq_depth, DMA_FROM_DEVICE);
	__atomic_signal_fence(__ATOMIC_ACQUIRE);
	cqe=&q->mcq_cq[q->mcq_cq_head];
	command_desc=ufs_le64(cqe->command_desc_base);
	if(!command_desc||((command_desc&~0x7fULL)!=((q->descriptors_dma+QCOM_UFS_UCD_OFFSET)&~0x7fULL)))return EPROTO;
	q->utrd->header[8]=cqe->overall_status&0x0fU;
	status=qcom_ufs_read(q,UFS_REG_INTERRUPT_STATUS);
	r=qcom_ufs_check_errors(q,status,false);
	qcom_ufs_write(q,UFS_REG_INTERRUPT_STATUS,status);
	q->mcq_cq[q->mcq_cq_head].command_desc_base=0;
	q->mcq_cq_head=(q->mcq_cq_head+1U)%q->mcq_depth;
	qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_CQD, 0,
			    q->mcq_cq_head * sizeof(*q->mcq_cq));
	mem_barrier();
	flags = spinlock_lock_irqsave(&q->mcq_lock);
	q->mcq_inflight = false;
	spinlock_unlock_irqrestore(&q->mcq_lock, flags);
	qcom_ufs_sync_for_cpu(q, direction, length);
	if(r)return r;
	return q->utrd->header[8]==UFS_OCS_SUCCESS?0:EIO;
}

static bool qcom_ufs_mcq_begin(qcom_ufs *q)
{
	uintn_t flags = spinlock_lock_irqsave(&q->mcq_lock);
	bool acquired = !q->mcq_inflight;

	if (acquired)
		q->mcq_inflight = true;
	spinlock_unlock_irqrestore(&q->mcq_lock, flags);
	return acquired;
}

static int qcom_ufs_issue(
	qcom_ufs*q,unsigned command_type,unsigned direction,size_t length,
	blk_crypto_keyslot*keyslot,const uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE]
){
	uint32_t status,ocs;
	qcom_ufs_utrd*slot;
	int r;
	if(unlikely(direction>UFS_UTP_DIR_DEVICE_TO_HOST||(length&&direction==UFS_UTP_DIR_NONE)))return EINVAL;
	if(unlikely(length>QCOM_UFS_BOUNCE_SIZE))return E2BIG;
	if (q->mcq_inflight)
		return EBUSY;
	if(!q->mcq_enabled){
		if(q->capabilities&UFS_CAP_LEGACY_REMOVED)return ENOTSUP;
		if(qcom_ufs_read(q,UFS_REG_UTRL_DOORBELL)&BIT(0))return EBUSY;
	}
	if((r=qcom_ufs_prepare_utrd(q,command_type,direction,length,keyslot,dun))!=0)return r;
	if((r=qcom_ufs_readonly_issue_locked(q,command_type,direction,length,keyslot,dun))!=0)return r;
	if(q->mcq_enabled){
		if (!qcom_ufs_mcq_begin(q))
			return EBUSY;
		memzero(q->response,QCOM_UFS_UPIU_SIZE);
		if(length)dma_sync_single_for_device(q->dev,q->bounce_dma,length,direction==UFS_UTP_DIR_HOST_TO_DEVICE?DMA_TO_DEVICE:DMA_FROM_DEVICE);
		dma_sync_single_for_device(q->dev,q->descriptors_dma,QCOM_UFS_DESC_SIZE,DMA_BIDIRECTIONAL);
		slot=&q->mcq_sq[q->mcq_sq_tail];
		memcpy(slot,q->utrd,sizeof(*slot));
		dma_sync_single_for_device(q->dev,q->mcq_sq_dma,sizeof(*q->mcq_sq)*q->mcq_depth,DMA_TO_DEVICE);
		q->mcq_sq_tail=(q->mcq_sq_tail+1U)%q->mcq_depth;
		mem_barrier();
		qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_SQD, sizeof(uint32_t),
				    q->mcq_sq_tail * sizeof(*q->mcq_sq));
		return qcom_ufs_complete_mcq(q,direction,length);
	}
	memzero(q->response,QCOM_UFS_UPIU_SIZE);
	if(length)dma_sync_single_for_device(q->dev,q->bounce_dma,length,direction==UFS_UTP_DIR_HOST_TO_DEVICE?DMA_TO_DEVICE:DMA_FROM_DEVICE);
	dma_sync_single_for_device(q->dev,q->descriptors_dma,QCOM_UFS_DESC_SIZE,DMA_BIDIRECTIONAL);
	qcom_ufs_write(q,UFS_REG_INTERRUPT_STATUS,UINT32_MAX);
	mem_barrier();
	qcom_ufs_write(q,UFS_REG_UTRL_DOORBELL,BIT(0));
	if((r=qcom_ufs_wait(q,UFS_REG_UTRL_DOORBELL,BIT(0),0,QCOM_UFS_COMMAND_TIMEOUT_MS))!=0){
		qcom_ufs_write(q,UFS_REG_UTRL_CLEAR,~(uint32_t)BIT(0));
		/* Slot zero cannot be reused while the controller can still DMA. */
		if(qcom_ufs_wait(q,UFS_REG_UTRL_DOORBELL,BIT(0),0,1000)!=0)
			return ETIMEDOUT;
		qcom_ufs_sync_for_cpu(q,direction,length);
		return r;
	}
	qcom_ufs_sync_for_cpu(q,direction,length);
	status=qcom_ufs_read(q,UFS_REG_INTERRUPT_STATUS);
	r=qcom_ufs_check_errors(q,status,false);
	qcom_ufs_write(q,UFS_REG_INTERRUPT_STATUS,status);
	if(r)return r;
	ocs=q->utrd->header[8]&0x0fU;
	return ocs==UFS_OCS_SUCCESS?0:EIO;
}

static int qcom_ufs_nop(qcom_ufs*q){
	int r=EIO;
	for(unsigned attempt=0;attempt<10;attempt++){
		if (q->mcq_inflight)
			return EBUSY;
		memzero(q->request,QCOM_UFS_UPIU_SIZE);
		q->request[0]=UFS_UPIU_NOP_OUT;
		r=qcom_ufs_issue(q,UFS_UTP_CMD_DEVICE_MANAGEMENT,UFS_UTP_DIR_NONE,0,NULL,NULL);
		if(!r&&(q->response[0]&UFS_UPIU_TRANSACTION_MASK)==UFS_UPIU_NOP_IN&&!q->response[3])
			return 0;
		if (q->mcq_inflight)
			break;
		usleep(1000);
	}
	r=r?:EPROTO;
	qcom_ufs_log_transfer_failure(q,"NOP OUT",r);
	return r;
}

int qcom_ufs_prepare_query_flag_idn(uint8_t request[QCOM_UFS_UPIU_SIZE],uint8_t opcode,uint8_t idn){
	if(unlikely(!request||(opcode!=UFS_QUERY_READ_FLAG&&opcode!=UFS_QUERY_SET_FLAG)))return EINVAL;
	memzero(request,QCOM_UFS_UPIU_SIZE);
	request[0]=UFS_UPIU_QUERY_REQ;
	request[5]=opcode==UFS_QUERY_READ_FLAG?UFS_QUERY_FUNC_READ:UFS_QUERY_FUNC_WRITE;
	request[12]=opcode;
	request[13]=idn;
	return 0;
}

int qcom_ufs_prepare_query_flag(uint8_t request[QCOM_UFS_UPIU_SIZE],uint8_t opcode){
	return qcom_ufs_prepare_query_flag_idn(request,opcode,UFS_QUERY_FDEVICEINIT);
}

int qcom_ufs_parse_query_flag(const uint8_t response[QCOM_UFS_UPIU_SIZE],uint8_t opcode,bool*value){
	uint32_t result;
	if(unlikely(!response||(opcode!=UFS_QUERY_READ_FLAG&&opcode!=UFS_QUERY_SET_FLAG)))return EINVAL;
	if(unlikely(opcode==UFS_QUERY_READ_FLAG&&!value))return EINVAL;
	if((response[0]&UFS_UPIU_TRANSACTION_MASK)!=UFS_UPIU_QUERY_RSP||response[3]||response[6])return EPROTO;
	memcpy(&result,response+20,sizeof(result));
	if(value)*value=!!ufs_be32(result);
	return 0;
}

int qcom_ufs_prepare_query_attr(uint8_t request[QCOM_UFS_UPIU_SIZE],
	uint8_t opcode,uint8_t idn,uint8_t index,uint8_t selector,uint8_t value){
	uint32_t encoded;
	if(!request||(opcode!=UFS_QUERY_READ_ATTR&&opcode!=UFS_QUERY_WRITE_ATTR)||
		idn!=UFS_QUERY_ATTR_IDN_BOOT_LU_EN||index||selector||
		(opcode==UFS_QUERY_WRITE_ATTR&&(value<1U||value>2U)))return EINVAL;
	memzero(request,QCOM_UFS_UPIU_SIZE);
	request[0]=UFS_UPIU_QUERY_REQ;
	request[5]=opcode==UFS_QUERY_READ_ATTR?UFS_QUERY_FUNC_READ:UFS_QUERY_FUNC_WRITE;
	request[12]=opcode;
	request[13]=idn;
	request[14]=index;
	request[15]=selector;
	encoded=ufs_be32(value);
	memcpy(request+16,&encoded,sizeof(encoded));
	return 0;
}

int qcom_ufs_parse_query_attr(const uint8_t response[QCOM_UFS_UPIU_SIZE],
	uint8_t opcode,uint8_t idn,uint8_t index,uint8_t selector,uint8_t *value){
	uint32_t encoded;
	uint8_t result;
	if(!response||(opcode!=UFS_QUERY_READ_ATTR&&opcode!=UFS_QUERY_WRITE_ATTR)||
		idn!=UFS_QUERY_ATTR_IDN_BOOT_LU_EN||index||selector||
		(opcode==UFS_QUERY_READ_ATTR&&!value))return EINVAL;
	if((response[0]&UFS_UPIU_TRANSACTION_MASK)!=UFS_UPIU_QUERY_RSP||
		response[3]||response[6])return EPROTO;
	if(opcode==UFS_QUERY_WRITE_ATTR)return 0;
	memcpy(&encoded,response+20,sizeof(encoded));
	result=(uint8_t)ufs_be32(encoded);
	if(result<1U||result>2U)return EPROTO;
	if(value)*value=result;
	return 0;
}

static int qcom_ufs_query_attr_locked(qcom_ufs*q,uint8_t opcode,uint8_t value,
	uint8_t *result){
	int r=EIO;
	for(unsigned attempt=0;attempt<QCOM_UFS_QUERY_RETRIES;attempt++){
		if(q->mcq_inflight)return EBUSY;
		if((r=qcom_ufs_prepare_query_attr(q->request,opcode,
			UFS_QUERY_ATTR_IDN_BOOT_LU_EN,0,0,value)))return r;
		r=qcom_ufs_issue(q,UFS_UTP_CMD_DEVICE_MANAGEMENT,UFS_UTP_DIR_NONE,
			0,NULL,NULL);
		if(!r)r=qcom_ufs_parse_query_attr(q->response,opcode,
			UFS_QUERY_ATTR_IDN_BOOT_LU_EN,0,0,result);
		if(!r)return 0;
		if(q->mcq_inflight)break;
		if(attempt+1U<QCOM_UFS_QUERY_RETRIES)usleep(100);
	}
	qcom_ufs_log_transfer_failure(q,opcode==UFS_QUERY_READ_ATTR?
		"read bBootLunEn":"write bBootLunEn",r);
	return r;
}

int qcom_ufs_boot_lun_read(qcom_ufs*q,uint8_t *value){
	int r;
	if(!q||!q->host||!value)return EINVAL;
	if((r=mutex_lock(&q->host->lock))!=0)return r;
	if(!q->online||!q->host->registered||!q->host->online)r=ENODEV;
	else r=qcom_ufs_query_attr_locked(q,UFS_QUERY_READ_ATTR,0,value);
	mutex_unlock(&q->host->lock);
	return r;
}

int qcom_ufs_boot_lun_write(qcom_ufs*q,uint8_t value){
	uint8_t before,after;
	int r;
	if(!q||!q->host||value<1U||value>2U)return EINVAL;
	if((r=mutex_lock(&q->host->lock))!=0)return r;
	if(!q->online||!q->host->registered||!q->host->online){r=ENODEV;goto out;}
	if((r=qcom_ufs_query_attr_locked(q,UFS_QUERY_READ_ATTR,0,&before))!=0)
		goto out;
	if((r=qcom_ufs_query_attr_locked(q,UFS_QUERY_WRITE_ATTR,value,NULL))!=0)
		goto out;
	r=qcom_ufs_query_attr_locked(q,UFS_QUERY_READ_ATTR,0,&after);
	if(!r&&after!=value)r=EILSEQ;
out:
	mutex_unlock(&q->host->lock);
	return r;
}

static int qcom_ufs_query_flag(qcom_ufs*q,uint8_t opcode,bool*value){
	const char*stage=opcode==UFS_QUERY_READ_FLAG?"read fDeviceInit":"set fDeviceInit";
	int r=EIO;
	for(unsigned attempt=0;attempt<QCOM_UFS_QUERY_RETRIES;attempt++){
		if (q->mcq_inflight)
			return EBUSY;
		if((r=qcom_ufs_prepare_query_flag(q->request,opcode))!=0)return r;
		r=qcom_ufs_issue(q,UFS_UTP_CMD_DEVICE_MANAGEMENT,UFS_UTP_DIR_NONE,0,NULL,NULL);
		if(!r)r=qcom_ufs_parse_query_flag(q->response,opcode,value);
		if(!r)return 0;
		if (q->mcq_inflight)
			break;
		if(attempt+1U<QCOM_UFS_QUERY_RETRIES)usleep(100);
	}
	qcom_ufs_log_transfer_failure(q,stage,r);
	return r;
}

/* READ FLAG query of one device flag (the caller holds the host lock). */
static int qcom_ufs_read_flag(qcom_ufs*q,uint8_t idn,bool*value){
	int r=EIO;
	for(unsigned attempt=0;attempt<QCOM_UFS_QUERY_RETRIES;attempt++){
		if (q->mcq_inflight)
			return EBUSY;
		if((r=qcom_ufs_prepare_query_flag_idn(q->request,UFS_QUERY_READ_FLAG,idn))!=0)return r;
		r=qcom_ufs_issue(q,UFS_UTP_CMD_DEVICE_MANAGEMENT,UFS_UTP_DIR_NONE,0,NULL,NULL);
		if(!r)r=qcom_ufs_parse_query_flag(q->response,UFS_QUERY_READ_FLAG,value);
		if(!r)return 0;
		if (q->mcq_inflight)
			break;
		if(attempt+1U<QCOM_UFS_QUERY_RETRIES)usleep(100);
	}
	qcom_ufs_log_transfer_failure(q,"read write-protect flag",r);
	return r;
}

/* READ DESCRIPTOR query; the descriptor arrives in the response's data segment. */
static int qcom_ufs_read_descriptor(
	qcom_ufs*q,uint8_t idn,uint8_t index,uint8_t*out,size_t capacity,size_t*length
){
	size_t received;
	int r=EIO;
	for(unsigned attempt=0;attempt<QCOM_UFS_QUERY_RETRIES;attempt++){
		if (q->mcq_inflight)
			return EBUSY;
		memzero(q->request,QCOM_UFS_UPIU_SIZE);
		q->request[0]=UFS_UPIU_QUERY_REQ;
		q->request[5]=UFS_QUERY_FUNC_READ;
		q->request[12]=UFS_QUERY_READ_DESC;
		q->request[13]=idn;
		q->request[14]=index;
		q->request[19]=UFS_DESC_MAX_SIZE;
		r=qcom_ufs_issue(q,UFS_UTP_CMD_DEVICE_MANAGEMENT,UFS_UTP_DIR_NONE,0,NULL,NULL);
		if(!r&&((q->response[0]&UFS_UPIU_TRANSACTION_MASK)!=UFS_UPIU_QUERY_RSP||q->response[3]||q->response[6]))
			r=EPROTO;
		if(!r){
			received=(size_t)q->response[10]<<8|q->response[11];
			if(received>UFS_DESC_MAX_SIZE)received=UFS_DESC_MAX_SIZE;
			if(received>capacity)received=capacity;
			memcpy(out,q->response+UFS_QUERY_DATA_OFFSET,received);
			*length=received;
			return 0;
		}
		if (q->mcq_inflight)
			break;
		if(attempt+1U<QCOM_UFS_QUERY_RETRIES)usleep(100);
	}
	return r;
}

/*
 * As ABL's BoardSerialNum() for a UFS root device: the CRC32 of the device's
 * serial-number string descriptor, in lower-case hex.
 */
int qcom_ufs_board_serial(qcom_ufs*q,char*serial,size_t capacity){
	uint8_t descriptor[UFS_DESC_MAX_SIZE];
	size_t length=0;
	uint8_t index;
	int r;
	if(unlikely(!q||!serial||capacity<9U))return EINVAL;
	if((r=qcom_ufs_read_descriptor(q,UFS_DESC_IDN_DEVICE,0,descriptor,sizeof(descriptor),&length))!=0)return r;
	if(length<=UFS_DEVICE_DESC_SERIAL_INDEX||descriptor[0]<=UFS_DEVICE_DESC_SERIAL_INDEX)return EPROTO;
	index=descriptor[UFS_DEVICE_DESC_SERIAL_INDEX];
	if((r=qcom_ufs_read_descriptor(q,UFS_DESC_IDN_STRING,index,descriptor,sizeof(descriptor),&length))!=0)return r;
	if(length<2U||descriptor[1]!=UFS_DESC_IDN_STRING||descriptor[0]<2U||descriptor[0]>length)return EPROTO;
	/* ABL's CardInfo serial is the descriptor body: the UTF-16BE text without bLength and the IDN. */
	(void)snprintf(serial,capacity,"%x",crc32(descriptor+2,descriptor[0]-2U));
	return 0;
}

static int qcom_ufs_device_init(qcom_ufs*q){
	bool active=true;
	unsigned retries=3U;
	int r;
	do{
		r=qcom_ufs_nop(q);
	}while(qcom_ufs_dev_init_retry(retries--,r));
	if(r)return r;
	q->readonly_device_init=!q->online&&!q->readonly_init_set;
	r=qcom_ufs_query_flag(q,UFS_QUERY_SET_FLAG,NULL);
	q->readonly_device_init=false;
	if(r)return r;
	for(unsigned elapsed=0;elapsed<1500;elapsed++){
		if((r=qcom_ufs_query_flag(q,UFS_QUERY_READ_FLAG,&active))!=0)return r;
		if(!active)return 0;
		usleep(1000);
	}
	qcom_ufs_log_transfer_failure(q,"fDeviceInit completion",EBUSY);
	return EBUSY;
}

int qcom_ufs_unipro_clock_values(
	uint32_t version,uint64_t rate,uint32_t*cycles,uint32_t*cycles_40ns
){
	uint64_t count=rate/1000000U+(rate%1000000U!=0);
	if(!cycles||!cycles_40ns)return EINVAL;
	if(!count||count>((version>>28)>=4?0xfffU:QCOM_UFS_CORE_CLK_MASK))return ERANGE;
	*cycles=(uint32_t)count;
	*cycles_40ns=0;
	if((version>>28)<4)return 0;
	switch(count){
		case 403:*cycles_40ns=16;break;
		case 300:*cycles_40ns=12;break;
		case 202:*cycles_40ns=8;break;
		case 150:*cycles_40ns=6;break;
		case 100:*cycles_40ns=4;break;
		case 75:*cycles_40ns=3;break;
		case 38:*cycles_40ns=2;break;
		default:return EINVAL;
	}
	return 0;
}

int qcom_ufs_configure_unipro_clock(qcom_ufs*q){
	uint32_t cycles,cycles_40ns,reg;
	int r;
	r=qcom_ufs_unipro_clock_values(
		q->hw_version,q->unipro_rate?:150000000U,&cycles,&cycles_40ns
	);
	if(r)return r;
	if((r=qcom_ufs_dme_get(q,QCOM_UFS_DME_CORE_CLK_CTRL,false,&reg))!=0)
		return r;
	reg&=~QCOM_UFS_CORE_CLK_DIV_EN;
	if((q->hw_version>>28)>=4)
		reg=(reg&~QCOM_UFS_CORE_CLK_MASK_V4)|(cycles<<16);
	else reg=(reg&~QCOM_UFS_CORE_CLK_MASK)|cycles;
	if((r=qcom_ufs_dme_set(q,QCOM_UFS_DME_CORE_CLK_CTRL,reg))!=0||(q->hw_version>>28)<4)return r;
	if((r=qcom_ufs_dme_get(q,QCOM_UFS_PA_CORE_CLK_40NS,false,&reg))!=0)
		return r;
	return qcom_ufs_dme_set(q,QCOM_UFS_PA_CORE_CLK_40NS,(reg&~0x7fU)|cycles_40ns);
}

static int qcom_ufs_enable_rx_linecfg(qcom_ufs*q){
	phy_configure_opts_ufs config={
		.set_rx_linecfg=true,
		.rx_linecfg_enabled=true,
	};
	int r=phy_configure(q->generic_phy,&config);
	return r==ENOTSUP?0:r;
}

static int qcom_ufs_prepare_link_startup(qcom_ufs*q){
	uint32_t config;
	int r;
	if((r=qcom_ufs_hce_start(q))!=0)return r;
	if(q->cfg->firmware_managed)return 0;
	if((r=qcom_ufs_check_hibern8(q))!=0)return r;
	if((r=qcom_ufs_enable_rx_linecfg(q))!=0)return r;
	if((r=qcom_ufs_configure_unipro_clock(q))!=0)
		dev_warn(q->dev,"cannot configure UniPro clock: %s",strerror(r));
	config=qcom_ufs_read(q,QCOM_UFS_CFG2)|QCOM_UFS_CFG2_CGC_EN_ALL;
	qcom_ufs_write(q,QCOM_UFS_CFG2,config);
	return qcom_ufs_disable_local_lcc(q);
}

static int qcom_ufs_link_startup(qcom_ufs*q){
	unsigned required=(qcom_ufs_read(q,UFS_REG_CONTROLLER_STATUS)&UFS_HCS_DEVICE_PRESENT)?1U:2U;
	unsigned completed=0;
	int r=EIO;
	for(unsigned attempt=0;attempt<4&&completed<required;attempt++){
		r=qcom_ufs_uic(q,UFS_UIC_DME_LINK_STARTUP,0,0,0,NULL);
		if(!r){
			if(!(qcom_ufs_read(q,UFS_REG_CONTROLLER_STATUS)&UFS_HCS_DEVICE_PRESENT)){
				dev_error(q->dev,"UFS link startup completed without a detected device");
				return ENODEV;
			}
			completed++;
		}else if(attempt+1U<4U){
			if((r=qcom_ufs_prepare_link_startup(q))!=0)return r;
		}
		usleep(1000);
	}
	if(completed==required)return 0;
	r=r?:ENODEV;
	dev_error(
		q->dev,
		"UFS link startup completed %u of %u passes: %s; IS %#x HCS %#x ARG2 %#x ARG3 %#x",
		completed,required,strerror(r),qcom_ufs_read(q,UFS_REG_INTERRUPT_STATUS),
		qcom_ufs_read(q,UFS_REG_CONTROLLER_STATUS),qcom_ufs_read(q,UFS_REG_UIC_ARG2),qcom_ufs_read(q,UFS_REG_UIC_ARG3)
	);
	return r;
}

static int qcom_ufs_configure_hs(qcom_ufs*q){
	uint32_t connected_tx,connected_rx,local_gear,peer_gear;
	unsigned lanes,gear;
	int r;
	if((r=qcom_ufs_dme_get(q,UFS_PA_CONNECTED_TX_LANES,false,&connected_tx))!=0)return r;
	if((r=qcom_ufs_dme_get(q,UFS_PA_CONNECTED_RX_LANES,false,&connected_rx))!=0)return r;
	if((r=qcom_ufs_dme_get(q,UFS_PA_MAX_RX_HS_GEAR,false,&local_gear))!=0)return r;
	if((r=qcom_ufs_dme_get(q,UFS_PA_MAX_RX_HS_GEAR,true,&peer_gear))!=0)return r;
	if(!local_gear||!peer_gear)return ENOTSUP;
	lanes=MIN(q->lanes,MIN(connected_tx,connected_rx));
	gear=MIN(q->gear,MIN(local_gear,peer_gear));
	if(!lanes||!gear)return EINVAL;
#define UFS_SET(_attr,_value) \
	do{ \
		if((r=qcom_ufs_dme_set(q,(_attr),(_value)))!=0) \
			return r; \
	}while(0)
	UFS_SET(UFS_PA_RX_GEAR,gear);
	UFS_SET(UFS_PA_ACTIVE_RX_LANES,lanes);
	UFS_SET(UFS_PA_RX_TERMINATION,1);
	UFS_SET(UFS_PA_TX_GEAR,gear);
	UFS_SET(UFS_PA_ACTIVE_TX_LANES,lanes);
	UFS_SET(UFS_PA_TX_TERMINATION,1);
	UFS_SET(UFS_PA_HS_SERIES,q->rate);
	UFS_SET(UFS_PA_PWR_USER_DATA0,UFS_TIMEOUT_FC0);
	UFS_SET(UFS_PA_PWR_USER_DATA1,UFS_TIMEOUT_TC0);
	UFS_SET(UFS_PA_PWR_USER_DATA2,UFS_TIMEOUT_AFC0);
	UFS_SET(UFS_PA_PWR_USER_DATA3,UFS_TIMEOUT_FC0);
	UFS_SET(UFS_PA_PWR_USER_DATA4,UFS_TIMEOUT_TC0);
	UFS_SET(UFS_PA_PWR_USER_DATA5,UFS_TIMEOUT_AFC0);
	UFS_SET(UFS_DME_LOCAL_FC0_TIMEOUT,UFS_TIMEOUT_FC0);
	UFS_SET(UFS_DME_LOCAL_TC0_TIMEOUT,UFS_TIMEOUT_TC0);
	UFS_SET(UFS_DME_LOCAL_AFC0_TIMEOUT,UFS_TIMEOUT_AFC0);
	if(!q->cfg->generic&&(r=qcom_ufs_update(
		q,QCOM_UFS_CFG1,QCOM_UFS_DEV_REF_CLK_EN,QCOM_UFS_DEV_REF_CLK_EN
	))!=0)return r;
	if(!q->cfg->generic&&(q->hw_version>>28)>=4)
		UFS_SET(UFS_PA_TX_HS_ADAPT_TYPE,gear>=4?UFS_PA_INITIAL_ADAPT:UFS_PA_NO_ADAPT);
	usleep(1);
	UFS_SET(UFS_PA_POWER_MODE,0x11U);
#undef UFS_SET
	q->gear=gear,q->lanes=lanes,q->hs_mode=true;
	dev_info(q->dev,"UFS link HS-G%u Rate-%c, %u lane%s",gear,q->rate==1?'A':'B',lanes,lanes==1?"":"s");
	return 0;
}

int qcom_ufs_quiesce(qcom_ufs*q){
	uint32_t capabilities;
	int r = 0, stopped;
	if(unlikely(!q||!q->mmio_active))return 0;
	capabilities = qcom_ufs_read(q, UFS_REG_CAPABILITIES);
	qcom_ufs_write(q,UFS_REG_INTERRUPT_ENABLE,0);
	if(q->mcq_enabled){
		qcom_ufs_write(q,UFS_REG_MEM_CFG,qcom_ufs_read(q,UFS_REG_MEM_CFG)&~UFS_MEM_CFG_MCQ_ENABLE);
		qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_CONFIG, UFS_MCQ_REG_SQATTR, 0);
		qcom_ufs_mcq_write(q, QCOM_UFS_MCQ_CONFIG, UFS_MCQ_REG_CQATTR, 0);
	}
	if (!(capabilities & UFS_CAP_LEGACY_REMOVED)) {
		if (qcom_ufs_read(q, UFS_REG_UTRL_DOORBELL) & BIT(0)) {
			qcom_ufs_write(q, UFS_REG_UTRL_CLEAR, ~(uint32_t)BIT(0));
			r = qcom_ufs_wait(q, UFS_REG_UTRL_DOORBELL, BIT(0), 0, 1000);
		}
		qcom_ufs_write(q, UFS_REG_UTRL_RUN_STOP, 0);
	}
	qcom_ufs_write(q,UFS_REG_UTMRL_RUN_STOP,0);
	qcom_ufs_write(q,UFS_REG_CONTROLLER_ENABLE,0);
	stopped = qcom_ufs_wait(q, UFS_REG_CONTROLLER_ENABLE, UFS_HCE_ENABLE, 0, 100);
	if (!stopped) {
		q->mcq_enabled = false;
		q->mcq_inflight = false;
	}
	return stopped ?: r;
}

bool qcom_ufs_release_dma_safe(int quiesce_error){
	return quiesce_error==0;
}

int qcom_ufs_hw_init(qcom_ufs*q){
	qcom_ufs_bw max=qcom_ufs_bw_table[QCOM_UFS_BW_MAX][0][0];
	bool was_online=q->online;
	int r;
	if(q->readonly.enabled&&(blk_readonly_stopped(&q->readonly)||q->readonly_init_set||
		q->readonly_bound||q->readonly_finished||q->readonly_fs_verified||
		q->readonly_s11_used||q->readonly_stage||q->readonly_window_open||
		q->readonly_window_closing))return blk_readonly_refuse(&q->readonly);
	q->online=false,q->hs_mode=false;
	if(q->icc_ddr&&(r=qcom_ufs_icc_set_bw(q,max.mem,max.cfg))!=0)
		return r;
	if (was_online || q->mcq_enabled || q->mcq_inflight) {
		r = qcom_ufs_quiesce(q);
		if (r)
			return r;
	}
	qcom_ufs_disable_lane_clocks(q);
	if(q->phy_powered)phy_power_off(q->generic_phy),q->phy_powered=false;
	if(q->phy_initialized)phy_exit(q->generic_phy),q->phy_initialized=false;
	if(q->core_reset){
		if((r=reset_control_assert(q->core_reset))!=0)return r;
		usleep(200);
		if((r=reset_control_deassert(q->core_reset))!=0)return r;
		usleep(1000);
	}
	if((r=qcom_ufs_device_reset(q))!=0)return r;
	if((r=qcom_ufs_detect_hardware(q))!=0)return r;
	if((r=qcom_ufs_crypto_init(q))!=0)return r;
	if((r=qcom_ufs_validate_dma(q))!=0)return r;
	// a missing property reads as 0, so the default comes after
	if(of_read_u32(&q->dev->of,"lanes-per-direction",&q->lanes))q->lanes=2;
	if(!q->lanes||q->lanes>2)return EINVAL;
	if((r=qcom_ufs_set_gear_limits(q))!=0)return r;
	q->phy_gear=qcom_ufs_phy_gear(q);
	if(!q->cfg->firmware_managed){
		if((r=phy_init(q->generic_phy))!=0)return r;
		q->phy_initialized=true;
		if((r=phy_set_mode(
			q->generic_phy,q->rate==1?PHY_MODE_UFS_HS_A:PHY_MODE_UFS_HS_B,
			q->phy_gear
		))!=0)return r;
		if((r=phy_power_on(q->generic_phy))!=0)return r;
		q->phy_powered=true;
		if((r=qcom_ufs_enable_lane_clocks(q))!=0)return r;
	}
	if(!q->cfg->generic){
		if((r=qcom_ufs_update(q,QCOM_UFS_CFG1,QCOM_UFS_QUNIPRO_SEL,QCOM_UFS_QUNIPRO_SEL))!=0)return r;
		if((q->hw_version>>28)>=5)
			(void)qcom_ufs_update(q,QCOM_UFS_CFG0,QCOM_UFS_QUNIPRO_G4_SEL,0);
		if(q->core_rate)
			qcom_ufs_write(q,QCOM_UFS_SYS1CLK_1US,(uint32_t)MAX(q->core_rate/1000000U,1U));
	}
	if((r=qcom_ufs_prepare_link_startup(q))!=0)return r;
	if((r=qcom_ufs_link_startup(q))!=0)return r;
	if((r=qcom_ufs_setup_lists(q))!=0){
		dev_error(q->dev,"UFS transfer request lists did not become ready: %s",strerror(r));
		return r;
	}
	if((r=qcom_ufs_device_init(q))!=0)return r;
	if((r=qcom_ufs_configure_hs(q))!=0)
		dev_warn(q->dev,"remaining in PWM mode: %s",strerror(r));
	else if(q->icc_ddr&&(r=qcom_ufs_icc_update_bw(q))!=0)
		dev_warn(q->dev,"keeping maximum UFS interconnect vote: %s",strerror(r));
	q->online=true;
	return 0;
}

int qcom_ufs_scsi_complete(qcom_ufs*q,scsi_command*cmd){
	uint32_t residual;
	uint16_t sense_length,data_segment,available;
	uint8_t status;
	bool invalid,inquiry_overflow;
	if(unlikely(!q||!q->response||!cmd||(!q->bounce&&cmd->data_len)))return EINVAL;
	cmd->resid=cmd->data_len,cmd->sense_len=0;
	memzero(cmd->sense,sizeof(cmd->sense));
	invalid=(q->response[0]&UFS_UPIU_TRANSACTION_MASK)!=UFS_UPIU_RESPONSE;
	invalid|=q->response[3]!=0;
	if(unlikely(invalid))return EPROTO;
	status=q->response[7];
	cmd->status=status;
	if (status == UFS_SCSI_STATUS_GOOD && q->response[6])
		return EIO;
	inquiry_overflow=cmd->cdb[0]==SCSI_OP_INQUIRY&&
		(q->response[1]&UFS_UPIU_FLAG_OVERFLOW);
	memcpy(&residual,q->response+12,sizeof(residual));
	residual=ufs_be32(residual);
	if(unlikely((q->response[1]&UFS_UPIU_FLAG_OVERFLOW)&&!inquiry_overflow))return EOVERFLOW;
	if(unlikely(residual>cmd->data_len)){
		if(!inquiry_overflow)return EOVERFLOW;
		residual=0;
	}
	if(inquiry_overflow)residual=0;
	cmd->resid=residual;
	if(cmd->direction==SCSI_DATA_FROM_DEVICE&&cmd->data_len)
		memcpy(cmd->data,q->bounce,cmd->data_len-residual);
	if(status==UFS_SCSI_STATUS_GOOD)return 0;
	memcpy(&data_segment,q->response+10,sizeof(data_segment));
	data_segment=ufs_be16(data_segment);
	/* Validate both lengths before copying sense bytes. */
	if(data_segment){
		if(data_segment<sizeof(sense_length))return EPROTO;
		memcpy(&sense_length,q->response+QCOM_UFS_RESPONSE_DATA_OFFSET,sizeof(sense_length));
		sense_length=ufs_be16(sense_length);
		available=QCOM_UFS_UPIU_SIZE-QCOM_UFS_SENSE_DATA_OFFSET;
		available=MIN(available,(uint16_t)(data_segment-sizeof(sense_length)));
		if(sense_length>available)return EPROTO;
		sense_length=MIN(sense_length,(uint16_t)MIN(QCOM_UFS_SENSE_SIZE,SCSI_SENSE_SIZE));
		memcpy(cmd->sense,q->response+QCOM_UFS_SENSE_DATA_OFFSET,sense_length);
		cmd->sense_len=sense_length;
	}
	if(status==UFS_SCSI_STATUS_CHECK_CONDITION&&cmd->cdb[0]==SCSI_OP_INQUIRY)return ENODEV;
	return EIO;
}

static uint32_t qcom_ufs_upiu_word(const uint8_t*upiu,unsigned offset){
	uint32_t word;
	memcpy(&word,upiu+offset,sizeof(word));
	return ufs_be32(word);
}

static void qcom_ufs_log_scsi_failure_state(qcom_ufs*q,const scsi_command*cmd,
	const char*stage,int error,const uint8_t*response,uint8_t ocs,
	uint32_t interrupt_status,uint32_t controller_status,uint32_t doorbell){
	if(!response){
		response=q->response;
		ocs=q->utrd->header[8]&0x0fU;
		interrupt_status=qcom_ufs_read(q,UFS_REG_INTERRUPT_STATUS);
		controller_status=qcom_ufs_read(q,UFS_REG_CONTROLLER_STATUS);
		doorbell=qcom_ufs_doorbell(q);
	}
	dev_error(
		q->dev,
		"SCSI %s failed: LUN %u CDB %02x %02x %02x %02x %02x %02x %02x %02x "
		"%02x %02x %02x %02x %02x %02x %02x %02x: %s; OCS %#x IS %#x HCS %#x doorbell %#x",
		stage,cmd->device->lun,
		cmd->cdb[0],cmd->cdb[1],cmd->cdb[2],cmd->cdb[3],cmd->cdb[4],cmd->cdb[5],
		cmd->cdb[6],cmd->cdb[7],cmd->cdb[8],cmd->cdb[9],cmd->cdb[10],cmd->cdb[11],
		cmd->cdb[12],cmd->cdb[13],cmd->cdb[14],cmd->cdb[15],strerror(error),
		ocs,interrupt_status,controller_status,doorbell
	);
	dev_error(
		q->dev,
		"SCSI response UPIU: %08x %08x %08x %08x %08x %08x %08x %08x",
		qcom_ufs_upiu_word(response,0),qcom_ufs_upiu_word(response,4),
		qcom_ufs_upiu_word(response,8),qcom_ufs_upiu_word(response,12),
		qcom_ufs_upiu_word(response,16),qcom_ufs_upiu_word(response,20),
		qcom_ufs_upiu_word(response,24),qcom_ufs_upiu_word(response,28)
	);
}

static void qcom_ufs_log_scsi_failure(qcom_ufs*q,const scsi_command*cmd,const char*stage,int error){
	qcom_ufs_log_scsi_failure_state(q,cmd,stage,error,NULL,0,0,0,0);
}

bool qcom_ufs_decode_sense(const scsi_command*cmd,unsigned*key,unsigned*asc,unsigned*ascq){
	if(!cmd||!key||!asc||!cmd->sense_len)return false;
	unsigned response=cmd->sense[0]&0x7fU;
	if(response==0x70U||response==0x71U){
		if(cmd->sense_len<(ascq?14U:13U))return false;
		*key=cmd->sense[2]&0x0fU,*asc=cmd->sense[12];
		if(ascq)*ascq=cmd->sense[13];
	}else if(response==0x72U||response==0x73U){
		if(cmd->sense_len<(ascq?4U:3U))return false;
		*key=cmd->sense[1]&0x0fU,*asc=cmd->sense[2];
		if(ascq)*ascq=cmd->sense[3];
	}else return false;
	return true;
}

static bool qcom_ufs_report_luns_unsupported(const scsi_command*cmd){
	unsigned key,asc;
	return qcom_ufs_decode_sense(cmd,&key,&asc,NULL)&&key==0x05U&&asc==0x20U;
}

static bool qcom_ufs_report_luns_retry(const scsi_command*cmd){
	unsigned key,asc;
	return qcom_ufs_decode_sense(cmd,&key,&asc,NULL)&&key==0x06U;
}

int qcom_ufs_parse_report_luns(
	const uint8_t*data,size_t received,unsigned max_lun,uint64_t*lun_mask
){
	uint32_t list_length;
	uint64_t mask=0;
	if(unlikely(!data||!lun_mask||max_lun>SCSI_MAX_LUNS||received<QCOM_UFS_REPORT_LUN_SIZE))return EPROTO;
	memcpy(&list_length,data,sizeof(list_length));
	list_length=ufs_be32(list_length);
	if(unlikely(list_length%QCOM_UFS_REPORT_LUN_SIZE||list_length>received-QCOM_UFS_REPORT_LUN_SIZE))return EPROTO;
	for(size_t offset=QCOM_UFS_REPORT_LUN_SIZE;offset<QCOM_UFS_REPORT_LUN_SIZE+list_length;offset+=QCOM_UFS_REPORT_LUN_SIZE){
		unsigned lun=data[offset+1U];
		uint64_t bit;
		if(unlikely(data[offset]))return EPROTO;
		if(lun>=max_lun&&(lun<UFS_UPIU_BOOT_WLUN_FIRST||
			lun>UFS_UPIU_BOOT_WLUN_LAST)){
			if(lun==UFS_UPIU_RPMB_WLUN)continue;
			return EPROTO;
		}
		for(unsigned byte=2;byte<QCOM_UFS_REPORT_LUN_SIZE;byte++)
			if(unlikely(data[offset+byte]))return EPROTO;
		bit=lun<max_lun?UINT64_C(1)<<lun:SCSI_WLUN_BOOT_MASK(lun);
		if(unlikely(mask&bit))return EPROTO;
		mask|=bit;
	}
	*lun_mask=mask;
	return 0;
}

int qcom_ufs_rpmb_validate(const scsi_command*cmd){
	static const uint8_t sense[]={0x03,0,0,0,0x12,0};
	if(!cmd||cmd->crypt_key||cmd->crypt_keyslot||!cmd->data||
		(cmd->direction!=SCSI_DATA_TO_DEVICE&&cmd->direction!=SCSI_DATA_FROM_DEVICE))return EINVAL;
	if(cmd->cdb[0]==SCSI_OP_REQUEST_SENSE)
		return cmd->cdb_len==sizeof(sense)&&!memcmp(cmd->cdb,sense,sizeof(sense))&&
			cmd->direction==SCSI_DATA_FROM_DEVICE&&cmd->data_len==18?0:EINVAL;
	return rpmb_ufs_readonly_validate(cmd->cdb,cmd->cdb_len,
		cmd->direction==SCSI_DATA_TO_DEVICE,cmd->data,cmd->data_len);
}

static int qcom_ufs_scsi_queue(scsi_command*cmd){
	qcom_ufs*q;
	uint32_t expected=0;
	unsigned direction;
	bool invalid;
	int r;
	if(
		unlikely(
			!cmd||!cmd->device||!cmd->device->host||
			!(q=cmd->device->host->hostdata)||!q->online||
			cmd->device->target||
			(
				cmd->device->lun>=cmd->device->host->max_lun&&
				(cmd->device->lun<UFS_UPIU_BOOT_WLUN_FIRST||cmd->device->lun>UFS_UPIU_BOOT_WLUN_LAST)&&
				(cmd->device->lun!=UFS_UPIU_REPORT_LUNS_WLUN||cmd->cdb[0]!=SCSI_OP_REPORT_LUNS)&&
				(cmd->device->lun!=UFS_UPIU_RPMB_WLUN||(cmd->cdb[0]!=0xa2&&cmd->cdb[0]!=0xb5&&cmd->cdb[0]!=SCSI_OP_REQUEST_SENSE))
			)
		)
	)
		return ENODEV;
	if(cmd->device->lun>=UFS_UPIU_BOOT_WLUN_FIRST&&
		cmd->device->lun<=UFS_UPIU_BOOT_WLUN_LAST){
		uint64_t address;
		uint32_t blocks;
		if(scsi_readonly_validate(cmd->cdb,cmd->cdb_len,cmd->direction,
			cmd->data_len,cmd->device->sector_size,&address,&blocks))return EROFS;
	}
	if (q->mcq_inflight)
		return EBUSY;
	if(cmd->device->lun==UFS_UPIU_RPMB_WLUN){
		r=qcom_ufs_rpmb_validate(cmd);
		if(r){
			dev_warn(q->dev,"refused RPMB command op=%#x error=%d",cmd->cdb[0],r);
			if(q->readonly.enabled)blk_readonly_refuse(&q->readonly);
			return r;
		}
	}
	invalid=!cmd->cdb_len||cmd->cdb_len>SCSI_MAX_CDB_SIZE;
	invalid|=cmd->direction>SCSI_DATA_FROM_DEVICE;
	invalid|=(cmd->data_len!=0)!=!!cmd->data;
	invalid|=cmd->direction==SCSI_DATA_NONE&&cmd->data_len;
	invalid|=!!cmd->crypt_key!=!!cmd->crypt_keyslot;
	invalid|=cmd->crypt_key&&!q->crypto_initialized;
	invalid|=cmd->crypt_key&&(!cmd->data_len||cmd->direction==SCSI_DATA_NONE);
	invalid|=cmd->data_len>QCOM_UFS_BOUNCE_SIZE;
	if(unlikely(invalid))return q->readonly.enabled?blk_readonly_refuse(&q->readonly):EINVAL;
	if((r=qcom_ufs_readonly_queue_locked(q,cmd)))return r;
	cmd->resid=cmd->data_len,cmd->sense_len=0;
	memzero(cmd->sense,sizeof(cmd->sense));
	direction=cmd->direction==SCSI_DATA_TO_DEVICE?UFS_UTP_DIR_HOST_TO_DEVICE:
		cmd->direction==SCSI_DATA_FROM_DEVICE?UFS_UTP_DIR_DEVICE_TO_HOST:
		UFS_UTP_DIR_NONE;
	if(cmd->direction==SCSI_DATA_TO_DEVICE&&cmd->data_len)
		memcpy(q->bounce,cmd->data,cmd->data_len);
	memzero(q->request,QCOM_UFS_UPIU_SIZE);
	q->request[0]=UFS_UPIU_COMMAND;
	q->request[1]=direction==UFS_UTP_DIR_HOST_TO_DEVICE?UFS_UPIU_FLAG_WRITE:
		direction==UFS_UTP_DIR_DEVICE_TO_HOST?UFS_UPIU_FLAG_READ:0;
	q->request[2]=(uint8_t)cmd->device->lun;
	expected=ufs_be32((uint32_t)cmd->data_len);
	memcpy(q->request+12,&expected,sizeof(expected));
	memcpy(q->request+16,cmd->cdb,cmd->cdb_len);
	r=qcom_ufs_issue(
		q,UFS_UTP_CMD_SCSI,direction,cmd->data_len,cmd->crypt_keyslot,
		cmd->crypt_key?cmd->crypt_dun:NULL
	);
	if(r){
		qcom_ufs_readonly_complete_locked(q,cmd,r);
		if(cmd->crypt_key&&!q->mcq_inflight&&
			((q->capabilities&UFS_CAP_LEGACY_REMOVED)||!qcom_ufs_read(q,UFS_REG_UTRL_DOORBELL)))
			explicit_bzero(q->bounce,cmd->data_len);
		if(cmd->device->lun!=0xc4&&cmd->cdb[0]!=SCSI_OP_MODE_SENSE_6&&
			cmd->cdb[0]!=SCSI_OP_MODE_SENSE_10)
			qcom_ufs_log_scsi_failure(q,cmd,"transfer",r);
		return r;
	}
	r=qcom_ufs_scsi_complete(q,cmd);
	if(cmd->crypt_key)explicit_bzero(q->bounce,cmd->data_len);
	qcom_ufs_readonly_complete_locked(q,cmd,r);
	if(r&&cmd->device->lun!=0xc4&&r!=ENODEV&&
		(!(r==EIO&&cmd->sense_len)&&cmd->cdb[0]!=SCSI_OP_MODE_SENSE_6&&
		 cmd->cdb[0]!=SCSI_OP_MODE_SENSE_10))
		qcom_ufs_log_scsi_failure(q,cmd,"response",r);
	return r;
}

typedef struct qcom_ufs_report_luns_state{
	uint8_t*data;
	scsi_device device;
	scsi_command cmd;
}qcom_ufs_report_luns_state;

static int qcom_ufs_report_luns_do(qcom_ufs*q,uint64_t*lun_mask,
	qcom_ufs_report_luns_state*state){
	scsi_command*cmd=&state->cmd;
	uint32_t allocation=ufs_be32(QCOM_UFS_REPORT_LUNS_SIZE);
	size_t received;
	int r;
	memset(state->data,0,QCOM_UFS_REPORT_LUNS_SIZE);
	*lun_mask=0;
	memcpy(cmd->cdb+6,&allocation,sizeof(allocation));
	for(unsigned attempt=0;attempt<QCOM_UFS_REPORT_LUNS_RETRIES;attempt++){
		if(unlikely((r=mutex_lock(&q->host->lock))!=0))return r;
		if(unlikely(!q->host->online))r=ENODEV;
		else r=qcom_ufs_scsi_queue(cmd);
		mutex_unlock(&q->host->lock);
		if(r!=EIO||!qcom_ufs_report_luns_retry(cmd))break;
		if(attempt+1U<QCOM_UFS_REPORT_LUNS_RETRIES)usleep(1000U<<attempt);
	}
	if(r){
		if(r==EIO&&qcom_ufs_report_luns_unsupported(cmd))return ENOTSUP;
		return r;
	}
	received=QCOM_UFS_REPORT_LUNS_SIZE-cmd->resid;
	return qcom_ufs_parse_report_luns(state->data,received,q->host->max_lun,lun_mask);
}

int qcom_ufs_report_luns(qcom_ufs*q,uint64_t*lun_mask){
	qcom_ufs_report_luns_state*state;
	int r;
	if(unlikely(!q||!q->host||!q->host->registered||!q->host->online||!lun_mask))return EINVAL;
#ifdef CONFIG_FULL_SELFTEST
	if(q->report_luns_test_fail_alloc&&!--q->report_luns_test_fail_alloc)return ENOMEM;
#endif
	state=zalloc(sizeof(*state));
	if(unlikely(!state))return ENOMEM;
#ifdef CONFIG_FULL_SELFTEST
	if(q->report_luns_test_fail_alloc&&!--q->report_luns_test_fail_alloc){
		free(state);
		return ENOMEM;
	}
#endif
	state->data=malloc(QCOM_UFS_REPORT_LUNS_SIZE);
	if(unlikely(!state->data)){
		free(state);
		return ENOMEM;
	}
	state->device.host=q->host,state->device.lun=UFS_UPIU_REPORT_LUNS_WLUN;
	state->device.online=true;
	state->cmd.device=&state->device,state->cmd.cdb_len=12;
	state->cmd.data=state->data,state->cmd.data_len=QCOM_UFS_REPORT_LUNS_SIZE;
	state->cmd.direction=SCSI_DATA_FROM_DEVICE;
	state->cmd.resid=QCOM_UFS_REPORT_LUNS_SIZE;
	state->cmd.cdb[0]=SCSI_OP_REPORT_LUNS;
	r=qcom_ufs_report_luns_do(q,lun_mask,state);
	free(state->data);
	free(state);
	return r;
}

static void qcom_ufs_rpmb_log(qcom_ufs*q,const scsi_command*cmd,const char*phase,int r){
	unsigned key=0,asc=0,ascq=0;
	bool sense_valid,response_valid;
	sense_valid=qcom_ufs_decode_sense(cmd,&key,&asc,&ascq);
	response_valid=(q->response[0]&UFS_UPIU_TRANSACTION_MASK)==UFS_UPIU_RESPONSE&&
		q->response[2]==cmd->device->lun&&!q->response[3]&&!(q->utrd->header[8]&0x0fU);
	dev_debug(q->dev,"RPMB phase=%s r=%d OCS=%#x response_valid=%u UPIU=%#x response=%#x status=%#x flags=%#x residual=%zu",
		phase,r,q->utrd->header[8]&0x0fU,response_valid,q->response[0],q->response[6],
		q->response[7],q->response[1],cmd->resid);
	dev_debug(q->dev,"RPMB phase=%s sense_valid=%u sense_bytes=%zu key=%#x ASC=%#x ASCQ=%#x",
		phase,sense_valid,cmd->sense_len,key,asc,ascq);
}

typedef struct qcom_ufs_rpmb_request_state{
	uint8_t sense[18];
	scsi_device device;
	scsi_command cmd;
}qcom_ufs_rpmb_request_state;

/* Called with the host lock held; a failed startup must never be retried. */
static int qcom_ufs_rpmb_request_sense(
	qcom_ufs*q,scsi_device*device,qcom_ufs_rpmb_request_state*state
){
	unsigned key=0,asc=0,ascq=0;
	bool valid=false;
	int r;
	if(q->rpmb_sense_done)return q->rpmb_sense_error;
	q->rpmb_sense_done=true,q->rpmb_sense_error=EIO;
	state->device.host=q->host,state->device.lun=device->lun,state->device.online=true;
	state->cmd.device=&state->device,state->cmd.cdb_len=6;
	state->cmd.cdb[0]=0x03,state->cmd.cdb[4]=0x12;
	state->cmd.data=state->sense,state->cmd.data_len=18,state->cmd.resid=18;
	state->cmd.direction=SCSI_DATA_FROM_DEVICE;
	dev_debug(q->dev,"RPMB phase=SENSE lun=%#x cdb=0x03 bytes=18",device->lun);
	r=q->host->template->queuecommand(&state->cmd);
	if(!r)r=state->cmd.result;
	if(!r&&(state->cmd.status||state->cmd.resid>18))r=EIO;
	qcom_ufs_rpmb_log(q,&state->cmd,"SENSE",r);
	if(!r){
		memcpy(state->cmd.sense,state->sense,18);
		state->cmd.sense_len=18-state->cmd.resid;
		valid=qcom_ufs_decode_sense(&state->cmd,&key,&asc,&ascq);
		if(!valid)r=EPROTO;
	}
	dev_debug(q->dev,"RPMB startup sense r=%d valid=%u key=%#x ASC=%#x ASCQ=%#x",r,valid,key,asc,ascq);
	memzero(state,sizeof(*state));
	memzero(q->bounce,18);
	return q->rpmb_sense_error=r;
}

typedef struct qcom_ufs_rpmb_submit_state{
	scsi_device device;
	scsi_command cmd;
	qcom_ufs_rpmb_request_state sense;
}qcom_ufs_rpmb_submit_state;

int qcom_ufs_rpmb_submit(void*data,bool send,void*buffer,size_t size){
	qcom_ufs*q=data;
	qcom_ufs_rpmb_submit_state*state;
	scsi_command*cmd;
	int r=ENOMEM;
	if(!q||!q->host||!q->host->template||!q->host->template->queuecommand||!q->bounce||
		!buffer||!size||size>QCOM_UFS_BOUNCE_SIZE||size>UINT32_MAX)return EINVAL;
#ifdef CONFIG_FULL_SELFTEST
	if(q->rpmb_test_fail_alloc&&!--q->rpmb_test_fail_alloc)return ENOMEM;
#endif
	state=zalloc(sizeof(*state));
	if(unlikely(!state))return ENOMEM;
	cmd=&state->cmd;
	state->device.host=q->host,state->device.lun=0xc4,state->device.online=true;
	cmd->device=&state->device,cmd->cdb_len=12,cmd->data=buffer,cmd->data_len=size;
	cmd->direction=send?SCSI_DATA_TO_DEVICE:SCSI_DATA_FROM_DEVICE;
	cmd->cdb[0]=send?0xb5:0xa2,cmd->cdb[1]=0xec,cmd->cdb[3]=1;
	cmd->cdb[6]=(uint8_t)(size>>24),cmd->cdb[7]=(uint8_t)(size>>16);
	cmd->cdb[8]=(uint8_t)(size>>8),cmd->cdb[9]=(uint8_t)size;
	if((r=qcom_ufs_rpmb_validate(cmd))!=0)goto out;
	if((r=mutex_lock(&q->host->lock))!=0)goto out;
	if(!q->online||!q->host->registered||!q->host->online){r=ENODEV;goto unlock;}
	if((r=qcom_ufs_rpmb_request_sense(q,&state->device,&state->sense))!=0)goto unlock;
	dev_debug(q->dev,"RPMB phase=%s lun=%#x cdb=%#x bytes=%zu DMA_offset=%llu",
		send?"OUT":"IN",state->device.lun,cmd->cdb[0],size,(unsigned long long)(q->bounce_dma&(PAGE_SIZE-1U)));
	r=q->host->template->queuecommand(cmd);
	if(!r)r=cmd->result;
	if(!r&&(cmd->status||cmd->resid))r=EIO;
	qcom_ufs_rpmb_log(q,cmd,send?"OUT":"IN",r);
unlock:
	memzero(q->bounce,size);
	mutex_unlock(&q->host->lock);
out:
	memzero(state,sizeof(*state));
	free(state);
	return r;
}

int qcom_ufs_rpmb_info(void*data,rpmb_info*info){
	qcom_ufs*q=data;
	uint8_t descriptor[UFS_DESC_MAX_SIZE],version;
	size_t length;
	int r;
	if(!q||!q->host||!info)return EINVAL;
	if((r=mutex_lock(&q->host->lock))!=0)return r;
	if(!q->online||!q->host->registered||!q->host->online){r=ENODEV;goto out;}
	r=qcom_ufs_read_descriptor(q,0,0,descriptor,sizeof(descriptor),&length);
	if(r)goto out;
	if(length<17||descriptor[0]<17||descriptor[0]>length||descriptor[1]!=0){r=EPROTO;goto out;}
	version=descriptor[16];
	r=qcom_ufs_read_descriptor(q,7,0,descriptor,sizeof(descriptor),&length);
	if(r)goto out;
	if(length<24||descriptor[0]<24||descriptor[0]>length||descriptor[1]!=7){r=EPROTO;goto out;}
	info->reliable_write_count=descriptor[23];
	r=qcom_ufs_read_descriptor(q,2,0xc4,descriptor,sizeof(descriptor),&length);
	if(r)goto out;
	if(length<20||descriptor[0]<20||descriptor[0]>length||descriptor[1]!=2||!descriptor[3]){r=ENOTSUP;goto out;}
	if(version<=2&&(descriptor[11]||descriptor[12]||descriptor[13]||descriptor[14])){r=EOVERFLOW;goto out;}
	if(version>2)info->blocks_512=(uint32_t)descriptor[19]<<8;
	else info->blocks_512=((uint32_t)descriptor[15]<<24|(uint32_t)descriptor[16]<<16|
		(uint32_t)descriptor[17]<<8|descriptor[18])>>1;
	if(!info->blocks_512)r=ENODEV;
	if(!r){
		q->readonly_rpmb_size=info->blocks_512;
		dev_debug(q->dev,"RPMB geometry blocks_512=%u max_frames=%u",info->blocks_512,info->reliable_write_count);
	}
out:
	mutex_unlock(&q->host->lock);
	if(r)memzero(info,sizeof(*info));
	return r;
}

int qcom_ufs_protection(
	qcom_ufs *q, uint8_t lun, bool *write_protected, bool *boot_enabled,
	uint8_t *boot_lun, uint32_t *device_descriptor_crc,
	uint32_t *unit_descriptor_crc
){
	uint8_t descriptor[UFS_DESC_MAX_SIZE];
	size_t length=0;
	bool wp,enabled;
	uint8_t boot;
	int r;
	if (unlikely(!q || !q->host || !write_protected || !boot_enabled ||
		!boot_lun || !device_descriptor_crc || !unit_descriptor_crc)) {
		int invalid = EINVAL;

		return invalid;
	}
	if((r=mutex_lock(&q->host->lock))!=0)return r;
	if(unlikely(!q->online||!q->host->registered||!q->host->online)){r=ENODEV;goto out;}
	r=qcom_ufs_read_descriptor(q,UFS_DESC_IDN_DEVICE,0,descriptor,sizeof(descriptor),&length);
	if(r)goto out;
	if(length<9U||descriptor[0]<9U||descriptor[1]!=UFS_DESC_IDN_DEVICE){r=EPROTO;goto out;}
	*device_descriptor_crc = crc32(descriptor, descriptor[0]);
	enabled=!!(descriptor[8]&1U);
	r=qcom_ufs_read_descriptor(q,UFS_DESC_IDN_UNIT,lun,descriptor,sizeof(descriptor),&length);
	if(r)goto out;
	if(length<6U||descriptor[0]<6U||descriptor[1]!=UFS_DESC_IDN_UNIT){r=EPROTO;goto out;}
	boot=descriptor[4];
	*unit_descriptor_crc = crc32(descriptor, descriptor[0]);
	/*
	 * bLUWriteProtect 1 (power-on) and 2 (permanent) protect the unit only while fPowerOnWPEn or
	 * fPermanentWPEn is set (JEDEC UFS). Any other non-zero value, or a flag that cannot be read,
	 * counts as protected.
	 */
	switch(descriptor[5]){
		case 0:wp=false;break;
		case 1:
		case 2:{
			bool active=true;
			if(qcom_ufs_read_flag(q,descriptor[5]==1?UFS_QUERY_FPOWERONWPEN:UFS_QUERY_FPERMANENTWPEN,&active))active=true;
			wp=active;
			break;
		}
		default:wp=true;break;
	}
	*write_protected=wp,*boot_enabled=enabled,*boot_lun=boot;
out:
	mutex_unlock(&q->host->lock);
	return r;
}

static int qcom_ufs_prepare_device(scsi_device*device){
	qcom_ufs*q=device&&device->host?device->host->hostdata:NULL;
	bool write_protected,boot_enabled;
	uint8_t boot_lun;
	uint32_t device_descriptor_crc, unit_descriptor_crc;
	int r;
	if(!q||device->target||device->lun>=device->host->max_lun)return 0;
	if((r=qcom_ufs_protection(q,(uint8_t)device->lun,&write_protected,
		&boot_enabled, &boot_lun, &device_descriptor_crc,
		&unit_descriptor_crc)))
		return r;
	device->write_protected_known=true;
	device->ufs_info_valid=true;
	device->ufs_boot_enabled=boot_enabled;
	device->ufs_write_protected=write_protected;
	device->ufs_boot_lun=boot_lun;
	device->ufs_device_descriptor_crc = device_descriptor_crc;
	device->ufs_unit_descriptor_crc = unit_descriptor_crc;
	return 0;
}

static int qcom_ufs_boot_lun_read_host(scsi_host*host,uint8_t*value){
	return qcom_ufs_boot_lun_read(host?host->hostdata:NULL,value);
}

static int qcom_ufs_boot_lun_write_host(scsi_host*host,uint8_t value){
	return qcom_ufs_boot_lun_write(host?host->hostdata:NULL,value);
}

static int qcom_ufs_scsi_reset(scsi_host*host){
	qcom_ufs*q=host?host->hostdata:NULL;
	if(q)
		return qcom_ufs_hw_init(q);
	return EINVAL;
}

static int qcom_ufs_scsi_write_protected(scsi_device*d,bool*protected){
	qcom_ufs*q=d&&d->host?d->host->hostdata:NULL;
	bool boot_enabled;
	uint8_t boot_lun;
	uint32_t device_descriptor_crc,unit_descriptor_crc;
	if(unlikely(!q||!protected||d->target||d->lun>=d->host->max_lun))return ENOTSUP;
	return qcom_ufs_protection(q,(uint8_t)d->lun,protected,&boot_enabled,
		&boot_lun,&device_descriptor_crc,&unit_descriptor_crc);
}

static void qcom_ufs_mode_sense_snapshot(scsi_device*d,const scsi_command*cmd){
	qcom_ufs*q=d&&d->host?d->host->hostdata:NULL;
	if(q)q->mode_sense_snapshot_valid=false;
	if(!q||!cmd||!q->response||!q->utrd)return;
	memcpy(q->mode_sense_snapshot_response,q->response,QCOM_UFS_UPIU_SIZE);
	q->mode_sense_snapshot_ocs=q->utrd->header[8]&0x0fU;
	q->mode_sense_snapshot_interrupt_status=qcom_ufs_read(q,UFS_REG_INTERRUPT_STATUS);
	q->mode_sense_snapshot_controller_status=qcom_ufs_read(q,UFS_REG_CONTROLLER_STATUS);
	q->mode_sense_snapshot_doorbell=qcom_ufs_doorbell(q);
	q->mode_sense_snapshot_valid=true;
}

static void qcom_ufs_mode_sense_failure(scsi_device*d,const uint8_t*cdb,
	unsigned cdb_len,const uint8_t*sense,int error){
	qcom_ufs*q=d&&d->host?d->host->hostdata:NULL;
	scsi_command cmd={0};
	const uint8_t*response=NULL;
	uint8_t ocs=0;
	uint32_t interrupt_status=0,controller_status=0,doorbell=0;
	if(!q||!d)return;
	cmd.device=d;
	cmd.cdb_len=MIN(cdb_len,(unsigned)sizeof(cmd.cdb));
	memcpy(cmd.cdb,cdb,cmd.cdb_len);
	if(sense)memcpy(cmd.sense,sense,sizeof(cmd.sense));
	if(q->mode_sense_snapshot_valid){
		response=q->mode_sense_snapshot_response;
		ocs=q->mode_sense_snapshot_ocs;
		interrupt_status=q->mode_sense_snapshot_interrupt_status;
		controller_status=q->mode_sense_snapshot_controller_status;
		doorbell=q->mode_sense_snapshot_doorbell;
	}
	qcom_ufs_log_scsi_failure_state(q,&cmd,"response",error,response,ocs,
		interrupt_status,controller_status,doorbell);
	q->mode_sense_snapshot_valid=false;
	dev_error(q->dev,
		"SCSI MODE SENSE sense: %02x %02x %02x %02x %02x %02x %02x %02x "
		"%02x %02x %02x %02x %02x %02x %02x %02x "
		"%02x %02x %02x %02x %02x %02x %02x %02x "
		"%02x %02x %02x %02x %02x %02x %02x %02x",
		cmd.sense[0],cmd.sense[1],cmd.sense[2],cmd.sense[3],cmd.sense[4],cmd.sense[5],
		cmd.sense[6],cmd.sense[7],cmd.sense[8],cmd.sense[9],cmd.sense[10],cmd.sense[11],
		cmd.sense[12],cmd.sense[13],cmd.sense[14],cmd.sense[15],cmd.sense[16],cmd.sense[17],
		cmd.sense[18],cmd.sense[19],cmd.sense[20],cmd.sense[21],cmd.sense[22],cmd.sense[23],
		cmd.sense[24],cmd.sense[25],cmd.sense[26],cmd.sense[27],cmd.sense[28],cmd.sense[29],
		cmd.sense[30],cmd.sense[31]);
}

const scsi_host_template qcom_ufs_scsi_template={
	.use_10_for_ms=true,
	.write_protected=qcom_ufs_scsi_write_protected,
	.mode_sense_snapshot=qcom_ufs_mode_sense_snapshot,
	.mode_sense_failure=qcom_ufs_mode_sense_failure,
	.name="Qualcomm UFS",
	.queuecommand=qcom_ufs_scsi_queue,
	.host_reset=qcom_ufs_scsi_reset,
	.prepare_device=qcom_ufs_prepare_device,
	.boot_lun_read=qcom_ufs_boot_lun_read_host,
	.boot_lun_write=qcom_ufs_boot_lun_write_host,
};
