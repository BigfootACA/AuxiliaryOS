/* SPDX-License-Identifier: GPL-2.0-only */
#include"ufs-qcom.h"
#include<kernel/core/cmdline.h>
#include<kernel/storage/scsi-readonly.h>
#include<kernel/storage/ufs-readonly.h>
#include<stdio.h>

void qcom_ufs_readonly_init(qcom_ufs*q){
	char value[8];
	if(!cmdline_get_value(value,sizeof(value),"qcom_ufs.readonly")||strcmp(value,"1"))return;
	blk_readonly_init(&q->readonly);
	dev_info(q->dev,"read-only firewall armed before discovery");
}

static int refuse(qcom_ufs*q){
	bool stopped=blk_readonly_stopped(&q->readonly);
	int r=blk_readonly_refuse(&q->readonly);
	if(!stopped)dev_error(q->dev,"read-only firewall STOP queued=%llu issued=%llu completed=%llu",
		(unsigned long long)q->readonly_queued,(unsigned long long)q->readonly_issued,
		(unsigned long long)q->readonly_completed);
	return r;
}

static int validate(qcom_ufs*q,const scsi_command*c,uint64_t*lba,uint32_t*blocks){
	unsigned lun=c->device->lun,block=c->device->sector_size;
	uint64_t sector,sectors,end;
	int r;
	*lba=0,*blocks=0;
	if(lun==0xc4){
		const uint8_t*p=c->data;
		if(qcom_ufs_rpmb_validate(c))return EROFS;
		if(c->cdb[0]==3)return q->readonly_rpmb_sense?EROFS:0;
		if(!q->readonly_rpmb_sense)return EROFS;
		if(c->cdb[0]==0xa2)return q->readonly_rpmb_count&&c->data_len==(size_t)q->readonly_rpmb_count*512U?0:EROFS;
		unsigned address=(unsigned)p[504]<<8|p[505],count=(unsigned)p[506]<<8|p[507];
		return q->readonly_rpmb_count||p[510]||p[511]!=4||!count||
			!q->readonly_rpmb_size||(uint64_t)address+count>(uint64_t)q->readonly_rpmb_size*2U?EROFS:0;
	}
	if(lun>=SCSI_MAX_LUNS&&!(lun==UFS_UPIU_REPORT_LUNS_WLUN&&c->cdb[0]==0xa0))return EROFS;
	if(c->cdb[0]==0xa0&&lun!=UFS_UPIU_REPORT_LUNS_WLUN)return EROFS;
	r=scsi_readonly_validate(c->cdb,c->cdb_len,c->direction,c->data_len,block,lba,blocks);
	if(r)return r;
	if(!*blocks)return c->crypt_key||c->crypt_keyslot?EROFS:0;
	if(*lba>UINT64_MAX/(block/512U))return EROFS;
	sector=*lba*(block/512U),sectors=c->data_len/512U;
	if(sector>UINT64_MAX-sectors)return EROFS;
	end=sector+sectors;
	if(q->readonly_bound&&lun==q->readonly_lun&&sector<q->readonly_start+q->readonly_sectors&&end>q->readonly_start){
		if(q->readonly_finished||sector<q->readonly_start||end>q->readonly_start+q->readonly_sectors||
			(sector-q->readonly_start)%8U||sectors%8U||!c->crypt_key||
			c->crypt_key!=q->readonly_key||!c->crypt_keyslot||
			!blk_crypto_keyslot_matches(c->crypt_keyslot,&q->crypto_profile,c->crypt_key)||
			blk_crypto_keyslot_index(c->crypt_keyslot)||c->crypt_dun[0]!=(sector-q->readonly_start)/8U)return EROFS;
		for(unsigned i=1;i<BLK_CRYPTO_DUN_ARRAY_SIZE;i++)if(c->crypt_dun[i])return EROFS;
	}else if(c->crypt_key||c->crypt_keyslot)return EROFS;
	return 0;
}

