// SPDX-License-Identifier: LGPL-3.0-or-later

#include<kernel/storage/block-registry.h>
#include<kernel/core/kernel.h>
#include<kernel/core/dyndbg.h>
#include<stdio.h>

static gendisk root,part;
static unsigned enter_root,enter_part,exit_root,exit_part,fail_mode;
static unsigned claims,releases,nested_begins;
static void*hook_owner;
static bool in_hook;
static int failed;
enum{
	HOOK_NONE,
	HOOK_END_ON_PART,
	HOOK_NESTED_ON_ROOT_FAIL,
};
static int hook=HOOK_NONE;

static int raw_begin(gendisk*disk,void*token,void*owner,bool*took_lock);
static void raw_end(gendisk*disk,void*token,void*owner,bool took_lock);
static int txn_end(gendisk*disk,void*owner);
static int txn_end_wait(gendisk*disk,void*owner);

int log_trace_errno(int err,const char*file,int line,const char*func){
	(void)file;
	(void)line;
	(void)func;
	return err;
}

void might_sleep(void){}

bool dyndbg_site_enabled(dyndbg_site*site){
	(void)site;
	return false;
}

void dyndbg_log_printf(dyndbg_site*site,const char*format,...){
	(void)site;
	(void)format;
}

void spinlock_lock(spinlock*s){
	if(s->val)__builtin_trap();
	s->val=1;
}

void spinlock_init(spinlock*s){
	s->val=0;
}

void spinlock_unlock(spinlock*s){
	if(!s->val)__builtin_trap();
	s->val=0;
}

uintn_t spinlock_lock_irqsave(spinlock*s){
	spinlock_lock(s);
	return 0;
}

void spinlock_unlock_irqrestore(spinlock*s,uintn_t flags){
	(void)flags;
	spinlock_unlock(s);
}

int wait_queue_wait_guarded(wait_queue*q,spinlock*guard){
	(void)q;
	(void)guard;
	__builtin_trap();
}

int wait_queue_wake_one(wait_queue*q){
#ifdef LEGACY_RAW_API
	if(q!=&root.raw_io_lock.wait)__builtin_trap();
#else
	if(q!=&root.raw_io_lock.wait&&q!=&root.transaction_wait)__builtin_trap();
#endif
	return 0;
}

int wait_queue_wait_guarded_uninterruptible(wait_queue*q,spinlock*guard){
	(void)q;
	(void)guard;
	__builtin_trap();
}

void warning(const char*fmt,...){
	(void)fmt;
	__builtin_trap();
}

bool blk_disk_read_only(gendisk*d){
	(void)d;
	return false;
}

bool blk_disk_media_present(gendisk*d){
	(void)d;
	return true;
}

int blk_disk_enter_io(gendisk*d){
	if(d==&root){
		enter_root++;
		if(hook==HOOK_NESTED_ON_ROOT_FAIL&&root.transaction_owner&&!in_hook){
			bool took=false;
			hook=HOOK_NONE;
			in_hook=true;
			nested_begins++;
			(void)raw_begin(&part,hook_owner,hook_owner,&took);
			in_hook=false;
		}
		if(fail_mode==1&&!in_hook)return EOVERFLOW;
	}
	if(d==&part){
		enter_part++;
		if(hook==HOOK_END_ON_PART&&!in_hook&&
			root.transaction_owner==hook_owner){
			hook=HOOK_NONE;
			in_hook=true;
			(void)txn_end(&part,hook_owner);
			in_hook=false;
		}
		if(fail_mode==2&&!in_hook)return ENODEV;
	}
	return 0;
}

void blk_disk_exit_io(gendisk*d){
	if(d==&root)exit_root++;
	if(d==&part)exit_part++;
}

int blk_claim_range(gendisk*d,void*holder,sector_t start,sector_t count){
	(void)d;
	(void)holder;
	(void)start;
	(void)count;
	claims++;
	return 0;
}

void blk_release_range(gendisk*d,void*holder,sector_t start,sector_t count){
	(void)d;
	(void)holder;
	(void)start;
	(void)count;
	releases++;
}

bool blk_range_claim_partition_locked(gendisk*root){
	(void)root;
	return claims!=releases;
}

bool blk_range_claim_partial_locked(gendisk*root){
	(void)root;
	return claims!=releases;
}

#ifdef LEGACY_RAW_API
static int raw_begin(gendisk*disk,void*token,void*owner,bool*took_lock){
	*took_lock=false;
	return blk_raw_write_begin_owner(disk,token,owner);
}

static void raw_end(gendisk*disk,void*token,void*owner,bool took_lock){
	(void)took_lock;
	blk_raw_write_end_owner(disk,token,owner);
}

static int txn_end(gendisk*disk,void*owner){
	blk_transaction_end(disk,owner);
	return 0;
}

