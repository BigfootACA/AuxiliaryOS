/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mmc-emmc-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>
#include<kernel/storage/mmc.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>

#define EMMC_TEST_OPCODES 32U
#define EMMC_TEST_EXT_CSD_REV 192U
#define EMMC_TEST_SEC_CNT 212U
#define EMMC_TEST_CARD_TYPE 196U
#define MMC_BLOCK_MAX_DISKS_TEST 256U

typedef struct emmc_test{
	mmc_host host;
	device dev;
	fdt tree;
	char tree_storage[256];
	uint8_t ext_csd[MMC_EXT_CSD_SIZE];
	uint32_t cid[4];
	uint32_t csd[4];
	uint8_t opcodes[EMMC_TEST_OPCODES];
	unsigned count,cond_calls,cond_ready_after;
	unsigned status_calls,status_busy_calls;
	uint32_t status;
	unsigned clock,width;
	mmc_timing timing;
	mmc_signal_voltage voltage;
	uint8_t switch_index,switch_value;
	uint8_t switch_indices[EMMC_TEST_OPCODES];
	unsigned switch_count;
	uint32_t tuning_opcode;
	unsigned tuning_calls;
	unsigned tuning_fail_at;
	unsigned hs400_prepares,hs400_downgrades,hs400_completes;
	unsigned strobe_calls;
	unsigned cmdq_host_calls;
	bool cmdq_host_fail;
	blk_crypto_profile crypto;
	unsigned crypto_prepares,crypto_finishes,crypto_failures;
	uint64_t crypto_dun[8];
	bool crypto_fail;
	bool crypto_finish_fail;
	bool crypto_programmed;
	uint32_t read_arg;
	unsigned read_blocks;
	uint32_t erase_start,erase_end,erase_arg;
	bool stop_seen;
	bool powered,power_off_seen;
	int fail_opcode,fail_error;
	unsigned fail_after;
	bool cond_timeout,switch_error;
	bool bad_wide_readback;
	bool tuning_fail;
	bool fail_hs400;
	bool strobe;
}emmc_test;

static size_t passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

static void emmc_csd_bits(uint32_t*csd,unsigned bit_start,unsigned count,
			  uint32_t value)
{
	for(unsigned i=0;i<count;i++){
		unsigned bit=bit_start+i;
		uint32_t mask=1U<<(bit%32);
		if(value&(1U<<i))csd[3-bit/32]|=mask;
		else csd[3-bit/32]&=~mask;
	}
}

static void emmc_csd_set(uint32_t*csd,unsigned structure,unsigned m,unsigned e)
{
	memzero(csd,4*sizeof(*csd));
	emmc_csd_bits(csd,126,2,structure);
	emmc_csd_bits(csd,62,12,m);
	emmc_csd_bits(csd,47,3,e);
	emmc_csd_bits(csd,80,4,9);
}

static int emmc_test_request(mmc_host*host,mmc_request*request){
	emmc_test*t=container_of(host,emmc_test,host);
	mmc_command*cmd=request->cmd;
	if(t->count<EMMC_TEST_OPCODES)t->opcodes[t->count++]=cmd->opcode;
	memzero(cmd->resp,sizeof(cmd->resp));
	if(t->fail_opcode&&cmd->opcode==t->fail_opcode&&
	   (!t->fail_after||t->cond_calls>=t->fail_after)){
		cmd->error=t->fail_error?:EIO;
		request->done(request);
		return 0;
	}
	switch(cmd->opcode){
	case 0:break;
	case 1:
		t->cond_calls++;
		if(!t->cond_timeout&&t->cond_calls>=t->cond_ready_after)
			cmd->resp[0]=MMC_OCR_CARD_BUSY|MMC_OCR_SECTOR_MODE|
				MMC_OCR_VDD_MASK;
		break;
	case 2:memcpy(cmd->resp,t->cid,sizeof(t->cid));break;
	case 3:cmd->resp[0]=cmd->arg|MMC_STATUS_READY_STATE;break;
	case 9:memcpy(cmd->resp,t->csd,sizeof(t->csd));break;
	case 7:cmd->resp[0]=MMC_STATUS_READY_FOR_DATA|(MMC_STATUS_READY_STATE<<9);break;
	case 8:
		/* SD CMD8 asks for the R7 voltage answer; eMMC CMD8 reads EXT_CSD. */
		if(!request->data)cmd->resp[0]=0x1aa;
		else if(request->data->blksz!=MMC_EXT_CSD_SIZE||
			request->data->blocks!=1||
			!(request->data->flags&MMC_DATA_READ))
			request->data->error=EINVAL;
		else{
			memcpy(request->data->buf,t->ext_csd,MMC_EXT_CSD_SIZE);
			if(t->bad_wide_readback&&t->width==8)
				((uint8_t*)request->data->buf)[EMMC_TEST_CARD_TYPE]^=0xff;
		}
		break;
	case 6:
		t->switch_index=(cmd->arg>>16)&0xffU;
		t->switch_value=(cmd->arg>>8)&0xffU;
		if(t->switch_count<EMMC_TEST_OPCODES)
			t->switch_indices[t->switch_count++]=t->switch_index;
		if(t->switch_index==15)t->ext_csd[15]=t->switch_value;
		if(t->switch_index==183)t->ext_csd[183]=t->switch_value;
		if(t->switch_index==185)t->ext_csd[185]=t->switch_value;
		cmd->resp[0]=MMC_STATUS_READY_FOR_DATA;
		if(t->fail_hs400&&t->switch_index==185&&t->switch_value==3){
			t->fail_hs400=false;
			cmd->resp[0]|=MMC_STATUS_SWITCH_ERROR;
		}
		break;
	case 17:case 18:
		t->read_arg=cmd->arg,t->read_blocks=request->data?request->data->blocks:0;
		/* The host driver owns CMD12; the core must supply it in the request. */
		t->stop_seen=request->stop&&request->stop->opcode==12;
		if(request->data){
			if(host->max_req_size&&
			   request->data->blocks*request->data->blksz>host->max_req_size){
				request->data->error=E2BIG;
				break;
			}
			for(unsigned i=0;i<request->data->blocks;i++)
				memset((uint8_t*)request->data->buf+i*512,
				       (uint8_t)(cmd->arg+i),512);
		}
		break;
	case 13:
		t->status_calls++;
		if(t->status_busy_calls){
			t->status_busy_calls--;
			t->status=0;
		}else t->status=MMC_STATUS_READY_FOR_DATA|(MMC_STATUS_READY_STATE<<9);
		if(t->switch_error)t->status|=MMC_STATUS_SWITCH_ERROR;
		cmd->resp[0]=t->status;
		break;
		case 35:t->erase_start=cmd->arg;break;
		case 36:t->erase_end=cmd->arg;break;
		case 38:t->erase_arg=cmd->arg;break;
	}
	request->done(request);
	return 0;
}

