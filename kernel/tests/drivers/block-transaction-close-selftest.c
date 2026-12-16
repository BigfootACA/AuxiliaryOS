/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "block-txn-close-test"
#include<defines.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include"../../drivers/storage/block/block-partition-private.h"
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>

typedef struct transaction_close_writer{
	gendisk*disk;
	void*owner;
	completion entered,release;
	int result;
}transaction_close_writer;

typedef struct transaction_close_file{
	file*handle;
	completion entered,done;
}transaction_close_file;

#ifdef LEGACY_RAW_API
static int raw_begin(gendisk*disk,void*token,void*owner){
	return blk_raw_write_begin_owner(disk,token,owner);
}

static void raw_end(gendisk*disk,void*token,void*owner){
	blk_raw_write_end_owner(disk,token,owner);
}
#else
static int raw_begin(gendisk*disk,void*token,void*owner,bool*took_lock){
	return blk_raw_write_begin_owner(disk,token,owner,took_lock);
}

static void raw_end(gendisk*disk,void*token,void*owner,bool took_lock){
	blk_raw_write_end_owner(disk,token,owner,took_lock);
}
#endif

static int transaction_close_writer_task(void*argument){
	transaction_close_writer*test=argument;
#ifdef LEGACY_RAW_API
	test->result=raw_begin(test->disk,test->owner,test->owner);
	complete(&test->entered);
	if(!test->result){
		while(wait_for_completion(&test->release))task_yield();
		raw_end(test->disk,test->owner,test->owner);
	}
#else
	bool took_lock=false;
	test->result=raw_begin(test->disk,test->owner,test->owner,&took_lock);
	complete(&test->entered);
	if(!test->result){
		while(wait_for_completion(&test->release))task_yield();
		raw_end(test->disk,test->owner,test->owner,took_lock);
	}
#endif
	return test->result;
}

static int transaction_close_file_task(void*argument){
	transaction_close_file*test=argument;
	complete(&test->entered);
	file_unref(test->handle);
	complete(&test->done);
	return 0;
}