int qcom_ufs_readonly_queue(qcom_ufs*q,const scsi_command*c){
	uint64_t lba;
	uint32_t blocks;
	if(!q->readonly.enabled)return 0;
	if(blk_readonly_stopped(&q->readonly)||q->readonly_finished||q->readonly_pending||
		validate(q,c,&lba,&blocks))return refuse(q);
	q->readonly_command=*c;
	q->readonly_device=*c->device;
	q->readonly_command.device=&q->readonly_device;
	q->readonly_pending=true,q->readonly_queued++;
	return 0;
}

int qcom_ufs_readonly_issue(qcom_ufs*q,unsigned type,unsigned direction,size_t bytes,
	blk_crypto_keyslot*slot,const uint64_t*dun){
	scsi_command c;
	uint8_t request[32]={0},header[16]={0};
	uint64_t lba;
	uint32_t blocks,value;
	unsigned expected_direction;
	if(!q->readonly.enabled)return 0;
	if(blk_readonly_stopped(&q->readonly))return EROFS;
	/* Management traffic is separately limited to baseline volatile init/reads. */
	if(type==UFS_UTP_CMD_DEVICE_MANAGEMENT){
		if(direction||bytes||slot||dun||q->readonly_bound)return refuse(q);
		if(q->request[0]==UFS_UPIU_NOP_OUT){
			request[0]=UFS_UPIU_NOP_OUT;
		}else if(q->request[0]==UFS_UPIU_QUERY_REQ){
			request[0]=UFS_UPIU_QUERY_REQ;
			request[5]=q->request[5];request[12]=q->request[12];
			request[13]=q->request[13];request[14]=q->request[14];
			if(request[12]==UFS_QUERY_READ_DESC){
				if(request[5]!=UFS_QUERY_FUNC_READ||
					!((request[13]==UFS_DESC_IDN_DEVICE&&!request[14])||
					(request[13]==UFS_DESC_IDN_STRING&&request[14])||
					(request[13]==7&&!request[14])||
					(request[13]==2&&request[14]==0xc4)))return refuse(q);
				request[19]=UFS_DESC_MAX_SIZE;
			}else{
				/* fDeviceInit is volatile and accepted only before binding. */
				if(request[13]!=UFS_QUERY_FDEVICEINIT||request[14]||
					!((request[12]==UFS_QUERY_READ_FLAG&&request[5]==UFS_QUERY_FUNC_READ)||
					(request[12]==UFS_QUERY_SET_FLAG&&request[5]==UFS_QUERY_FUNC_WRITE)))return refuse(q);
			}
		}else return refuse(q);
		if(memcmp(request,q->request,sizeof(request)))return refuse(q);
		for(size_t i=sizeof(request);i<QCOM_UFS_UPIU_SIZE;i++)if(q->request[i])return refuse(q);
		return 0;
	}
	if(type!=UFS_UTP_CMD_SCSI||!q->readonly_pending)return refuse(q);
	c=q->readonly_command;
	expected_direction=c.direction==SCSI_DATA_FROM_DEVICE?UFS_UTP_DIR_DEVICE_TO_HOST:
		c.direction==SCSI_DATA_TO_DEVICE?UFS_UTP_DIR_HOST_TO_DEVICE:UFS_UTP_DIR_NONE;
	request[0]=UFS_UPIU_COMMAND;
	request[1]=c.direction==SCSI_DATA_FROM_DEVICE?UFS_UPIU_FLAG_READ:
		c.direction==SCSI_DATA_TO_DEVICE?UFS_UPIU_FLAG_WRITE:0;
	request[2]=c.device->lun;
	value=ufs_be32(c.data_len);memcpy(request+12,&value,4);
	memcpy(request+16,c.cdb,c.cdb_len);
	if(direction!=expected_direction||bytes!=c.data_len||slot!=c.crypt_keyslot||
		memcmp(request,q->request,sizeof(request))||!!dun!=!!c.crypt_key||
		(dun&&memcmp(dun,c.crypt_dun,sizeof(c.crypt_dun))))return refuse(q);
	if(c.device->lun==0xc4)c.data=q->bounce;
	if(validate(q,&c,&lba,&blocks))return refuse(q);
	/* Verify the encoded crypto selection, independently of the upper context. */
	header[3]=(q->hci_version==UFS_HCI_VERSION_10||q->hci_version==UFS_HCI_VERSION_11?UFS_UTP_CMD_SCSI:UFS_UTP_CMD_NATIVE)<<4|direction<<1;
	header[8]=UFS_OCS_INVALID;
	if(slot){
		header[0]=blk_crypto_keyslot_index(slot);header[2]=UFS_UTRD_CRYPTO_ENABLE;
		value=ufs_le32(dun[0]);memcpy(header+4,&value,4);
		value=ufs_le32(dun[0]>>32);memcpy(header+12,&value,4);
	}
	if(memcmp(header,q->utrd->header,sizeof(header)))return refuse(q);
	if(q->utrd->command_desc_base!=ufs_le64(q->descriptors_dma+QCOM_UFS_UCD_OFFSET)||
		q->utrd->response_upiu_length!=ufs_le16(QCOM_UFS_UPIU_SIZE/4U)||
		q->utrd->response_upiu_offset!=ufs_le16(QCOM_UFS_RESPONSE_OFFSET/4U)||
		q->utrd->prdt_offset!=ufs_le16(QCOM_UFS_PRDT_OFFSET/4U)||
		q->utrd->prdt_length!=ufs_le16(bytes?1U:0U)||
		(bytes&&(q->prd->address!=ufs_le64(q->bounce_dma)||q->prd->reserved||q->prd->size!=ufs_le32(bytes-1U))))return refuse(q);
	for(size_t i=sizeof(request);i<QCOM_UFS_UPIU_SIZE;i++)if(q->request[i])return refuse(q);
	if(c.device->lun==0xc4){
		const uint8_t*p=c.data;
		if(c.cdb[0]==3)q->readonly_rpmb_sense=true;
		else if(c.cdb[0]==0xb5)q->readonly_rpmb_count=(unsigned)p[506]<<8|p[507];
		else q->readonly_rpmb_count=0;
	}
	q->readonly_pending=false,q->readonly_issued++;
	if(c.device->lun<SCSI_MAX_LUNS){
		unsigned lun=c.device->lun,op=c.cdb[0];
		q->readonly_lun_count[lun]++;
		q->readonly_mutations[lun][0]+=op==0x0a||op==0x2a||op==0xaa||op==0x8a||op==0x41||op==0x93;
		q->readonly_mutations[lun][1]+=direction==UFS_UTP_DIR_HOST_TO_DEVICE;
		q->readonly_mutations[lun][2]+=op==0x42;
		q->readonly_mutations[lun][3]+=op==0x35||op==0x91;
	}
	dev_debug(q->dev,"RO issue=%llu host=%u target=0 lun=%#x op=%#x dir=%u bytes=%zu lba=%llu blocks=%u crypto=%u slot=%u dun=%llu",
		(unsigned long long)q->readonly_issued,q->host?q->host->host_no:0,c.device->lun,c.cdb[0],direction,bytes,
		(unsigned long long)lba,blocks,!!slot,slot?blk_crypto_keyslot_index(slot):0,
		(unsigned long long)(dun?dun[0]:0));
	return 0;
}