static int emmc_test_ios(mmc_host*host,unsigned clock,unsigned width,bool power){
	emmc_test*t=container_of(host,emmc_test,host);
	t->clock=clock,t->width=width,t->powered=power;
	if(!power)t->power_off_seen=true;
	return 0;
}

static int emmc_test_timing(mmc_host*host,mmc_timing timing){
	container_of(host,emmc_test,host)->timing=timing;
	return 0;
}

static int emmc_test_voltage(mmc_host*host,mmc_signal_voltage voltage){
	container_of(host,emmc_test,host)->voltage=voltage;
	return 0;
}

static int emmc_test_tuning(mmc_host*host,uint32_t opcode){
	emmc_test*t=container_of(host,emmc_test,host);
	t->tuning_calls++,t->tuning_opcode=opcode;
	if(t->tuning_fail)return EIO;
	if(t->tuning_fail_at&&t->tuning_calls>=t->tuning_fail_at)return EIO;
	return 0;
}

static int emmc_test_hs400_prepare(mmc_host*host){
	container_of(host,emmc_test,host)->hs400_prepares++;
	return 0;
}

static int emmc_test_hs400_downgrade(mmc_host*host){
	container_of(host,emmc_test,host)->hs400_downgrades++;
	return 0;
}

static int emmc_test_hs400_complete(mmc_host*host){
	container_of(host,emmc_test,host)->hs400_completes++;
	return 0;
}

static int emmc_test_crypto_prepare(mmc_host*host,mmc_request*mrq){
	emmc_test*t=container_of(host,emmc_test,host);
	mmc_crypto_ctx*ctx=mrq&&mrq->data?mrq->data->crypto:NULL;
	if(!ctx||!ctx->valid)return EINVAL;
	if(t->crypto_prepares<8)
		t->crypto_dun[t->crypto_prepares]=ctx->dun[0];
	t->crypto_prepares++;
	t->crypto_programmed=true;
	return t->crypto_fail?EIO:0;
}

static void emmc_test_crypto_finish(mmc_host*host,mmc_request*mrq,bool success){
	emmc_test*t=container_of(host,emmc_test,host);
	(void)mrq;
	t->crypto_programmed=false;
	t->crypto_finishes++;
	if(!success)t->crypto_failures++;
}

static blk_crypto_profile*emmc_test_crypto_profile(mmc_host*host){
	return &container_of(host,emmc_test,host)->crypto;
}

static int emmc_test_cmdq_enable(mmc_host*host){
	emmc_test*t=container_of(host,emmc_test,host);
	t->cmdq_host_calls++;
	return t->cmdq_host_fail?EIO:0;
}

static int emmc_test_strobe(mmc_host*host,bool enable){
	emmc_test*t=container_of(host,emmc_test,host);
	t->strobe_calls++,t->strobe=enable;
	return 0;
}

/* Requests finish inside .request, so there is never one left to cancel. */
static int emmc_test_cancel(mmc_host*host,mmc_request*request){
	(void)host;(void)request;
	return ENOENT;
}

static const mmc_host_ops emmc_test_ops={
	.request=emmc_test_request,.cancel_request=emmc_test_cancel,
	.set_ios=emmc_test_ios,
	.set_timing=emmc_test_timing,.set_signal_voltage=emmc_test_voltage,
	.execute_tuning=emmc_test_tuning,
	.hs400_prepare=emmc_test_hs400_prepare,
	.hs400_downgrade=emmc_test_hs400_downgrade,
	.hs400_complete=emmc_test_hs400_complete,
	.set_enhanced_strobe=emmc_test_strobe,
	.cmdq_enable=emmc_test_cmdq_enable,
	.crypto_prepare=emmc_test_crypto_prepare,
	.crypto_finish=emmc_test_crypto_finish,
	.crypto_profile=emmc_test_crypto_profile,
};

static bool emmc_test_has_index(emmc_test*t,unsigned index){
	for(unsigned i=0;i<t->switch_count;i++)
		if(t->switch_indices[i]==index)return true;
	return false;
}

static bool emmc_test_has_opcode(emmc_test*t,unsigned opcode){
	for(unsigned i=0;i<t->count;i++)
		if(t->opcodes[i]==opcode)return true;
	return false;
}

static bool emmc_test_sequence(emmc_test*t,const uint8_t*expected,unsigned length){
	unsigned at=0;
	/* CMD1 repeats while the card is busy; compare the compressed sequence. */
	for(unsigned i=0;i<t->count;i++){
		if(i&&t->opcodes[i]==t->opcodes[i-1])continue;
		if(at>=length||t->opcodes[i]!=expected[at])return false;
		at++;
	}
	return at==length;
}

