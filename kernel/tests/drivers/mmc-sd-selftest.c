/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mmc-sd-selftest"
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
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>
#include<kernel/storage/mmc.h>
#include<kernel/storage/block.h>

typedef struct sd_test{
	mmc_host host;
	device dev;
	bool high_capacity,present;
	uint32_t last_arg;
	unsigned width,block_length,reads,largest;
	unsigned fail_opcode;
}sd_test;

static size_t passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

static int sd_test_request(mmc_host*host,mmc_request*request){
	sd_test*test=container_of(host,sd_test,host);
	mmc_command*command=request->cmd;
	memzero(command->resp,sizeof(command->resp));
	if(test->fail_opcode&&command->opcode==test->fail_opcode){
		command->error=ETIMEDOUT;
		request->done(request);
		return 0;
	}
	switch(command->opcode){
	case 55:command->resp[0]=BIT(5);break;
	case 8:command->resp[0]=0x1aa;break;
	case 41:command->resp[0]=0x80ff8000U|(test->high_capacity?BIT(30):0);break;
	case 3:command->resp[0]=0x12340000;break;
	case 9:
		if(test->high_capacity)command->resp[0]=BIT(30),command->resp[2]=7U<<16;
		else command->resp[1]=(9U<<16)|63U,command->resp[2]=3U<<30;
		break;
	case 16:test->block_length=command->arg;break;
	case 17:case 18:
		test->last_arg=command->arg;
		if(request->data){
			mmc_data*data=request->data;
			test->reads++,test->largest=MAX(test->largest,data->blocks);
			if(host->max_req_size&&data->blocks*data->blksz>host->max_req_size)return E2BIG;
			for(unsigned i=0;i<data->blocks;i++)
				memset((uint8_t*)data->buf+i*512,(test->high_capacity?command->arg:command->arg/512)+i,512);
		}
		break;
	}
	request->done(request);
	return 0;
}

static int sd_test_ios(mmc_host*host,unsigned clock,unsigned width,bool power){
	sd_test*test=container_of(host,sd_test,host);
	(void)clock,(void)power;
	test->width=width;
	return 0;
}

static int sd_test_cd(mmc_host*host){
	return container_of(host,sd_test,host)->present;
}

static const mmc_host_ops sd_test_ops={
	.request=sd_test_request,.set_ios=sd_test_ios,.get_cd=sd_test_cd,
};

static void sd_test_chunks(sd_test*test,unsigned limit,unsigned expected){
	uint8_t*buffer=malloc(20*512);
	gendisk*disk=NULL;
	char name[32];
	if(!buffer){check(false,"allocate split SD read buffer");return;}
	for(unsigned i=0;i<256;i++){
		snprintf(name,sizeof(name),"mmcblk%u",i);
		disk=blk_disk_get_by_name(name);
		if(disk&&disk->private==test->host.card->priv)break;
		if(disk)blk_disk_put(disk),disk=NULL;
	}
	check(disk!=NULL,"find the test card's published disk");
	if(disk){
		bio_vec vecs[]={{buffer,700},{buffer+700,3900},{buffer+4600,5640}};
		bio request={.disk=disk,.op=BIO_READ,.sector=20,.bytes=20*512,.vecs=vecs,.vec_count=3};
		test->host.max_req_size=limit,test->reads=test->largest=0;
		memset(buffer,0xff,20*512);
		int r=submit_bio(&request);
		check(!r&&!request.status&&test->reads==expected&&test->largest<=(limit?limit/512:64),
			"split reads at the host request-size limit");
		bool correct=true;
		for(unsigned i=0;i<20*512;i++)if(buffer[i]!=(uint8_t)(20+i/512)){correct=false;break;}
		check(correct,"copy multiple SD chunks across unaligned bio vectors");
		blk_disk_put(disk);
	}
	free(buffer);
}

static int mmc_sd_selftest(void){
	sd_test test={.host={.name="mmc-sd-selftest",.ops=&sd_test_ops,
		.f_min=400000,.f_max=50000000,.max_req_size=32768,
		.max_blk_size=512,.max_blk_count=64,.bus_width=4}};
	uint8_t buffer[512];
	char blob[256];
	fdt tree=blob;
	int r;
	passed=failed=0;
	strlcpy(test.dev.id,"mmc-sd-selftest",sizeof(test.dev.id));
	if(fdt_create_empty_tree(blob,sizeof(blob))){check(false,"create native SD firmware bindings");goto done;}
	test.dev.of=(of_node){.fdt=&tree,.node=0};
	test.host.dev=&test.dev;
	check(!(r=mmc_add_host(&test.host)),"register a native SD host");
	if(r)goto done;
	check(mmc_sd_attach(&test.host)==ENOMEDIUM&&!test.host.card,
		"an empty removable slot does not publish storage");
	test.present=true,test.high_capacity=true;
	test.host.max_req_size=511;
	check(mmc_sd_attach(&test.host)==EINVAL&&!test.host.card,"reject a request-size limit smaller than one sector");
	test.host.max_req_size=4096,test.host.max_blk_count=0;
	check(mmc_sd_attach(&test.host)==EINVAL&&!test.host.card,"reject a zero block-count limit");
	test.host.max_blk_count=64;
	test.fail_opcode=55;
	check(mmc_sd_attach(&test.host)==ETIMEDOUT&&test.host.registered&&!test.host.card,
		"an unresponsive card leaves the registered host available for another scan");
	test.fail_opcode=0;
	check(!(r=mmc_sd_attach(&test.host)),"discover SDHC storage through the MMC host API");
	if(!r){
		check(test.host.card->capacity==8192&&!test.host.card->byte_addressed&&test.width==4,
			"decode SDHC capacity and select the supported bus width");
		check(!mmc_read_blocks(test.host.card,2,1,buffer)&&test.last_arg==2,
			"SDHC reads use block addresses");
		check(mmc_write_blocks(test.host.card,2,1,buffer)==EROFS,
			"native SD firmware storage rejects writes");
		sd_test_chunks(&test,4096,3);
		sd_test_chunks(&test,0,1);
		check(!mmc_sd_detach(&test.host)&&!test.host.card,"remove native SD storage");
	}
	test.high_capacity=false;
	check(!(r=mmc_sd_attach(&test.host)),"discover a card using the original CSD layout");
	if(!r){
		check(test.host.card->capacity==1024&&test.host.card->byte_addressed&&test.block_length==512,
			"decode SDSC geometry and set its block length");
		check(!mmc_read_blocks(test.host.card,2,1,buffer)&&test.last_arg==1024,
			"SDSC reads convert sectors to byte addresses");
		check(!mmc_sd_detach(&test.host),"remove SDSC storage");
	}
	check(!mmc_remove_host(&test.host),"release the native SD host");
done:
	log_info("=== mmc SD self test done: %zu passed, %zu failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mmc_sd,"mmc-sd","native SD storage",mmc_sd_selftest,SELFTEST_DEFAULT);
