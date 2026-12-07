/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/storage/scsi-readonly.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/rpmb.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/storage/ufs/ufs-qcom/ufs-qcom.h"

extern void(*qcom_ufs_readonly_test_window_validated)(void);

typedef struct staged_fixture{
	qcom_ufs q;
	device dev;
	scsi_host host;
	scsi_device device,second;
	gendisk *root,userdata,misc,metadata,other_userdata;
	request_queue queue;
	uint8_t data[1024],upiu[QCOM_UFS_UPIU_SIZE];
	scsi_command write;
	qcom_ufs_s11_window window;
	qcom_ufs_write_window_handle*handle;
	blk_crypto_key key;
	qcom_ufs_fs_verifier*verifier;
	qcom_ufs_fs_verified_token*token;
	uint8_t owner_cookie;
	sector_t fs_end;
}staged_fixture;

#define fixture_check(c, w) do { \
	if (c) \
		(*passed)++; \
	else { \
		(*failed)++; \
		log_error("FAIL: %s", w); \
	} \
} while (0)

static void fixture_end(staged_fixture*f,sector_t fs_end,bool fs_verified,
	unsigned*passed,unsigned*failed){
	memzero(f,sizeof(*f));
	f->dev=(device){.id="ufs-policy-test"};
	f->host=(scsi_host){.template=&qcom_ufs_scsi_template,.hostdata=&f->q,
		.max_lun=SCSI_MAX_LUNS};
	f->device=(scsi_device){.host=&f->host,.lun=4,.sector_size=512,.online=true,.users=1};
	f->device.disk=(gendisk){.capacity=200000,.logical_block_size=512,.queue=&f->queue,
		.private=&f->device,.diskseq=0x1004,.media_generation=0x2004,.registered=true};
	f->device.disk.hardware_read_only=true;
	f->root=&f->device.disk;
	f->userdata=(gendisk){.parent=f->root,.start_sector=50000,.capacity=10000,
		.logical_block_size=512,.part_label="userdata",
		.partition={.scheme=BLK_PARTITION_GPT,.unique_guid={1}},.registered=true};
	f->misc=(gendisk){.parent=f->root,.start_sector=30000,.capacity=8,
		.logical_block_size=512,.part_label="misc",
		.partition={.scheme=BLK_PARTITION_GPT,.unique_guid={2}}};
	f->metadata=(gendisk){.parent=f->root,.start_sector=55000,.capacity=8,
		.logical_block_size=512,.part_label="metadata",
		.partition={.scheme=BLK_PARTITION_GPT,.unique_guid={3}}};
	f->root->partitions[0]=&f->userdata;
	f->root->partitions[1]=&f->misc;
	f->root->partitions[2]=&f->metadata;
	f->second=(scsi_device){.host=&f->host,.lun=5,.sector_size=512,.online=true,.users=1};
	f->second.disk=(gendisk){.capacity=200000,.logical_block_size=512,
		.private=&f->second,.diskseq=0x1005,.media_generation=0x2005,
		.registered=true,.hardware_read_only=true};
	f->q.dev=&f->dev,f->q.host=&f->host,f->q.request=f->upiu;
	f->window=(qcom_ufs_s11_window){.new_end=50001,.old_end=60000,.target_lun=4,
		.range_count=4,.ranges={{51000,8},{52000,8},{53000,8},{54000,16}}};
	f->write=(scsi_command){.device=&f->device,.cdb_len=10,.data=f->data,.data_len=512,
		.direction=SCSI_DATA_TO_DEVICE};
	f->host.devices=&f->device,mutex_init(&f->host.lock,"ufs-test");
	blk_readonly_init(&f->q.readonly),f->q.readonly.enabled=true;
	f->root->readonly_policy=&f->q.readonly;
	f->second.disk.readonly_policy=&f->q.readonly;
	if(fs_verified){
		qcom_ufs_fs_verified_info info={.fs_end=fs_end,.target_lun=4,
			.userdata_name_len=8,.userdata_name="userdata",.userdata_guid={1}};
		int r;
		f->q.readonly_bound=true,f->q.readonly_key=&f->key;
		f->q.readonly_lun=f->device.lun,f->q.readonly_start=f->userdata.start_sector;
		f->q.readonly_sectors=f->userdata.capacity;
		r=qcom_ufs_readonly_arm_fs_verified(f->root,&f->key,&f->owner_cookie,&f->verifier);
		fixture_check(!r,"fixture creates bound S10 verifier");
		if(r)return;
		r=qcom_ufs_readonly_begin_fs_verified(f->root,f->verifier,&info,&f->token);
		fixture_check(!r,"fixture begins S10 transition");
		if(r)return;
		fixture_check(!qcom_ufs_readonly_commit_fs_verified(f->root,f->token),
			"fixture commits S10 transition");
	}
}