void qcom_ufs_readonly_complete(qcom_ufs*q,const scsi_command*c,int result){
	unsigned key=0,asc=0,ascq=0;
	if(!q->readonly.enabled)return;
	if(c->sense_len>=14&&((c->sense[0]&0x7eU)==0x70U)){
		key=c->sense[2]&15U;asc=c->sense[12];ascq=c->sense[13];
	}else if(c->sense_len>=4&&(c->sense[0]&0x7eU)==0x72U){
		key=c->sense[1]&15U;asc=c->sense[2];ascq=c->sense[3];
	}
	q->readonly_completed++;
	dev_debug(q->dev,"RO complete=%llu r=%d ocs=%u upiu=%u scsi=%u sense=%u/%u/%u resid=%zu",
		(unsigned long long)q->readonly_completed,result,q->utrd->header[8]&15U,
		q->response[6],c->status,key,asc,ascq,c->resid);
	if((q->readonly_bound||c->device->lun==0xc4)&&(result||c->resid))refuse(q);
}

static qcom_ufs*owner(gendisk*d){
	blk_crypto_profile*p;
	qcom_ufs*q;
	if(!d||!d->queue||!(p=d->queue->crypto_profile))return NULL;
	/* Compare the policy before interpreting the provider's private object. */
	if(!d->parent||!d->parent->readonly_policy||!d->parent->readonly_policy->enabled)return NULL;
	q=qcom_ufs_crypto_owner(p);
	if(!q||&q->crypto_profile!=p||&q->readonly!=d->parent->readonly_policy||!q->host||
		q->host->template!=&qcom_ufs_scsi_template)return NULL;
	return q;
}

