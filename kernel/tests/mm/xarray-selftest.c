/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "xarray-test"
#include<kernel/core/xarray.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>

struct xa_test{
	struct xarray xa;
	completion entered,published;
	bool stop;
	unsigned passed,failures;
};

#define FAR_INDEX (UINT64_C(1)<<40)
static int reader(void*arg){
	struct xa_test*t=arg;
	complete(&t->entered);
	bool observed=false;
	for(unsigned i=0;!__atomic_load_n(&t->stop,__ATOMIC_ACQUIRE);i++){
		void*p=xa_load(&t->xa,FAR_INDEX);
		if(p&&p!=xa_mk_value(7))return EIO;
		if(p&&!observed){
			observed=true;
			complete(&t->published);
		}
		if((i&31)==0)task_yield();
	}
	return 0;
}

static void expect(struct xa_test*t,bool ok,const char*why){
	if(ok)t->passed++;
	else t->failures++,log_error("FAIL: %s",why);
}

static int xarray_test(void){
	struct xa_test t={};
	void*value=xa_mk_value(UINTPTR_MAX>>1);
	expect(&t,xa_is_value(value)&&xa_to_value(value)==(UINTPTR_MAX>>1)&&!xa_is_value(&t),
		"tagged values round-trip independently of pointer entries");
	uint64_t keys[]={0,63,64,FAR_INDEX+1,UINT64_MAX};
	for(unsigned i=0;i<ARRAYLEN(keys);i++)
		expect(&t,!xa_insert(&t.xa,keys[i],xa_mk_value(i)),"insert sparse value");
	for(unsigned i=0;i<ARRAYLEN(keys);i++)
		expect(&t,xa_load(&t.xa,keys[i])==xa_mk_value(i),"load the original sparse value");
	expect(&t,xa_insert(&t.xa,63,xa_mk_value(9))==EEXIST,"duplicate insert preserves value");
	xa_set_mark(&t.xa,63,XA_MARK_0);
	xa_set_mark(&t.xa,FAR_INDEX+1,XA_MARK_0);
	xa_set_mark(&t.xa,UINT64_MAX,XA_MARK_1);
	uint64_t cursor=64;
	expect(&t,xa_find(&t.xa,&cursor,UINT64_MAX,XA_MARK_0)==xa_mk_value(3)&&
		cursor==FAR_INDEX+1,"marked iteration skips a sparse unmarked subtree");
	void*old=NULL;
	expect(&t,!xa_store(&t.xa,63,xa_mk_value(8),&old)&&old==xa_mk_value(1)&&
		xa_get_mark(&t.xa,63,XA_MARK_0),"replacement returns previous entry and preserves marks");
	xa_clear_mark(&t.xa,FAR_INDEX+1,XA_MARK_0);
	cursor=64;
	expect(&t,!xa_find(&t.xa,&cursor,UINT64_MAX,XA_MARK_0)&&
		xa_get_mark(&t.xa,UINT64_MAX,XA_MARK_1),"clearing a mark preserves unrelated tags");
	xa_set_mark(&t.xa,FAR_INDEX+1,XA_MARK_0);
	xa_set_mark(&t.xa,FAR_INDEX+1,XA_MARK_1);
	uint64_t near=FAR_INDEX+65,far=FAR_INDEX+(UINT64_C(1)<<24);
	expect(&t,!xa_insert(&t.xa,near,xa_mk_value(4))&&!xa_insert(&t.xa,far,xa_mk_value(5)),
		"split the marked leaf into a deep sparse subtree");
	xa_set_mark(&t.xa,near,XA_MARK_0);
#ifdef CONFIG_FULL_SELFTEST
	unsigned writes=0;
	t.xa.test_mark_writes=&writes;
#endif
	xa_clear_mark(&t.xa,FAR_INDEX+1,XA_MARK_0);
#ifdef CONFIG_FULL_SELFTEST
	t.xa.test_mark_writes=NULL;
	expect(&t,writes==(1U<<XA_MARK_0),"clear propagates only the requested mark");
#endif
	cursor=FAR_INDEX;
	expect(&t,xa_find(&t.xa,&cursor,far,XA_MARK_1)==xa_mk_value(3)&&cursor==FAR_INDEX+1,
		"clearing one tag preserves the other tag on the same sparse index");
	cursor=FAR_INDEX;
	expect(&t,xa_find(&t.xa,&cursor,far,XA_MARK_0)==xa_mk_value(4)&&cursor==near&&
		xa_load(&t.xa,FAR_INDEX+1)==xa_mk_value(3),"marked search skips only the cleared entry");
	xa_erase(&t.xa,near);
	xa_erase(&t.xa,far);
	/* Remove the neighbouring leaf so each stress erase retires an RCU node. */
	xa_erase(&t.xa,FAR_INDEX+1);
	completion_init(&t.entered,"xarray-reader");
	completion_init(&t.published,"xarray-published");
	task*worker=task_create_kernel_ex("xarray-reader",reader,&t,TASK_PRIORITY_DEFAULT,false);
	if(worker&&task_start(worker)){task_free(worker);worker=NULL;}
	expect(&t,worker!=NULL,"start concurrent lookup");
	if(worker){
		selftest_wait_completion(&t.entered);
		for(unsigned i=0;i<256;i++){
			int r=xa_insert(&t.xa,FAR_INDEX,xa_mk_value(7));
			if(!i&&!r)selftest_wait_completion(&t.published);
			task_yield();
			expect(&t,!r&&xa_erase(&t.xa,FAR_INDEX)==xa_mk_value(7),"insert and retire a sparse branch");
			task_yield();
		}
		__atomic_store_n(&t.stop,true,__ATOMIC_RELEASE);
		int code=-1;
		expect(&t,!selftest_task_join(worker,&code)&&!code,"concurrent lookup sees only published values");
	}
	for(unsigned i=0;i<ARRAYLEN(keys);i++)xa_erase(&t.xa,keys[i]);
	expect(&t,!t.xa.root,"last erase releases the radix root");
	log_info("xarray self test done: %u passed, %u failed",t.passed,t.failures);
	return t.failures?EIO:0;
}

REGISTER_SELFTEST(xarray,"xarray","mm_selftest","sparse page indices",xarray_test,SELFTEST_DEFAULT);