static void emmc_test_setup(emmc_test*t){
	memzero(t,sizeof(*t));
	t->host=(mmc_host){
		.name="mmc-emmc-selftest",
		.ops=&emmc_test_ops,
		.f_min=MMC_IDENTIFY_CLOCK,.f_max=52000000,
		.max_blk_size=512,.max_blk_count=65535,.bus_width=8,
	};
	strlcpy(t->dev.id,"mmc-emmc-selftest",sizeof(t->dev.id));
	t->host.dev=&t->dev;
	t->tree=t->tree_storage;
	if(!fdt_create_empty_tree(t->tree,sizeof(t->tree_storage)))
		t->dev.of=(of_node){.fdt=&t->tree,.node=0};
	t->cond_ready_after=3;
	t->ext_csd[EMMC_TEST_EXT_CSD_REV]=5;
	t->ext_csd[EMMC_TEST_SEC_CNT+0]=0x00;
	t->ext_csd[EMMC_TEST_SEC_CNT+1]=0x00;
	t->ext_csd[EMMC_TEST_SEC_CNT+2]=0x00;
	t->ext_csd[EMMC_TEST_SEC_CNT+3]=0x01;
	t->ext_csd[EMMC_TEST_CARD_TYPE]=0x07;
	emmc_csd_set(t->csd,2,0x100,9);
}

static void emmc_test_identify(emmc_test*t){
	static const uint8_t sequence[]={0,1,2,3,9,7,8};
	check(!mmc_add_host(&t->host),"register the eMMC test host");
	check(!mmc_mmc_init(&t->host),"identify an eMMC at legacy speed");
	check(t->host.card&&t->host.card->type==MMC_CARD_TYPE_MMC,
	      "identification publishes an MMC card reference");
	check(t->host.card&&t->host.card->block_size==512&&
	      t->host.card->rca==MMC_DEFAULT_RCA,
	      "the host chooses the RCA and 512-byte blocks");
	check(t->powered&&t->clock==MMC_IDENTIFY_CLOCK&&t->width==1,
	      "identification stays powered at 400 kHz on one data line");
	check(emmc_test_sequence(t,sequence,sizeof(sequence)),
	      "the eMMC init sequence is CMD0/1/2/3/9/7/8");
	check(!emmc_test_has_opcode(t,55)&&!emmc_test_has_opcode(t,41),
	      "eMMC identification never issues SD CMD55/ACMD41");
}

static void emmc_test_legacy(emmc_test*t){
	emmc_test_setup(t);
	t->ext_csd[EMMC_TEST_EXT_CSD_REV]=1;
	memzero(t->ext_csd+EMMC_TEST_SEC_CNT,4);
	emmc_csd_set(t->csd,2,0xfff,7);
	emmc_test_identify(t);
	check(t->host.card&&t->host.card->capacity==4096&&
	      t->host.card->byte_addressed&&t->host.card->ext_csd_rev==1,
	      "a pre-EXT_CSD card falls back to byte-addressed CSD capacity");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);
}

static void emmc_test_cond_timeout(emmc_test*t){
	mmc_card*card;
	emmc_test_setup(t);
	t->cond_timeout=true;
	check(!mmc_add_host(&t->host),"register the CMD1 timeout host");
	check((card=mmc_alloc_card(&t->host))!=NULL,"allocate the CMD1 timeout card");
	check(mmc_mmc_identify(card)==ETIMEDOUT,
	      "a card that never leaves idle reports CMD1 timeout");
	mmc_free_card(card);
	check(!t->host.card&&t->power_off_seen&&!t->powered,
	      "a CMD1 timeout powers the card off and drops the reference");
	(void)mmc_remove_host(&t->host);
}

static void emmc_test_empty_slot(emmc_test*t){
	mmc_card*card;
	for(unsigned replies=0;replies<2;replies++){
		emmc_test_setup(t);
		t->fail_opcode=1;
		t->fail_error=ETIMEDOUT;
		t->fail_after=replies;
		t->cond_ready_after=2;
		check(!mmc_add_host(&t->host),"register a bounded no-response host");
		card=mmc_alloc_card(&t->host);
		check(card!=NULL,"allocate the no-response probe card");
		if(card){
			check(mmc_mmc_identify(card)==(replies?ETIMEDOUT:ENOMEDIUM),
			      "distinguish an empty slot from a responding card that times out");
			mmc_free_card(card);
		}
		check(t->cond_calls==replies&&!t->powered&&!t->host.card,
		      "stop discovery at the first transport timeout and power off");
		(void)mmc_remove_host(&t->host);
	}
}

static void emmc_test_ext_csd_errors(emmc_test*t){
	static const uint8_t bad_structure[]={0,1,2,3,9,7,8};
	emmc_test_setup(t);
	emmc_csd_set(t->csd,0,0,0);
	check(!mmc_add_host(&t->host),"register the bad-CSD host");
	check(mmc_mmc_init(&t->host)==EINVAL&&!t->host.card,
	      "CSD structure zero is rejected without a card reference");
	check(t->power_off_seen&&!t->powered,"a bad CSD powers the card off");
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	emmc_csd_set(t->csd,3,0,0);
	t->ext_csd[194]=3;
	check(!mmc_add_host(&t->host),"register the bad EXT_CSD host");
	check(mmc_mmc_init(&t->host)==EINVAL&&!t->host.card,
	      "an unsupported EXT_CSD structure is rejected");
	check(emmc_test_sequence(t,bad_structure,sizeof(bad_structure)),
	      "the EXT_CSD structure is checked after CMD8");
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	memzero(t->ext_csd+EMMC_TEST_SEC_CNT,4);
	emmc_csd_set(t->csd,2,0,0);
	check(!mmc_add_host(&t->host),"register the empty-card host");
	check(mmc_mmc_init(&t->host)==EINVAL&&!t->host.card,
	      "a card reporting zero capacity is rejected");
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->fail_opcode=8;
	check(!mmc_add_host(&t->host),"register the EXT_CSD read failure host");
	check(mmc_mmc_init(&t->host)==EIO&&!t->host.card&&t->power_off_seen,
	      "an EXT_CSD read error unwinds power and the card reference");
	(void)mmc_remove_host(&t->host);
}