static bool readonly_partition(const gendisk*d,const char*label,const char*partuuid){
	static const uint8_t zero[16]={0};
	const uint8_t*g;
	char uuid[37];
	if(!d||!partuuid||!d->parent||d->parent->parent||!d->parent->identity||
		!d->parent->identity->scsi_valid||d->parent->identity->scsi_target||d->parent->identity->scsi_lun||
		d->partition.scheme!=BLK_PARTITION_GPT||strcmp(d->part_label,label)||
		!d->start_sector||d->start_sector%8U||d->capacity<16U||d->capacity%8U||
		d->capacity>UINT64_MAX/512U||d->start_sector>d->parent->capacity||
		d->capacity>d->parent->capacity-d->start_sector)return false;
	g=d->partition.unique_guid;
	if(!memcmp(g,zero,sizeof(zero)))return false;
	snprintf(uuid,sizeof(uuid),"%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		g[3],g[2],g[1],g[0],g[5],g[4],g[7],g[6],g[8],g[9],g[10],g[11],g[12],g[13],g[14],g[15]);
	return !strcmp(uuid,partuuid);
}

bool qcom_ufs_readonly_userdata(const gendisk*d,const char*partuuid){
	return readonly_partition(d,"userdata",partuuid);
}

bool qcom_ufs_readonly_metadata(const gendisk*metadata,const gendisk*userdata,const char*partuuid){
	if(!userdata||!readonly_partition(metadata,"metadata",partuuid)||metadata->parent!=userdata->parent||
		!memcmp(metadata->partition.unique_guid,userdata->partition.unique_guid,sizeof(metadata->partition.unique_guid)))
		return false;
	if(metadata->start_sector<userdata->start_sector)
		return metadata->capacity<=userdata->start_sector-metadata->start_sector;
	return userdata->capacity<=metadata->start_sector-userdata->start_sector;
}

bool qcom_ufs_readonly_ready(gendisk*d){
	qcom_ufs*q=owner(d);
	char partuuid[38];
	blk_crypto_config config={.crypto_mode=BLK_ENCRYPTION_MODE_AES_256_XTS,.data_unit_size=4096,
		.dun_bytes=8,.key_type=BLK_CRYPTO_KEY_TYPE_HW_WRAPPED};
	return q&&cmdline_get_value(partuuid,sizeof(partuuid),"qcom_ufs.userdata_partuuid")&&
		qcom_ufs_readonly_userdata(d,partuuid)&&
		q->crypto_profile.num_slots&&blk_crypto_config_supported(&q->crypto_profile,&config)&&
		!blk_readonly_stopped(&q->readonly)&&!q->readonly_bound&&!q->readonly_finished;
}

int qcom_ufs_readonly_bind(gendisk*d,const blk_crypto_key*key){
	qcom_ufs*q=owner(d);
	scsi_device*s;
	int r;
	if(!q||!key||!qcom_ufs_readonly_ready(d))return EROFS;
	if(key->size!=100U||key->crypto_cfg.key_type!=BLK_CRYPTO_KEY_TYPE_HW_WRAPPED||
		key->crypto_cfg.crypto_mode!=BLK_ENCRYPTION_MODE_AES_256_XTS||key->crypto_cfg.data_unit_size!=4096U||
		key->crypto_cfg.dun_bytes!=8||!blk_crypto_config_supported(&q->crypto_profile,&key->crypto_cfg))return EROFS;
	if((r=mutex_lock(&q->host->lock)))return r;
	for(s=q->host->devices;s&&&s->disk!=d->parent;s=s->next);
	if(!s||s->target||s->lun||!s->sector_size||s->sector_size>4096U||
		4096U%s->sector_size||!q->crypto_initialized||q->mcq_inflight||
		q->readonly_bound||q->readonly_finished||blk_readonly_stopped(&q->readonly))r=EROFS;
	else{
		q->readonly_key=key,q->readonly_start=d->start_sector,q->readonly_sectors=d->capacity;
		q->readonly_lun=s->lun,q->readonly_block_size=s->sector_size,q->readonly_bound=true;
		r=0;
		dev_debug(q->dev,"RO bind lun=%u start=%llu sectors=%llu block=%u slot=0",s->lun,
			(unsigned long long)q->readonly_start,(unsigned long long)q->readonly_sectors,s->sector_size);
	}
	mutex_unlock(&q->host->lock);
	return r;
}

int qcom_ufs_readonly_finish(gendisk*d,const blk_crypto_key*key){
	qcom_ufs*q=owner(d);
	int r;
	if(!q||!q->readonly_bound||q->readonly_key!=key)return EINVAL;
	if((r=mutex_lock(&q->host->lock)))return r;
	r=q->mcq_inflight||q->readonly_pending||q->readonly_evict_error||
		q->readonly_programs!=q->readonly_clears?EBUSY:0;
	if(!r){
		q->readonly_finished=true;
		q->readonly_key=NULL;
		if(q->readonly_queued!=q->readonly_issued||q->readonly_issued!=q->readonly_completed||
			q->readonly_lun||blk_readonly_stopped(&q->readonly))r=EROFS;
		for(unsigned i=0;i<SCSI_MAX_LUNS;i++)if(q->readonly_lun_count[i]){
			uint64_t*m=q->readonly_mutations[i];
			if(m[0]||m[1]||m[2]||m[3])r=EROFS;
			dev_debug(q->dev,"RO audit lun=%u submitted=%llu WRITE=%llu TO_DEVICE=%llu UNMAP=%llu SYNC=%llu",i,
				(unsigned long long)q->readonly_lun_count[i],(unsigned long long)m[0],
				(unsigned long long)m[1],(unsigned long long)m[2],(unsigned long long)m[3]);
		}
		dev_debug(q->dev,"RO audit queued=%llu issued=%llu completed=%llu refused=%llu program=%u clear=%u r=%d",
			(unsigned long long)q->readonly_queued,(unsigned long long)q->readonly_issued,
			(unsigned long long)q->readonly_completed,(unsigned long long)q->readonly.refused,
			q->readonly_programs,q->readonly_clears,r);
	}
	mutex_unlock(&q->host->lock);
	return r;
}

int qcom_ufs_readonly_open_window(gendisk*d,qcom_ufs_write_window_stage stage,
	sector_t start,sector_t sectors){
	(void)d;(void)stage;(void)start;(void)sectors;
	return ENOTSUP;
}

int qcom_ufs_readonly_close_window(gendisk*d){
	(void)d;
	return ENOTSUP;
}
