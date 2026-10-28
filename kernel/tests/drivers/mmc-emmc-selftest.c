/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mmc-emmc-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>
#include<kernel/storage/mmc.h>

#define EMMC_TEST_OPCODES 32U
#define EMMC_TEST_EXT_CSD_REV 192U
#define EMMC_TEST_SEC_CNT 212U
#define EMMC_TEST_CARD_TYPE 196U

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
	bool powered,power_off_seen;
	int fail_opcode;
	bool cond_timeout,switch_error;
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
	if(t->fail_opcode&&cmd->opcode==t->fail_opcode){
		cmd->error=EIO;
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
		if(!request->data||request->data->blksz!=MMC_EXT_CSD_SIZE||
		   request->data->blocks!=1||!(request->data->flags&MMC_DATA_READ))
			request->data->error=EINVAL;
		else memcpy(request->data->buf,t->ext_csd,MMC_EXT_CSD_SIZE);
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

static const mmc_host_ops emmc_test_ops={
	.request=emmc_test_request,.set_ios=emmc_test_ios,
};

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
	emmc_test_ext_csd_errors(test);
	emmc_test_switch(test);
	log_info("=== eMMC self test done: %zu passed, %zu failed ===",passed,failed);
	free(test);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mmc_emmc,"mmc-emmc","eMMC commands and identification",
			 mmc_emmc_selftest,SELFTEST_DEFAULT);