static void emmc_test_switch(emmc_test*t){
	mmc_card*card;
	emmc_test_setup(t);
	check(!mmc_add_host(&t->host),"register the CMD6 host");
	check((card=mmc_alloc_card(&t->host))!=NULL,"allocate the CMD6 card");
	if(!card){
		(void)mmc_remove_host(&t->host);
		return;
	}
	card->rca=MMC_DEFAULT_RCA;
	t->status_busy_calls=2;
	check(!mmc_switch(card,183,1,1000,true)&&t->status_calls==3,
	      "an R1b switch waits for READY_FOR_DATA after two busy statuses");
	t->status_busy_calls=0,t->switch_error=true;
	check(mmc_switch(card,183,0,1000,true)==EBADMSG,
	      "a switch error in the R1 status fails the switch");
	t->switch_error=false,t->fail_opcode=13;
	check(mmc_switch(card,183,0,1000,true)==EIO,
	      "a CMD13 failure after CMD6 is reported to the caller");
	t->fail_opcode=0;
	check(!mmc_switch(card,183,1,0,false),
	      "a switch without R1b does not poll the card status");
	mmc_free_card(card);
	(void)mmc_remove_host(&t->host);
}


static gendisk *emmc_test_disk(emmc_test*t){
	char name[32];
	for(unsigned i=0;i<MMC_BLOCK_MAX_DISKS_TEST;i++){
		gendisk*disk;
		snprintf(name,sizeof(name),"mmcblk%u",i);
		if((disk=blk_disk_get_by_name(name))){
			if(disk->private==t->host.card->priv){
				blk_disk_probe_stop(disk);
				return disk;
			}
			blk_disk_put(disk);
		}
	}
	return NULL;
}

static void emmc_test_dt_flag(emmc_test*t,const char*name,bool set){
	int node=t->dev.of.node;
	if(set)fdt_setprop(t->tree,node,name,NULL,0);
	else fdt_delprop(t->tree,node,name);
}

static void emmc_test_block(emmc_test*t){
	uint8_t*buffer;
	gendisk*disk;
	bio_vec vec;
	bio request;
	int r;

	emmc_test_setup(t);
	emmc_test_dt_flag(t,"no-sd",true);
	check(!mmc_add_host(&t->host),"register the eMMC block host");
	check(!mmc_attach(&t->host)&&t->host.card,
	      "the unified attach publishes an eMMC without an SD probe");
	disk=t->host.card?emmc_test_disk(t):NULL;
	check(disk!=NULL,"the eMMC disk appears in the block registry");
	if(!disk){
		(void)mmc_detach(&t->host);
		(void)mmc_remove_host(&t->host);
		return;
	}
	check(disk->capacity==0x1000000&&disk->logical_block_size==512&&
	      disk->read_only,
	      "the eMMC disk reports sector capacity and is read-only");
	buffer=malloc(8*512);
	if(!buffer){
		(check(false,"allocate the eMMC block buffer"));
		blk_disk_put(disk);
		(void)mmc_detach(&t->host);
		(void)mmc_remove_host(&t->host);
		return;
	}
	vec=(bio_vec){.data=buffer,.len=8*512};
	request=(bio){.disk=disk,.op=BIO_READ,.sector=100,.bytes=8*512,
		.vecs=&vec,.vec_count=1};
	t->count=t->read_blocks=0,t->stop_seen=false;
	r=submit_bio_wait(&request);
	if(r||request.status||t->read_arg!=100||t->read_blocks!=8){
		unsigned opcode=t->count?t->opcodes[t->count-1U]:0U;
		log_error("eMMC read fixture status=%d bio=%d arg=%u blocks=%u count=%u opcode=%u stop=%u",
			r,request.status,t->read_arg,t->read_blocks,t->count,opcode,t->stop_seen);
	}
	check(!r&&!request.status&&t->read_arg==100&&t->read_blocks==8,
	      "an eMMC read uses sector addressing and multiple blocks");
	check(!r&&t->count>=1&&t->opcodes[t->count-1]==18&&t->stop_seen,
	      "a multi-block eMMC read issues CMD18 with a CMD12 stop");
	bool pattern=true;
	for(unsigned i=0;i<8*512;i++)
		if(buffer[i]!=(uint8_t)(100+i/512)){pattern=false;break;}
	check(pattern,"the eMMC read copies the card payload into the bio");

	memset(buffer,0,512);
	vec=(bio_vec){.data=buffer,.len=512};
	request=(bio){.disk=disk,.op=BIO_READ,.sector=7,.bytes=512,
		.vecs=&vec,.vec_count=1};
	t->count=0,t->stop_seen=false;
	r=submit_bio_wait(&request);
	check(!r&&!request.status&&t->read_blocks==1&&t->count>=1&&
	      t->opcodes[t->count-1]==17&&!t->stop_seen,
	      "a single-sector eMMC read uses CMD17 without CMD12");

	vec=(bio_vec){.data=buffer,.len=2*512};
	request=(bio){.disk=disk,.op=BIO_READ,
		.sector=disk->capacity-1,.bytes=2*512,
		.vecs=&vec,.vec_count=1};
	t->count=0;
	check(submit_bio_wait(&request)==EIO,
	      "a read past the end of the eMMC is failed without I/O");

	t->host.max_req_size=4096;
	vec=(bio_vec){.data=buffer,.len=512};
	request=(bio){.disk=disk,.op=BIO_READ,.sector=0,.bytes=512,
		.vecs=&vec,.vec_count=1};
	t->read_blocks=0;
	check(!submit_bio_wait(&request)&&t->read_blocks==1,
	      "a request-size limit still allows one sector");

	check(mmc_detach(&t->host)==EBUSY&&t->host.card,
	      "detaching an eMMC with a pinned disk reports EBUSY");
	blk_disk_put(disk);
	check(!mmc_detach(&t->host)&&!t->host.card,
	      "detaching after the last disk reference releases the card");
	free(buffer);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	emmc_test_dt_flag(t,"no-sd",true);
	emmc_test_dt_flag(t,"no-mmc",true);
	check(!mmc_add_host(&t->host),"register the disabled-card host");
	check(mmc_attach(&t->host)==ENOTSUP&&!t->host.card,
	      "no-sd and no-mmc together disable card discovery");
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	emmc_test_dt_flag(t,"no-sd",true);
	check(!mmc_add_host(&t->host),"register the zero-limit host");
	t->host.max_blk_count=0;
	check(mmc_attach(&t->host)==EINVAL&&!t->host.card,
	      "a host without block capacity publishes no eMMC disk");
	(void)mmc_remove_host(&t->host);
}

