/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "block-txn-close-test"
#include<defines.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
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
	task*writer_task=NULL,*close_task=NULL;
	transaction_close_writer writer={0};
	transaction_close_file closer={0};
	unsigned passed=0,failed=0;
	int writer_code=0,close_code=0;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	check(!ramdisk_create("txn-close",makedev(241,220),16U*BLOCK_SECTOR_SIZE,&disk),
		"create the transaction close disk");
	if(!disk)goto done;
	check(!file_open(NULL,&handle,"/dev/txn-close",FILE_RW),
		"open a block file for transaction close");
	if(!handle)goto done;
	check(!blk_transaction_begin(disk,handle,2U,2U),
		"start a transaction owned by the block file");
	writer.disk=disk,writer.owner=handle;
	completion_init(&writer.entered,"txn-close-writer-entered");
	completion_init(&writer.release,"txn-close-writer-release");
	writer_task=task_create_kernel_ex("txn-close-writer",
		transaction_close_writer_task,&writer,TASK_PRIORITY_DEFAULT,false);
	check(writer_task&&!task_start(writer_task),
		"start a nested transaction writer");
	check(writer_task&&!selftest_wait_completion(&writer.entered)&&!writer.result,
		"nested transaction writer is counted");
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
	complete_all(&writer.release);
	check(writer_task&&!task_join(writer_task,&writer_code)&&!writer_code&&!writer.result,
		"nested writer completes cleanly");
	check(close_task&&!task_join(close_task,&close_code)&&!close_code,
		"close completes after the nested writer");
	check(closer.done.done,"close completion was published");
	check(!disk->transaction_owner&&!disk->transaction_raw_writers&&
		!disk->raw_owner&&!disk->claim_holder&&!disk->raw_io_lock.held,
		"close drains and clears the transaction ownership");
done:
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