static int block_transaction_close_selftest(void){
	gendisk*disk=NULL;
	file*handle=NULL;
	task*writer_tasks[2]={NULL,NULL},*close_task=NULL;
	transaction_close_writer writers[2]={{0},{0}};
	transaction_close_file closer={0};
	bool previous_allowed=blk_raw_write_while_mounted_allowed();
	bool writer_started[2]={false,false};
	uint8_t block[BLOCK_SECTOR_SIZE]={0};
	unsigned passed=0,failed=0;
	int writer_codes[2]={0,0},close_code=0;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	check(!ramdisk_create("txn-close",makedev(241,220),16U*BLOCK_SECTOR_SIZE,&disk),
		"create the transaction close disk");
	if(!disk)goto done;
	check(!file_open(NULL,&handle,"/dev/txn-close",FILE_RW),
		"open a block file for transaction close");
	if(!handle)goto done;
	check(!blk_transaction_begin(disk,handle,2U,2U),
		"start a transaction owned by the block file");
	blk_raw_write_set_while_mounted_allowed(true);
	for(unsigned i=0;i<2U;i++){
		writers[i].disk=disk,writers[i].owner=handle;
		completion_init(&writers[i].entered,"txn-close-writer-entered");
		completion_init(&writers[i].release,"txn-close-writer-release");
		writer_tasks[i]=task_create_kernel_ex("txn-close-writer",
			transaction_close_writer_task,&writers[i],TASK_PRIORITY_DEFAULT,false);
		if(writer_tasks[i]&&!task_start(writer_tasks[i]))writer_started[i]=true;
		check(writer_started[i],"start a nested transaction writer");
		if(writer_started[i])check(!selftest_wait_completion(&writers[i].entered)&&
			!writers[i].result,"nested transaction writer is counted");
	}
	check(writer_started[0]&&writer_started[1]&&
		disk->transaction_raw_writers==2U&&disk->raw_owner==handle&&
		!blk_raw_write_is_unprotected(disk,handle),
		"two nested writers retain the protected transaction owner");
	check(file_pwrite(handle,0,block,sizeof(block))==EBUSY,
		"mounted-write opt-in keeps the transaction range check");
	closer.handle=handle;
	completion_init(&closer.entered,"txn-close-file-entered");
	completion_init(&closer.done,"txn-close-file-done");
	close_task=task_create_kernel_ex("txn-close-file",
		transaction_close_file_task,&closer,TASK_PRIORITY_DEFAULT,false);
	check(close_task&&!task_start(close_task),
		"start close from another task");
	if(close_task){
		handle=NULL;
		check(!selftest_wait_completion(&closer.entered),
			"close task reaches the block file");
		check(wait_for_completion_timeout(&closer.done,20)==ETIMEDOUT,
			"close waits for the counted nested writer");
	}
	complete_all(&writers[0].release);
	check(writer_started[0]&&!task_join(writer_tasks[0],&writer_codes[0])&&
		!writer_codes[0]&&!writers[0].result&&disk->transaction_raw_writers==1U&&
		disk->raw_owner!=NULL,
		"the first nested writer leaves the second owner intact");
	complete_all(&writers[1].release);
	check(writer_started[1]&&!task_join(writer_tasks[1],&writer_codes[1])&&
		!writer_codes[1]&&!writers[1].result,
		"the second nested writer completes cleanly");
	check(close_task&&!task_join(close_task,&close_code)&&!close_code,
		"close completes after the nested writer");
	check(closer.done.done,"close completion was published");
	check(!disk->transaction_owner&&!disk->transaction_raw_writers&&
		!disk->raw_owner&&!disk->claim_holder&&!disk->raw_io_lock.held,
		"close drains and clears the transaction ownership");
	{
		file*partial_handle=NULL;
		gendisk*partition=NULL;
		unsigned char holder=0;
		bool took_lock=false;
		bool previous_allowed=blk_raw_write_while_mounted_allowed();
		blk_raw_write_set_while_mounted_allowed(false);
		check(!file_open(NULL,&partial_handle,"/dev/txn-close",FILE_RW),
			"open a block file for the partial-claim transaction");
		if(partial_handle){
			check(!blk_partition_add(disk,0U,0U,4U,"txn-close-part",NULL),
				"publish a partition for the partial claim");
			partition=disk->partitions[0];
			check(partition!=NULL,"the partial-claim partition exists");
			if(!partition)goto done_partial;
			check(!blk_claim_range(partition,&holder,0U,4U),
				"claim a partial partition range before the transaction");
			{
				file*reopen=NULL;
				int opened=file_open(NULL,&reopen,"/dev/txn-close",FILE_RW);
				check(opened==EBUSY,
					"a partial partition claim blocks opening another write handle");
				if(reopen)file_unref(reopen);
			}
			check(blk_raw_write_begin_owner(
				disk,partial_handle,partial_handle,&took_lock
			)==EBUSY&&!took_lock,
				"a partial partition claim keeps ordinary raw writes out");
			check(!blk_transaction_begin(disk,partial_handle,8U,2U),
				"start a transaction beside the partial partition claim");
			check(!blk_raw_write_begin_owner(
				disk,partial_handle,partial_handle,&took_lock
			)&&!took_lock,
				"a nested transaction write succeeds beside a partial partition claim");
			if(!took_lock)
				blk_raw_write_end_owner(
					disk,partial_handle,partial_handle,took_lock
				);
			check(!blk_transaction_end(disk,partial_handle),
				"end the transaction beside the partial partition claim");
			blk_release_range(partition,&holder,0U,4U);
done_partial:
			file_unref(partial_handle);
		}
		blk_raw_write_set_while_mounted_allowed(previous_allowed);
	}
done:
	blk_raw_write_set_while_mounted_allowed(previous_allowed);
	if(handle)file_unref(handle);
	if(disk)del_disk(disk);
	log_info("=== block transaction close self test: %u passed, %u failed ===",
		passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(block_txn_close,"block-txn-close",
	"Block transaction close self test",block_transaction_close_selftest,
	SELFTEST_DEFAULT);