static void emmc_test_speed(void){
	emmc_test*t=zalloc(sizeof(*t));
	if(!t){check(false,"allocate the eMMC speed test");return;}

	emmc_test_setup(t);
	t->host.caps=MMC_CAP_4_BIT_DATA|MMC_CAP_8_BIT_DATA|
		MMC_CAP_MMC_HIGHSPEED|MMC_CAP_MMC_HS200;
	check(!mmc_add_host(&t->host),"register the 8-bit HS host");
	check(!mmc_mmc_init(&t->host),"identify an 8-bit high-speed eMMC");
	check(t->width==8&&t->timing==MMC_TIMING_MMC_HS&&t->clock==52000000,
		"select 8-bit width and 52 MHz high-speed timing");
	check(t->switch_index==185&&t->switch_value==1,
		"the last CMD6 programs HS_TIMING");
	check(!emmc_test_has_opcode(t,21),
		"HS200 is not attempted even when a host capability bit is set");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps=MMC_CAP_4_BIT_DATA|MMC_CAP_MMC_HIGHSPEED;
	check(!mmc_add_host(&t->host),"register the 4-bit HS host");
	check(!mmc_mmc_init(&t->host),"identify a 4-bit high-speed eMMC");
	check(t->width==4&&t->timing==MMC_TIMING_MMC_HS&&t->clock==52000000,
		"a 4-bit host uses 4-bit width and 52 MHz high-speed timing");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps=MMC_CAP_4_BIT_DATA|MMC_CAP_8_BIT_DATA|MMC_CAP_MMC_HIGHSPEED;
	t->bad_wide_readback=true;
	check(!mmc_add_host(&t->host),"register the wide-readback failure host");
	check(!mmc_mmc_init(&t->host),"identify when 8-bit readback is corrupt");
	check(t->width==4&&t->ext_csd[183]==1,
		"readback mismatch falls back from 8-bit to a verified 4-bit bus");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps=MMC_CAP_4_BIT_DATA|MMC_CAP_MMC_HIGHSPEED;
	t->switch_error=true;
	check(!mmc_add_host(&t->host),"register the HS switch failure host");
	check(!mmc_mmc_init(&t->host),"a failed HS switch keeps the card available");
	check(t->timing==MMC_TIMING_LEGACY&&t->clock==26000000,
		"a failed CMD6 returns to legacy timing at 26 MHz");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps=MMC_CAP_4_BIT_DATA|MMC_CAP_8_BIT_DATA|
		MMC_CAP_MMC_HIGHSPEED|MMC_CAP_MMC_DDR52;
	check(!mmc_add_host(&t->host),"register the DDR52 host");
	check(!mmc_mmc_init(&t->host),"identify a DDR52 eMMC");
	check(t->width==8&&t->timing==MMC_TIMING_MMC_DDR52&&
		t->clock==52000000&&t->voltage==MMC_SIGNAL_VOLTAGE_180,
		"DDR52 uses 8-bit DDR, 1.8 V and 52 MHz");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps=MMC_CAP_4_BIT_DATA|MMC_CAP_8_BIT_DATA|
		MMC_CAP_MMC_HIGHSPEED|MMC_CAP_MMC_HS200|MMC_CAP_MMC_DDR52;
	t->host.f_max=200000000;
	t->ext_csd[EMMC_TEST_CARD_TYPE]|=BIT(4);
	check(!mmc_add_host(&t->host),"register the HS200 host");
	check(!mmc_mmc_init(&t->host),"identify an HS200 eMMC");
	check(t->width==8&&t->timing==MMC_TIMING_MMC_HS200&&
		t->clock==200000000&&t->voltage==MMC_SIGNAL_VOLTAGE_180&&
		t->tuning_calls==1&&t->tuning_opcode==21,
		"HS200 uses 8-bit width, 1.8 V, 200 MHz and one CMD21 tuning pass");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps=MMC_CAP_4_BIT_DATA|MMC_CAP_8_BIT_DATA|
		MMC_CAP_MMC_HIGHSPEED|MMC_CAP_MMC_HS200|MMC_CAP_MMC_DDR52;
	t->host.f_max=200000000;
	t->ext_csd[EMMC_TEST_CARD_TYPE]|=BIT(4);
	t->tuning_fail=true;
	check(!mmc_add_host(&t->host),"register the failing HS200 host");
	check(!mmc_mmc_init(&t->host),"tuning failure keeps the card available");
	check(t->timing==MMC_TIMING_LEGACY&&t->clock==26000000&&
		t->tuning_opcode==21,
		"failed HS200 tuning returns to legacy timing at 26 MHz");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps=MMC_CAP_4_BIT_DATA|MMC_CAP_8_BIT_DATA|
		MMC_CAP_MMC_HIGHSPEED|MMC_CAP_MMC_HS200|MMC_CAP_MMC_HS400;
	t->host.f_max=200000000;
	t->ext_csd[EMMC_TEST_CARD_TYPE]|=BIT(4)|BIT(6);
	check(!mmc_add_host(&t->host),"register the HS400 host");
	check(!mmc_mmc_init(&t->host),"identify an HS400 eMMC");
	check(t->width==8&&t->timing==MMC_TIMING_MMC_HS400&&
		t->clock==200000000&&t->voltage==MMC_SIGNAL_VOLTAGE_180&&
		t->tuning_calls==1&&t->hs400_prepares==1&&
		t->hs400_completes==1&&!t->strobe&&
		t->ext_csd[183]==6&&t->ext_csd[185]==3,
		"HS400 follows HS200 with DDR width, HS400 timing and no strobe");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps=MMC_CAP_4_BIT_DATA|MMC_CAP_8_BIT_DATA|
		MMC_CAP_MMC_HIGHSPEED|MMC_CAP_MMC_HS200|MMC_CAP_MMC_HS400ES;
	t->host.f_max=200000000;
	t->ext_csd[EMMC_TEST_CARD_TYPE]|=BIT(4)|BIT(6);
	t->ext_csd[184]=1;
	check(!mmc_add_host(&t->host),"register the HS400ES host");
	check(!mmc_mmc_init(&t->host),"identify an HS400ES eMMC");
	check(t->width==8&&t->timing==MMC_TIMING_MMC_HS400&&
		t->clock==200000000&&t->strobe&&t->strobe_calls==1&&
		t->tuning_calls==1&&t->hs400_completes==1&&
		t->ext_csd[183]==0x86&&t->ext_csd[185]==3,
		"HS400ES enables the strobe bit after the HS200 handshake");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps=MMC_CAP_4_BIT_DATA|MMC_CAP_8_BIT_DATA|
		MMC_CAP_MMC_HIGHSPEED|MMC_CAP_MMC_HS200|MMC_CAP_MMC_HS400;
	t->host.f_max=200000000;
	t->ext_csd[EMMC_TEST_CARD_TYPE]|=BIT(4)|BIT(6);
	t->fail_hs400=true;
	check(!mmc_add_host(&t->host),"register the failing HS400 host");
	check(!mmc_mmc_init(&t->host),"HS400 failure keeps the card available");
	check(t->width==8&&t->timing==MMC_TIMING_MMC_HS200&&
		t->clock==200000000&&t->tuning_calls==2&&
		t->ext_csd[183]==2&&t->ext_csd[185]==2,
		"a failed HS400 switch recovers to a re-tuned HS200 mode");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps=MMC_CAP_4_BIT_DATA|MMC_CAP_8_BIT_DATA|
		MMC_CAP_MMC_HIGHSPEED|MMC_CAP_MMC_HS200|MMC_CAP_MMC_HS400;
	t->host.f_max=200000000;
	t->ext_csd[EMMC_TEST_CARD_TYPE]|=BIT(4)|BIT(6);
	t->fail_hs400=true;
	t->tuning_fail_at=2;
	check(!mmc_add_host(&t->host),"register the HS200 recovery failure host");
	check(!mmc_mmc_init(&t->host),"failed HS200 recovery keeps the card");
	check(t->timing==MMC_TIMING_LEGACY&&t->clock==26000000&&
		t->ext_csd[185]==0,
		"failed HS400 recovery falls back to legacy timing at 26 MHz");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps=MMC_CAP_4_BIT_DATA|MMC_CAP_MMC_HS200|MMC_CAP_MMC_HS400;
	t->host.f_max=200000000;
	t->ext_csd[EMMC_TEST_CARD_TYPE]|=BIT(4)|BIT(6);
	check(!mmc_add_host(&t->host),"register the 4-bit HS400-capable host");
	check(!mmc_mmc_init(&t->host),"identify a 4-bit HS200 eMMC");
	check(t->width==4&&t->timing==MMC_TIMING_MMC_HS200&&
		t->clock==200000000&&t->hs400_prepares==0,
		"HS400 is rejected unless the bus is eight bits wide");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);
	free(t);
}