static void fixture(staged_fixture*f,bool fs_verified,unsigned*passed,unsigned*failed){
	fixture_end(f,50001,fs_verified,passed,failed);
}

static qcom_ufs_s11_window*mutated_window;
static void mutate_window_after_validation(void){
	if(!mutated_window)return;
	mutated_window->ranges[0]=(qcom_ufs_s11_range){0,68};
	mutated_window->range_count=9;
}

static int open_s11(staged_fixture*f){
	return qcom_ufs_readonly_open_s11_window(f->root,f->token,&f->window,&f->handle);
}

static void finish_pending(staged_fixture*f){
	f->q.readonly_pending=false;
	f->q.readonly_window_issued=f->q.readonly_window_queued;
	f->q.readonly_window_completed=f->q.readonly_window_issued;
}

static void write10(uint8_t*cdb,uint32_t lba,uint16_t blocks){
	memzero(cdb,SCSI_MAX_CDB_SIZE),cdb[0]=SCSI_OP_WRITE_10;
	cdb[2]=(uint8_t)(lba>>24),cdb[3]=(uint8_t)(lba>>16),cdb[4]=(uint8_t)(lba>>8),
		cdb[5]=(uint8_t)lba,cdb[7]=(uint8_t)(blocks>>8),cdb[8]=(uint8_t)blocks;
}

static void destructive_cdb(uint8_t*cdb,unsigned size){
	memzero(cdb,SCSI_MAX_CDB_SIZE);
	if(size==6){
		cdb[1]=(uint8_t)(51000U>>16),cdb[2]=(uint8_t)(51000U>>8),cdb[3]=(uint8_t)51000U;
		cdb[4]=1;
	}else if(size>=10){
		cdb[2]=(uint8_t)(51000U>>24),cdb[3]=(uint8_t)(51000U>>16),
			cdb[4]=(uint8_t)(51000U>>8),cdb[5]=(uint8_t)51000U;
	}
}

static void read10(uint8_t*cdb,uint32_t lba,uint16_t blocks){
	memzero(cdb,SCSI_MAX_CDB_SIZE),cdb[0]=SCSI_OP_READ_10;
	cdb[2]=(uint8_t)(lba>>24),cdb[3]=(uint8_t)(lba>>16),cdb[4]=(uint8_t)(lba>>8),
		cdb[5]=(uint8_t)lba,cdb[7]=(uint8_t)(blocks>>8),cdb[8]=(uint8_t)blocks;
}

static void rpmb_frame(uint8_t*frame,uint16_t type,uint16_t address,uint16_t blocks){
	memzero(frame,RPMB_FRAME_SIZE);
	frame[504]=(uint8_t)(address>>8),frame[505]=(uint8_t)address;
	frame[506]=(uint8_t)(blocks>>8),frame[507]=(uint8_t)blocks;
	frame[510]=(uint8_t)(type>>8),frame[511]=(uint8_t)type;
}

typedef struct rpmb_fake{
	unsigned submits;
	int error;
}rpmb_fake;

static int rpmb_submit(void*data,bool send,void*buffer,size_t size){
	rpmb_fake*f=data;
	(void)send;
	if(size!=RPMB_FRAME_SIZE||!buffer)return EINVAL;
	f->submits++;
	return f->error;
}