static int txn_end_wait(gendisk*disk,void*owner){
	blk_transaction_end(disk,owner);
	return 0;
}
#else
static int raw_begin(gendisk*disk,void*token,void*owner,bool*took_lock){
	return blk_raw_write_begin_owner(disk,token,owner,took_lock);
}

static void raw_end(gendisk*disk,void*token,void*owner,bool took_lock){
	blk_raw_write_end_owner(disk,token,owner,took_lock);
}

static int txn_end(gendisk*disk,void*owner){
	return blk_transaction_end(disk,owner);
}

static int txn_end_wait(gendisk*disk,void*owner){
	return blk_transaction_end_wait(disk,owner);
}
#endif

static void reset_objects(void){
	memset(&root,0,sizeof(root));
	memset(&part,0,sizeof(part));
	root.registered=part.registered=true;
	part.parent=&root;
	root.capacity=2;
#ifdef LEGACY_RAW_API
	part.capacity=1;
#else
	part.capacity=part.partition_capacity=1;
#endif
	root.lifetime_lock.val=part.lifetime_lock.val=0;
	root.claim_lock.val=part.claim_lock.val=0;
	mutex_init(&root.raw_io_lock,"block-raw-io");
	enter_root=enter_part=exit_root=exit_part=fail_mode=0;
	claims=releases=nested_begins=0;
	hook=HOOK_NONE;
	hook_owner=NULL;
	in_hook=false;
}

int main(void){
	unsigned mode;
	reset_objects();
	for(mode=1;mode<=2;mode++){
		char token;
		bool took_lock=false;
		root.in_flight=mode==2;
		part.in_flight=mode==2?2:0;
		fail_mode=(int)mode;
		int r=blk_transaction_begin(&part,&token,0,1);
		printf("mode=%u result=%d root_enter=%u part_enter=%u root_exit=%u part_exit=%u\n",
			mode,r,enter_root,enter_part,exit_root,exit_part);
		if(r!=(mode==1?EOVERFLOW:ENODEV)||
			root.in_flight!=(mode==2)||part.in_flight!=(mode==2?2:0)||
			took_lock||exit_root!=(mode==2)||exit_part)failed=1;
		enter_root=enter_part=exit_root=exit_part=0;
	}
	printf("rollback done\n");
	reset_objects();
	{
		char owner;
		bool took_lock=false;
		if(blk_transaction_begin(&part,&owner,0,1))failed=1;
		if(raw_begin(&part,&owner,&owner,&took_lock)||took_lock)failed=1;
		if(txn_end(&part,&owner)!=EBUSY)failed=1;
		printf("end active writers=%u owner=%d claim=%u\n",
			root.transaction_raw_writers,root.transaction_owner!=NULL,root.claim_count);
		raw_end(&part,&owner,&owner,took_lock);
		if(txn_end_wait(&part,&owner))failed=1;
		if(txn_end_wait(&part,&owner))failed=1;
		printf("end result=0 held=%d owner=%d writers=%u claims=%u releases=%u\n",
			root.raw_io_lock.held,root.transaction_owner!=NULL,
			root.transaction_raw_writers,claims,releases);
		if(root.raw_io_lock.held||root.transaction_owner||root.transaction_raw_writers||
			root.raw_owner||root.claim_holder||claims!=releases)failed=1;
	}
	reset_objects();
	{
		char owner;
		bool took_lock=false;
		int r;
		if(blk_transaction_begin(&part,&owner,0,1))failed=1;
		hook_owner=&owner;
		hook=HOOK_END_ON_PART;
		r=raw_begin(&part,&owner,&owner,&took_lock);
		printf("end-race result=%d took=%d owner=%d writers=%u held=%d\n",
			r,took_lock,root.transaction_owner!=NULL,
			root.transaction_raw_writers,root.raw_io_lock.held);
		if(r!=EBUSY||took_lock||root.transaction_owner||
			root.transaction_raw_writers||root.claim_holder||
			root.raw_owner||root.raw_io_lock.held)failed=1;
	}
	reset_objects();
	{
		char owner;
		int r;
		fail_mode=1;
		hook_owner=&owner;
		hook=HOOK_NESTED_ON_ROOT_FAIL;
		r=blk_transaction_begin(&part,&owner,0,1);
		printf("publish-race result=%d nested=%u owner=%d writers=%u held=%d\n",
			r,nested_begins,root.transaction_owner!=NULL,
			root.transaction_raw_writers,root.raw_io_lock.held);
		if(r!=EOVERFLOW||nested_begins||root.transaction_owner||
			root.transaction_raw_writers||root.claim_holder||
			root.raw_owner||root.raw_io_lock.held)failed=1;
	}
	return failed?1:0;
}