static void emmc_test_cmdq(emmc_test*t){
	emmc_test_setup(t);
	t->ext_csd[EMMC_TEST_EXT_CSD_REV]=8;
	t->ext_csd[307]=7;
	t->ext_csd[308]=BIT(0);
	check(!mmc_add_host(&t->host),"register a host without CQE support");
	check(!mmc_mmc_init(&t->host),"identify a CMDQ card without a host path");
	check(t->host.card&&t->host.card->cmdq_support&&
	      !t->host.card->cmdq_enabled&&t->ext_csd[15]==0,
	      "a card with CMDQ support stays in legacy mode without a host");
	check(!emmc_test_has_index(t,15),
	      "no CMDQ mode switch is issued without host support");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps|=MMC_CAP_MMC_CMDQ;
	t->ext_csd[EMMC_TEST_EXT_CSD_REV]=8;
	t->ext_csd[307]=7;
	t->ext_csd[308]=0;
	check(!mmc_add_host(&t->host),"register a CQE host for a legacy card");
	check(!mmc_mmc_init(&t->host)&&t->host.card&&
	      !t->host.card->cmdq_support&&!t->host.card->cmdq_enabled,
	      "a card without CMDQ support stays legacy");
	check(!emmc_test_has_index(t,15),
	      "the host never probes CMDQ on an unsupported card");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps|=MMC_CAP_MMC_CMDQ;
	t->ext_csd[EMMC_TEST_EXT_CSD_REV]=8;
	t->ext_csd[307]=7;
	t->ext_csd[308]=BIT(0);
	t->cmdq_host_fail=true;
	check(!mmc_add_host(&t->host),"register a failing CQE host");
	check(!mmc_mmc_init(&t->host)&&t->host.card&&
	      !t->host.card->cmdq_enabled&&!t->host.card->cmdq_support&&
	      t->ext_csd[15]==0,
	      "a host enable failure reverts the card to legacy mode");
	check(t->cmdq_host_calls==1,"the host enable hook is attempted once");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);

	emmc_test_setup(t);
	t->host.caps|=MMC_CAP_MMC_CMDQ;
	t->ext_csd[EMMC_TEST_EXT_CSD_REV]=8;
	t->ext_csd[307]=7;
	t->ext_csd[308]=BIT(0);
	check(!mmc_add_host(&t->host),"register an enabled CQE host");
	check(!mmc_mmc_init(&t->host)&&t->host.card&&
	      t->host.card->cmdq_enabled&&t->host.card->cmdq_support&&
	      t->ext_csd[15]==1,
	      "a capable card enters command queue mode");
	check(t->cmdq_host_calls==1,"the host is enabled after the card switch");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);
}