static int ufs_staged_write_policy_selftest(void){
	unsigned passed=0,failed=0;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	{
		static const struct{uint8_t op,size,direction;size_t bytes;const char*name;}cases[]={
			{0x0a,6,SCSI_DATA_TO_DEVICE,512,"R-05: WRITE(6) denied"},
			{0xaa,12,SCSI_DATA_TO_DEVICE,512,"R-05: WRITE(12) denied"},
			{0x41,10,SCSI_DATA_TO_DEVICE,512,"R-01: WRITE SAME(10) denied"},
			{0x93,16,SCSI_DATA_TO_DEVICE,512,"R-01: WRITE SAME(16) denied"},
			{0x42,10,SCSI_DATA_TO_DEVICE,512,"R-01: UNMAP denied"},
			{0x04,6,SCSI_DATA_NONE,0,"R-06: FORMAT UNIT denied"},
			{0x15,6,SCSI_DATA_TO_DEVICE,512,"R-01: MODE SELECT(6) denied"},
			{0x55,10,SCSI_DATA_TO_DEVICE,512,"R-01: MODE SELECT(10) denied"},
			{0xb5,12,SCSI_DATA_TO_DEVICE,512,"R-01: SECURITY PROTOCOL OUT denied"},
			{0x3b,10,SCSI_DATA_TO_DEVICE,512,"R-06: WRITE BUFFER denied"},
			{0x1b,6,SCSI_DATA_NONE,0,"R-06: START STOP UNIT denied"},
			{0x89,16,SCSI_DATA_TO_DEVICE,512,"R-06: COMPARE AND WRITE denied"},
			{0x8f,16,SCSI_DATA_TO_DEVICE,512,"R-05: XDWRITEREAD(16) denied"},
			{0x8d,16,SCSI_DATA_TO_DEVICE,512,"R-06: UPDATE FIXED denied"},
		};
		for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
			static staged_fixture f;fixture(&f,true,&passed,&failed);
			check(!open_s11(&f),"R-01: exact S11 opens for destructive matrix");
			if(!f.handle)continue;
			write10(f.write.cdb,51000,1);
			check(!qcom_ufs_readonly_queue(&f.q,&f.write),
				"N-01: allowed WRITE(10) succeeds in the open window");
			finish_pending(&f);
			destructive_cdb(f.write.cdb,cases[i].size);
			f.write.cdb[0]=cases[i].op,f.write.cdb_len=cases[i].size;
			f.write.direction=cases[i].direction;
			f.write.data_len=cases[i].bytes,f.write.data=cases[i].bytes?f.data:NULL;
			qcom_ufs_readonly_reason want=cases[i].op==0x42?QCOM_UFS_RO_REASON_UNMAP:
				QCOM_UFS_RO_REASON_COMMAND;
			check(qcom_ufs_readonly_queue(&f.q,&f.write)==EROFS&&
				qcom_ufs_readonly_last_reason(f.root)==want,cases[i].name);
		}
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		check(!open_s11(&f),"R-01: S11 opens for positive wire cases");
		write10(f.write.cdb,51000,1);
		check(!qcom_ufs_readonly_queue(&f.q,&f.write),"R-01: listed WRITE(10) admitted");
		finish_pending(&f);
		memzero(f.write.cdb,sizeof(f.write.cdb)),f.write.cdb[0]=SCSI_OP_SYNCHRONIZE_CACHE;
		f.write.cdb_len=10,f.write.direction=SCSI_DATA_NONE,f.write.data=NULL,f.write.data_len=0;
		check(!qcom_ufs_readonly_queue(&f.q,&f.write),"R-01: exact SYNCHRONIZE CACHE admitted");
		finish_pending(&f);
		read10(f.write.cdb,30000,1);
		f.write.cdb_len=10,f.write.direction=SCSI_DATA_FROM_DEVICE,f.write.data=f.data,f.write.data_len=512;
		check(!qcom_ufs_readonly_queue(&f.q,&f.write),"R-01: read remains available in S11");
		finish_pending(&f);
		f.q.readonly_pending=false;
		check(qcom_ufs_readonly_issue(&f.q,UFS_UTP_CMD_SCSI,UFS_UTP_DIR_HOST_TO_DEVICE,512,NULL,NULL)==EROFS,
			"R-01: raw SCSI issue cannot bypass queue admission");
	}
	{
		static staged_fixture f;fixture(&f,false,&passed,&failed);
		check(qcom_ufs_prepare_query_flag(f.upiu,UFS_QUERY_SET_FLAG)==0,
			"R-02: build fDeviceInit SET query");
		check(qcom_ufs_readonly_issue(&f.q,UFS_UTP_CMD_DEVICE_MANAGEMENT,UFS_UTP_DIR_NONE,0,NULL,NULL)==EROFS,
			"R-02: fDeviceInit SET denied outside device bring-up");
		blk_readonly_init(&f.q.readonly),f.q.readonly.enabled=true;
		f.q.readonly_device_init=true,f.q.readonly_init_set=false;
		check(qcom_ufs_prepare_query_flag(f.upiu,UFS_QUERY_SET_FLAG)==0,
			"R-02: build startup fDeviceInit SET query");
		check(!qcom_ufs_readonly_issue(&f.q,UFS_UTP_CMD_DEVICE_MANAGEMENT,UFS_UTP_DIR_NONE,0,NULL,NULL)&&
			f.q.readonly_init_set,"R-02: one startup fDeviceInit SET admitted");
		blk_readonly_init(&f.q.readonly),f.q.readonly.enabled=true;
		f.q.readonly_device_init=false;
		check(qcom_ufs_readonly_issue(&f.q,UFS_UTP_CMD_DEVICE_MANAGEMENT,UFS_UTP_DIR_NONE,0,NULL,NULL)==EROFS,
			"R-02: repeated fDeviceInit SET denied");
		blk_readonly_init(&f.q.readonly),f.q.readonly.enabled=true;
		memzero(f.upiu,sizeof(f.upiu));
		f.upiu[0]=UFS_UPIU_QUERY_REQ,f.upiu[5]=UFS_QUERY_FUNC_WRITE,f.upiu[12]=0x02;
		check(qcom_ufs_readonly_issue(&f.q,UFS_UTP_CMD_DEVICE_MANAGEMENT,UFS_UTP_DIR_NONE,0,NULL,NULL)==EROFS,
			"R-02: descriptor write query denied");
		check(qcom_ufs_readonly_issue(&f.q,UFS_UTP_CMD_NATIVE,UFS_UTP_DIR_NONE,0,NULL,NULL)==EROFS,
			"R-01: native UPIU transfer denied");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		f.device.next=&f.second;
		f.second.disk.partitions[0]=&f.other_userdata;
		f.other_userdata=(gendisk){.parent=&f.second.disk,.start_sector=50000,.capacity=10000,
			.logical_block_size=512,.part_label="userdata",
			.partition={.scheme=BLK_PARTITION_GPT,.unique_guid={2}}};
		check(open_s11(&f)==EROFS&&qcom_ufs_readonly_last_reason(f.root)==QCOM_UFS_RO_REASON_OVERLAP,
			"R-03: duplicate userdata name across LUs denied");
		int lock=mutex_trylock(&f.host.lock);
		check(!lock,"MF-5: duplicate-name failure releases host lock");
		if(!lock)mutex_unlock(&f.host.lock);
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		f.device.next=&f.second,f.second.lun=4;
		check(open_s11(&f)==EROFS&&qcom_ufs_readonly_last_reason(f.root)==QCOM_UFS_RO_REASON_WRONG_ROOT,
			"R-03: ambiguous LUN identity denied");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		f.host.devices=&f.second;
		check(open_s11(&f)==EROFS,"R-03: target root missing from host list denied");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		f.window.target_lun=0xc4;
		check(open_s11(&f)==EROFS,"R-03: W-LUN is not a target LUN");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		check(qcom_ufs_readonly_open_s11_window(&f.userdata,f.token,&f.window,&f.handle)==EINVAL,
			"R-13: S11 requires the canonical whole disk, not a partition alias");
	}
	{
		static staged_fixture f;fixture(&f,false,&passed,&failed);
		uint8_t cdb[12]={0xb5,0xec,0,1,0,0,0,0,2,0,0,0},frame[RPMB_FRAME_SIZE];
		for(unsigned type=0;type<256;type++){
			bool allowed=type==RPMB_REQ_COUNTER||type==RPMB_REQ_READ;
			rpmb_frame(frame,(uint16_t)type,type==RPMB_REQ_READ?1:0,
				type==RPMB_REQ_READ?1:0);
			check((rpmb_ufs_readonly_validate(cdb,sizeof(cdb),true,frame,sizeof(frame))==0)==allowed,
				"R-04: RPMB admits only COUNTER/READ frames");
		}
		f.device.lun=0xc4,f.q.readonly_rpmb_size=256;
		f.write.cdb_len=12,f.write.direction=SCSI_DATA_TO_DEVICE,f.write.data=f.data,f.write.data_len=512;
		f.write.device=&f.device;
		memcpy(f.write.cdb,cdb,sizeof(cdb));
		rpmb_frame(frame,RPMB_REQ_READ,1,1),memcpy(f.data,frame,sizeof(frame));
		blk_readonly_init(&f.q.readonly),f.q.readonly.enabled=true,f.q.readonly_pending=false;
		f.q.readonly_rpmb_count=0,f.q.readonly_rpmb_sense=true;
		check(!qcom_ufs_readonly_queue(&f.q,&f.write),"R-04/MF-6: RPMB READ frame admitted");
		f.q.readonly_pending=false;
		rpmb_frame(frame,1,0,1),memcpy(f.data,frame,sizeof(frame));
		blk_readonly_init(&f.q.readonly),f.q.readonly.enabled=true,f.q.readonly_pending=false;
		check(qcom_ufs_readonly_queue(&f.q,&f.write)==EROFS,
			"R-04: RPMB WRITE frame denied");
		memset(f.data,0,sizeof(f.data));
		static const uint8_t in[12]={0xa2,0xec,0,1,0,0,0,0,2,0,0,0};
		memcpy(f.write.cdb,in,sizeof(in)),f.write.direction=SCSI_DATA_FROM_DEVICE;
		blk_readonly_init(&f.q.readonly),f.q.readonly.enabled=true,f.q.readonly_pending=false;
		f.q.readonly_rpmb_count=1;
		check(!qcom_ufs_readonly_queue(&f.q,&f.write),"R-04: RPMB READ response admitted after OUT");
		qcom_ufs_readonly_complete(&f.q,&f.write,0);
		check(!f.q.readonly_rpmb_count,"R-04: RPMB transaction count clears on completion");
		static rpmb_fake fake;static rpmb_reader reader;uint8_t response[RPMB_FRAME_SIZE];
		fake=(rpmb_fake){0},rpmb_reader_init(&reader,rpmb_submit,&fake);
		rpmb_frame(frame,1,0,1);
		check(rpmb_readonly_route(&reader,frame,sizeof(frame),response,sizeof(response))==EROFS&&
			!fake.submits,"R-04: generic RPMB route denies mutation before submit");
		rpmb_frame(frame,RPMB_REQ_READ,1,1);
		check(!rpmb_readonly_route(&reader,frame,sizeof(frame),response,sizeof(response))&&
			fake.submits==2,"R-04: generic RPMB route permits only read pair");
	}
	{
		static staged_fixture f;fixture(&f,false,&passed,&failed);
		static staged_fixture other;fixture(&other,true,&passed,&failed);
		static blk_crypto_key wrong_key;
		qcom_ufs_fs_verified_info info={.fs_end=50001,.target_lun=4,
			.userdata_name_len=8,.userdata_name="userdata",.userdata_guid={1}};
		qcom_ufs_fs_verified_token*token;
		check(qcom_ufs_readonly_begin_fs_verified(f.root,NULL,&info,&token)==EROFS,
			"R-07: no verifier capability cannot begin a transition");
		f.q.readonly_bound=true,f.q.readonly_key=&f.key;
		f.q.readonly_lun=f.device.lun,f.q.readonly_start=f.userdata.start_sector;
		f.q.readonly_sectors=f.userdata.capacity;
		check(qcom_ufs_readonly_arm_fs_verified(f.root,&wrong_key,&f.owner_cookie,&f.verifier)==EROFS,
			"R-07: a caller without the S10 bound key cannot arm");
		check(!qcom_ufs_readonly_arm_fs_verified(f.root,&f.key,&f.owner_cookie,&f.verifier),
			"R-07: trusted verifier arms after S10 bind");
		check(qcom_ufs_readonly_arm_fs_verified(f.root,&f.key,&f.owner_cookie,&f.verifier)==EROFS,
			"R-07: a second caller cannot pre-empt the verifier");
		check(qcom_ufs_readonly_begin_fs_verified(f.root,other.verifier,&info,&token)==EROFS,
			"R-07: another verifier object cannot begin this transition");
		check(!qcom_ufs_readonly_begin_fs_verified(f.root,f.verifier,&info,&token),
			"R-07: verifier begins one transition");
		check(qcom_ufs_readonly_commit_fs_verified(other.root,token)==EINVAL,
			"R-07: token cannot be replayed on another controller");
		check(!qcom_ufs_readonly_commit_fs_verified(f.root,token),
			"R-07: verifier commits FS_VERIFIED");
		f.token=token;
		check(qcom_ufs_readonly_commit_fs_verified(f.root,token)==EINVAL,
			"R-07: committed token cannot be replayed");
		check(qcom_ufs_readonly_open_s11_window(f.root,NULL,&f.window,&f.handle)==EROFS,
			"R-08: a forged/absent capability cannot borrow S10");
		check(!open_s11(&f),"R-08: same verifier opens S11");
		qcom_ufs_write_window_handle*stale=f.handle;
		check(!qcom_ufs_readonly_close_window(f.handle),"R-08: owning handle closes S11");
		check(qcom_ufs_readonly_close_window(stale)==EINVAL,
			"MF-4: stale handle cannot close a later state");
		check(open_s11(&f)!=0,"MF-2: S11 cannot be reopened");
	}
	{
		static staged_fixture f;fixture(&f,false,&passed,&failed);
		qcom_ufs_fs_verified_info info={.fs_end=50001,.target_lun=4,
			.userdata_name_len=8,.userdata_name="userdata",.userdata_guid={1}};
		qcom_ufs_fs_verified_token*token=NULL;
		f.q.readonly_bound=true,f.q.readonly_key=&f.key;
		f.q.readonly_lun=f.device.lun,f.q.readonly_start=f.userdata.start_sector;
		f.q.readonly_sectors=f.userdata.capacity;
		check(!qcom_ufs_readonly_arm_fs_verified(f.root,&f.key,&f.owner_cookie,&f.verifier),
			"R-07: verifier arms for pre-commit rejection");
		check(!qcom_ufs_readonly_begin_fs_verified(f.root,f.verifier,&info,&token),
			"R-07: verifier begins the pre-commit token");
		check(qcom_ufs_readonly_open_s11_window(f.root,token,&f.window,&f.handle)==ENOTCONN&&
			qcom_ufs_readonly_last_reason(f.root)==QCOM_UFS_RO_REASON_NOT_FS_VERIFIED,
			"R-07: S11 denied before FS_VERIFIED commit");
		check(qcom_ufs_readonly_commit_fs_verified(f.root,token)==EINVAL,
			"MF-B: a denied pre-commit open invalidates the token");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		static staged_fixture other;fixture(&other,true,&passed,&failed);
		check(qcom_ufs_readonly_open_s11_window(f.root,other.token,&f.window,&f.handle)==ENOTCONN,
			"N-1: a token from another controller is rejected");
		check(!open_s11(&other),
			"N-1: rejecting a foreign token does not consume its owner token");
		check(!qcom_ufs_readonly_close_window(other.handle),
			"N-1: the foreign-token owner window still closes");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		static gendisk extra;
		extra=(gendisk){.parent=f.root,.start_sector=53004,.capacity=8,
			.logical_block_size=512,.part_label="metadata",
			.partition={.scheme=BLK_PARTITION_GPT,.unique_guid={4}}};
		f.root->partitions[3]=&extra;
		check(open_s11(&f)==EROFS&&
			qcom_ufs_readonly_last_reason(f.root)==QCOM_UFS_RO_REASON_OVERLAP,
			"R-09: non-denied partition overlap in userdata tail denied");
	}
	for(unsigned i=0;i<2;i++){
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		check(!open_s11(&f),"R-11: S11 opens for GPT read-only checks");
		write10(f.write.cdb,i?199999:0,1);
		check(qcom_ufs_readonly_queue(&f.q,&f.write)==EROFS&&
			qcom_ufs_readonly_last_reason(f.root)==QCOM_UFS_RO_REASON_OUT_OF_RANGE,
			i?"R-11: backup GPT LBA denied":"R-11: primary GPT LBA denied");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		check(!open_s11(&f),"R-10: S11 opens for generation checks");
		f.root->media_generation++;
		write10(f.write.cdb,51000,1);
		check(qcom_ufs_readonly_queue(&f.q,&f.write)==EROFS&&
			qcom_ufs_readonly_last_reason(f.root)==QCOM_UFS_RO_REASON_WRONG_ROOT,
			"R-10: media generation change invalidates S11");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		check(!open_s11(&f),"R-10: S11 opens for diskseq checks");
		f.root->diskseq++;
		write10(f.write.cdb,51000,1);
		check(qcom_ufs_readonly_queue(&f.q,&f.write)==EROFS,
			"R-10: diskseq change invalidates S11");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		check(!open_s11(&f),"R-13: S11 opens for LUN identity checks");
		f.device.sector_size=4096;
		write10(f.write.cdb,51000,1);
		check(qcom_ufs_readonly_queue(&f.q,&f.write)==EROFS,
			"R-13: sector-size change on the bound LUN invalidates S11");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		check(!open_s11(&f),"R-13: S11 opens for alias checks");
		f.write.device=&f.second;
		write10(f.write.cdb,51000,1);
		check(qcom_ufs_readonly_queue(&f.q,&f.write)==EROFS,
			"R-13: another LUN device cannot borrow the S11 window");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		check(!open_s11(&f),"R-12: S11 opens for gap/content boundary checks");
		write10(f.write.cdb,50008,1);
		check(qcom_ufs_readonly_queue(&f.q,&f.write)==EROFS,
			"R-12: unlisted tail gap denied");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		check(!open_s11(&f),"R-14: S11 opens for busy close");
		write10(f.write.cdb,51000,1);
		check(!qcom_ufs_readonly_queue(&f.q,&f.write),"R-14: queue one audited write");
		check(qcom_ufs_readonly_close_window(f.handle)==EBUSY&&
			qcom_ufs_readonly_last_reason(f.root)==QCOM_UFS_RO_REASON_BUSY&&
			blk_readonly_stopped(&f.q.readonly),"R-14: busy close stops the firewall");
		check(qcom_ufs_hw_init(&f.q)==EROFS,"R-14: hardware reset denied while closing");
		write10(f.write.cdb,52000,1);
		check(qcom_ufs_readonly_queue(&f.q,&f.write)==EROFS&&
			qcom_ufs_readonly_last_reason(f.root)==QCOM_UFS_RO_REASON_CLOSED,
			"R-14: closing state rejects new queue traffic");
		finish_pending(&f);
		check(!qcom_ufs_readonly_close_window(f.handle),"R-14: caller retries close after completion");
		check(!f.q.readonly_window_ranges&&!f.q.readonly_window_open,
			"R-14: retry releases ranges and terminal state");
		check(qcom_ufs_hw_init(&f.q)==EROFS,"R-14: hardware reset stays denied after S11");
		check(f.q.readonly_finished,"N-05: S11 close marks the policy finished");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		mutated_window=&f.window;
		qcom_ufs_readonly_test_window_validated=mutate_window_after_validation;
		int r=open_s11(&f);
		qcom_ufs_readonly_test_window_validated=NULL;
		mutated_window=NULL;
		check(!r&&f.q.readonly_window_range_count==4,
			"MF-A: post-validation caller mutation cannot alter the window");
		write10(f.write.cdb,51000,1);
		check(!qcom_ufs_readonly_queue(&f.q,&f.write),
			"MF-A: validated range remains admitted");
		finish_pending(&f);
		write10(f.write.cdb,0,1);
		check(qcom_ufs_readonly_queue(&f.q,&f.write)==EROFS,
			"MF-A: injected GPT range from caller mutation is not admitted");
	}
	{
		static staged_fixture f;fixture_end(&f,50002,true,&passed,&failed);
		check(open_s11(&f)==ERANGE&&!f.handle,
			"MF-B: new_end below the S10 verified fs end is denied");
		f.window.new_end=50002;
		check(qcom_ufs_readonly_open_s11_window(f.root,f.token,&f.window,&f.handle)==ENOTCONN,
			"MF-B: a failed S11 open consumes the S10 token");
	}
	{
		static staged_fixture f;fixture_end(&f,50001,true,&passed,&failed);
		check(!open_s11(&f),"MF-B: new_end equal to the verified fs end is admitted");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		f.root->diskseq++;
		check(open_s11(&f)==EROFS,
			"MF-B: disk identity changed after S10 is denied");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		f.userdata.partition.unique_guid[0]=9;
		check(open_s11(&f)==EROFS,
			"MF-B: userdata PARTUUID changed after S10 is denied");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		strlcpy(f.userdata.part_label,"other",sizeof(f.userdata.part_label));
		check(open_s11(&f)==EROFS,
			"MF-B: userdata name changed after S10 is denied");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		static scsi_device alias;
		alias=(scsi_device){.host=&f.host,.lun=6,.sector_size=512,.online=true,.users=1};
		alias.disk=(gendisk){.readonly_policy=&f.q.readonly,.private=&alias,
			.logical_block_size=512,.hardware_read_only=true};
		check(qcom_ufs_readonly_arm_fs_verified(&alias.disk,&f.key,&f.owner_cookie,&f.verifier)==EROFS&&
			qcom_ufs_readonly_last_reason(&alias.disk)==QCOM_UFS_RO_REASON_WRONG_ROOT,
			"Gemini-3: an unregistered alias device cannot become the window owner");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		check(!open_s11(&f),"N-02: S11 opens before teardown");
		qcom_ufs_write_window_handle*handle=f.handle;
		check(f.device.users==2&&f.root->openers==2,
			"N-02: window pins the device and both disk objects");
		check(qcom_ufs_readonly_arm_fs_verified(f.root,&f.key,&f.owner_cookie,&f.verifier)==EROFS,
			"N-03: an active S11 blocks arming another S10 transition");
		qcom_ufs_readonly_teardown(&f.q);
		check(!f.q.readonly_window_open&&!f.q.readonly_window_ranges&&
			f.q.readonly_finished,"N-02: teardown clears the live window state");
		check(f.device.users==1&&f.root->openers==0,
			"N-02: teardown releases every window reference");
		check(qcom_ufs_readonly_close_window(handle)==EINVAL,
			"N-02: close after teardown fails without dereferencing freed state");
		write10(f.write.cdb,51000,1);
		check(qcom_ufs_readonly_queue(&f.q,&f.write)==EROFS&&
			blk_disk_read_only(f.root),"N-02: admission after teardown is fail closed");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		qcom_ufs_write_window_handle*second=NULL;
		check(!open_s11(&f),"MF-1: first S11 window opens");
		check(f.device.users==2&&f.root->openers==2,
			"MF-1: first window owns all expected references");
		check(qcom_ufs_readonly_open_s11_window(f.root,f.token,&f.window,&second)==EBUSY&&
			!second,"MF-1: second open fails while the first window is live");
		check(f.device.users==2&&f.root->openers==2,
			"MF-1: failed second open keeps the live window pins");
		check(qcom_ufs_hw_init(&f.q)==EROFS,
			"MF-1: reset remains blocked after the failed second open");
		check(!qcom_ufs_readonly_close_window(f.handle),
			"MF-1: original window still closes after the failed second open");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		check(!open_s11(&f),"Gemini-2: S11 opens before partition generation change");
		check(blk_parse_partitions(f.root)==EBUSY,
			"Gemini-2: partition rescan is rejected while S11 is open");
		blk_disk_bump_partition_generation(f.root);
		write10(f.write.cdb,51000,1);
		check(qcom_ufs_readonly_queue(&f.q,&f.write)==EROFS,
			"Gemini-2/N-04: partition generation change invalidates S11");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		f.root->in_flight=1;
		check(open_s11(&f)==EBUSY,"Gemini-2: open rejects an in-progress partition scan");
		f.root->in_flight=0;
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		f.device.online=false;
		check(open_s11(&f)==EROFS,"Gemini-6: offline canonical device is denied");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		f.root->registered=false;
		check(open_s11(&f)==EROFS,"Gemini-6: unregistered root disk is denied");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		check(blk_disk_read_only(f.root)&&blk_disk_read_only(&f.second.disk),
			"Gemini-7: all LUNs report read-only before S11");
		check(!open_s11(&f),"Gemini-7: S11 opens on the target LUN");
		check(!blk_disk_read_only(f.root)&&blk_disk_read_only(&f.userdata)&&
			blk_disk_read_only(&f.second.disk),
			"Gemini-7: only the window disk reports writable during S11");
		check(!qcom_ufs_readonly_close_window(f.handle),
			"Gemini-7: S11 closes after the reporting check");
		check(blk_disk_read_only(f.root),
			"Gemini-7: the target LUN returns read-only after close");
	}
	{
		static staged_fixture f;fixture(&f,true,&passed,&failed);
		f.device.sector_size=777;
		check(open_s11(&f)==EROFS,"MF-5: invalid sector geometry rejected");
		int lock=mutex_trylock(&f.host.lock);
		check(!lock,"MF-5: invalid S11 geometry releases host lock");
		if(!lock)mutex_unlock(&f.host.lock);
	}
	#undef check
	log_info("=== UFS staged write policy self test: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(ufs_staged_write_policy,"ufs-staged-write-policy",
	"S11 userdata, LUN identity, GPT and window lifecycle policy",
	ufs_staged_write_policy_selftest,SELFTEST_DEFAULT);