static int emmc_test_keyslot_program(blk_crypto_profile*p,
				    const blk_crypto_key*k,unsigned slot){
	(void)p;(void)k;(void)slot;
	return 0;
}

static int emmc_test_keyslot_evict(blk_crypto_profile*p,
				  const blk_crypto_key*k,unsigned slot){
	(void)p;(void)k;(void)slot;
	return 0;
}

static void emmc_test_crypto(emmc_test*t){
	uint8_t key_bytes[BLK_CRYPTO_MAX_RAW_KEY_SIZE];
	uint8_t*buffer;
	blk_crypto_key key;
	blk_crypto_keyslot*slot;
	mmc_crypto_ctx crypto;
	mmc_host_ops plain_ops;
	int r;

	memzero(key_bytes,sizeof(key_bytes));
	key_bytes[0]=0x5a;
	if(!(buffer=malloc(32*512))){
		check(false,"allocate the crypto test buffer");
		return;
	}
	emmc_test_setup(t);
	emmc_test_dt_flag(t,"no-sd",true);
	check(!blk_crypto_init_key(&key,key_bytes,sizeof(key_bytes),
				   BLK_CRYPTO_KEY_TYPE_RAW,
				   BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096),
	      "initialise an AES-256-XTS data-unit key");
	check(!mmc_add_host(&t->host),"register the crypto card host");
	check(!mmc_mmc_init(&t->host)&&t->host.card,
	      "identify the card used for crypto requests");

	crypto=(mmc_crypto_ctx){
		.key=&key,.data_unit_size=4096,.dun_bytes=8,
		.dun={5U,0U},.valid=true,
	};
	t->count=t->crypto_prepares=t->crypto_finishes=0;
	r=mmc_read_blocks_crypto(t->host.card,0,8,buffer,&crypto);
	check(!r&&t->crypto_prepares==1&&t->crypto_finishes==1&&
	      t->crypto_failures==0&&t->crypto_dun[0]==5U,
	      "an encrypted read programs the keyslot and DUN once");
	check(crypto.dun[0]==5U,
	      "the caller keeps its own DUN after a successful split");

	crypto.dun[0]=9U;
	t->fail_opcode=18;
	t->count=t->crypto_prepares=t->crypto_finishes=0;
	t->crypto_failures=0;
	r=mmc_read_blocks_crypto(t->host.card,0,8,buffer,&crypto);
	check(r==EIO&&t->crypto_finishes==1&&t->crypto_failures==1&&
	      crypto.dun[0]==9U,
	      "a failed encrypted read is finished as unsuccessful");
	t->fail_opcode=0;

	t->crypto_fail=true;
	t->count=t->crypto_prepares=t->crypto_finishes=0;
	t->crypto_failures=0;
	r=mmc_read_blocks_crypto(t->host.card,0,8,buffer,&crypto);
	check(r==EIO&&t->crypto_prepares==1&&t->crypto_finishes==1&&
		t->crypto_failures==1&&t->count==0,
		"a keyslot program failure cleans up without a card command");
	t->crypto_fail=false;

	t->count=t->crypto_prepares=t->crypto_finishes=0;
	t->crypto_failures=0;
	mmc_test_set_alloc_failure(&t->host,true);
	r=mmc_read_blocks_crypto(t->host.card,0,8,buffer,&crypto);
	check(r==ENOMEM&&t->crypto_prepares==0&&t->crypto_finishes==1&&
		t->crypto_failures==1&&t->count==0&&!t->crypto_programmed&&
		crypto.dun[0]==9U,
		"clean up crypto configuration when deferred request allocation fails");
	mmc_test_set_alloc_failure(&t->host,false);
	t->count=t->crypto_prepares=t->crypto_finishes=0;
	t->crypto_failures=0;
	r=mmc_read_blocks(t->host.card,0,1,buffer);
	check(!r&&!t->crypto_programmed&&t->crypto_prepares==0&&
		t->crypto_failures==0,
		"a plaintext command after allocation failure sees no programmed crypto");

	plain_ops=emmc_test_ops;
	plain_ops.crypto_prepare=NULL;
	plain_ops.crypto_finish=NULL;
	plain_ops.crypto_profile=NULL;
	t->host.ops=&plain_ops;
	t->count=0;
	r=mmc_read_blocks_crypto(t->host.card,0,8,buffer,&crypto);
	check(r==ENOTSUP&&t->count==0,
	      "an encrypted request without a crypto consumer is refused");

	/* Without cancellation the core copies the request and cannot keep the key. */
	plain_ops=emmc_test_ops;
	plain_ops.cancel_request=NULL;
	t->count=t->crypto_prepares=t->crypto_finishes=0;
	r=mmc_read_blocks_crypto(t->host.card,0,8,buffer,&crypto);
	check(r==ENOTSUP&&t->count==0&&t->crypto_finishes==t->crypto_prepares,
	      "a host that cannot cancel refuses encrypted I/O without a request");
	t->host.ops=&emmc_test_ops;

	mmc_crypto_ctx_advance(&crypto,8192);
	check(crypto.dun[0]==11U,"the split advances the DUN by two units");
	mmc_crypto_ctx_advance(&crypto,1000);
	check(crypto.dun[0]==11U,
	      "a partial data unit never advances the DUN");

	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);
	emmc_test_setup(t);
	emmc_test_dt_flag(t,"no-sd",true);
	check(!blk_crypto_profile_init(&t->crypto,2),
	      "reinitialise the block crypto profile");
	t->crypto.ll_ops.keyslot_program=emmc_test_keyslot_program;
	t->crypto.ll_ops.keyslot_evict=emmc_test_keyslot_evict;
	t->crypto.max_dun_bytes_supported=8;
	t->crypto.key_types_supported=BLK_CRYPTO_KEY_TYPE_RAW;
	t->crypto.modes_supported[BLK_ENCRYPTION_MODE_AES_256_XTS]=4096;
	check(!mmc_add_host(&t->host),"register the crypto block host");
	check(!mmc_attach(&t->host)&&t->host.card,
	      "publish the crypto card as a block device");
	gendisk*disk=emmc_test_disk(t);
	check(disk!=NULL,"the crypto disk appears in the block registry");
	if(disk){
		bio_vec vec={.data=buffer,.len=32*512};
		bio request={.disk=disk,.op=BIO_READ,.sector=0,.bytes=32*512,
			.vecs=&vec,.vec_count=1};
		uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE]={0};
		t->host.max_req_size=4096;
		t->crypto_prepares=t->crypto_finishes=0;
		check(!bio_crypt_set_ctx(&request,&key,dun),
		      "attach an encryption context to the BIO");
		check(!(r=blk_crypto_get_keyslot(&t->crypto,&key,&slot)),
		      "acquire the keyslot for the submitted BIO");
		if(!r){
			request.crypt_keyslot=slot;
			check(!submit_bio_wait(&request)&&!request.status,
			      "an encrypted BIO is read through the split path");
			if(t->crypto_prepares!=4||t->crypto_finishes!=4||
			   t->crypto_dun[0]!=0U||t->crypto_dun[1]!=1U||
			   t->crypto_dun[2]!=2U||t->crypto_dun[3]!=3U)
				log_error("crypto split prepares=%u finishes=%u dun=%llu,%llu,%llu,%llu",
					t->crypto_prepares,t->crypto_finishes,
					(unsigned long long)t->crypto_dun[0],
					(unsigned long long)t->crypto_dun[1],
					(unsigned long long)t->crypto_dun[2],
					(unsigned long long)t->crypto_dun[3]);
			check(t->crypto_prepares==4&&t->crypto_finishes==4&&
			      t->crypto_dun[0]==0U&&t->crypto_dun[1]==1U&&
			      t->crypto_dun[2]==2U&&t->crypto_dun[3]==3U,
			      "a 16 KiB BIO splits into one request per data unit");
			blk_crypto_put_keyslot(slot);
		}
		bio_crypt_free_ctx(&request);
		t->host.max_req_size=0;
		blk_disk_put(disk);
	}
	r=mmc_detach(&t->host);
	if(r&&t->host.card){
		gendisk*left=emmc_test_disk(t);
		if(left){
			spinlock_lock(&left->lifetime_lock);
			unsigned openers=left->openers,in_flight=left->in_flight;
			spinlock_unlock(&left->lifetime_lock);
			log_error("crypto disk detach failed=%d openers=%u in_flight=%u",
				r,openers,in_flight);
			blk_disk_put(left);
		}
	}
	check(!r&&!t->host.card,"detach the crypto card block device");
	(void)mmc_remove_host(&t->host);
	check(!blk_crypto_profile_destroy(&t->crypto),
	      "the crypto profile has no keyslot references left");
	free(buffer);
}

static void emmc_test_erase(void){
	emmc_test*t=zalloc(sizeof(*t));
	if(!t){
		check(false,"allocate the eMMC erase fixture");
		return;
	}
	emmc_test_setup(t);
	t->ext_csd[EMMC_TEST_EXT_CSD_REV]=6;
	t->ext_csd[224]=1;
	t->ext_csd[231]=0x11;
	emmc_test_identify(t);
	t->count=0;
	check(!mmc_erase_blocks(t->host.card,0,1024,false)&&
	      t->erase_start==0U&&t->erase_end==1023U&&t->erase_arg==3U&&
	      emmc_test_sequence(t,(const uint8_t[]){35,36,38},3),
	      "erase aligned eMMC groups with CMD35, CMD36 and discard CMD38");
	check(!mmc_erase_blocks(t->host.card,1024,1024,true)&&t->erase_arg==0x80000000U,
	      "issue a secure erase when the EXT_CSD advertises it");
	check(mmc_erase_blocks(t->host.card,1,1024,false)==EINVAL,
	      "reject an eMMC erase outside an erase-group boundary");
	t->host.card->discard_support=false;
	check(mmc_erase_blocks(t->host.card,0,1024,false)==ENOTSUP,
	      "report discard when the card does not advertise it");
	t->host.card->discard_support=true;
	t->host.card->read_only=true;
	check(mmc_erase_blocks(t->host.card,0,1024,false)==EROFS,
	      "refuse eMMC erase on a read-only card");
	mmc_free_card(t->host.card);
	(void)mmc_remove_host(&t->host);
	free(t);
}

static int mmc_emmc_selftest(void){
	emmc_test*test=zalloc(sizeof(*test));
	if(!test)return ENOMEM;
	passed=failed=0;
	emmc_test_setup(test);
	emmc_test_identify(test);
	check(test->host.card&&test->host.card->capacity==0x1000000&&
	      !test->host.card->byte_addressed,
	      "EXT_CSD SEC_COUNT is read little-endian into sector capacity");
	mmc_free_card(test->host.card);
	(void)mmc_remove_host(&test->host);
	emmc_test_legacy(test);
	emmc_test_cond_timeout(test);
	emmc_test_empty_slot(test);
	emmc_test_ext_csd_errors(test);
	emmc_test_switch(test);
	emmc_test_block(test);
	emmc_test_speed();
	emmc_test_cmdq(test);
	emmc_test_crypto(test);
	emmc_test_erase();
	log_info("=== eMMC self test done: %zu passed, %zu failed ===",passed,failed);
	free(test);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mmc_emmc,"mmc-emmc","eMMC commands and identification",
			 mmc_emmc_selftest,SELFTEST_EXPLICIT);
