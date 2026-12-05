/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "filemap-test"
#include<kernel/mm/filemap.h>
#include"../../mm/filemap-private.h"
#include<kernel/fs/filesystem.h>
#include<kernel/task/sync.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>

struct backing{
	struct address_space mapping;
	unsigned reads,passed,failed;
	uint64_t bad;
};

static void expect(struct backing*b,bool ok,const char*text){
	if(ok)b->passed++;
	else b->failed++,log_error("FAIL: %s",text);
}

static int fill(struct address_space*m,folio*f){
	struct backing*b=container_of(m,struct backing,mapping);
	b->reads++;
	if(f->index==b->bad)return EIO;
	uint64_t pos=f->index<<PAGE_SIZE_BITS;
	memset(page_to_virt(f),(unsigned char)(f->index+1),MIN(m->size-pos,(uint64_t)PAGE_SIZE));
	return 0;
}

static const struct address_space_operations ops={.read_folio=fill};

static void published_folio_is_zeroed(struct backing*b){
	struct address_space*m=&b->mapping;
	folio*added=NULL,*pin=NULL;
	uint8_t*data;
	int r;
	filemap_init(m,&ops,PAGE_SIZE);
	m->test_folio_fill=0xa5;
	r=filemap_add_folio(m,0,&added);
	expect(b,!r&&added,"publish a new file folio for a cache-only lookup");
	if(r)goto out;
	data=page_to_virt(added);
	expect(b,!folio_test_uptodate(added),"a new folio starts without valid file data");
	r=filemap_get_folio(m,0,&pin);
	expect(b,!r&&pin&&data==(uint8_t*)page_to_virt(pin)&&
		!memchr(data,0xa5,PAGE_SIZE),
		"a pinned cache lookup never exposes recycled folio contents");
out:
	m->test_folio_fill=0;
	if(pin)folio_put(pin);
	if(added){
		folio_unlock(added);
		folio_put(added);
	}
	filemap_destroy(m);
}

static int read_at(struct address_space*m,struct file_ra_state*ra,uint64_t pos,uint8_t*data,size_t count,size_t*done){
	struct kvec v={data,count};
	struct iov_iter iter;
	iov_iter_kvec(&iter,ITER_DEST,&v,1,count);
	return filemap_read(m,ra,pos,&iter,done);
}

static void interrupted_truncate(struct backing*b){
	struct address_space*m=&b->mapping;
	uint8_t byte=0;
	size_t n=0;
	int r;
	filemap_init(m,&ops,2*PAGE_SIZE);
	r=read_at(m,NULL,PAGE_SIZE,&byte,1,&n);
	expect(b,!r&&n==1&&byte==2,"cache a boundary folio before truncation");
	m->test_folio_lock_error=EINTR;
	r=filemap_truncate(m,PAGE_SIZE);
	expect(b,r==EINTR&&m->size==PAGE_SIZE,
		"an interrupted truncate publishes its new EOF");
	byte=0xa5,n=0;
	r=read_at(m,NULL,PAGE_SIZE,&byte,1,&n);
	expect(b,!r&&!n&&byte==0xa5,
		"an interrupted truncate cannot return cached data past EOF");
	filemap_destroy(m);
}

static void interrupted_extension(struct backing*b){
	struct address_space*m=&b->mapping;
	uint8_t byte=0;
	size_t n=0;
	folio*f=NULL;
	int r;
	filemap_init(m,&ops,PAGE_SIZE+1);
	r=read_at(m,NULL,PAGE_SIZE,&byte,1,&n);
	expect(b,!r&&n==1&&byte==2,"cache a partial boundary before extension");
	m->test_folio_lock_error=EINTR;
	r=filemap_truncate(m,2*PAGE_SIZE+1);
	expect(b,r==EINTR&&m->size==PAGE_SIZE+1,
		"an interrupted extension keeps the old EOF");
	byte=0xa5,n=0;
	r=read_at(m,NULL,PAGE_SIZE+1,&byte,1,&n);
	expect(b,!r&&!n&&byte==0xa5,
		"an interrupted extension cannot expose bytes past the old EOF");
	r=filemap_fault(m,2,&f);
	expect(b,r==ENXIO&&!f,"an interrupted extension rejects a fault past EOF");
	r=filemap_truncate(m,2*PAGE_SIZE+1);
	expect(b,!r&&m->size==2*PAGE_SIZE+1,
		"retrying an extension discards the old boundary folio");
	byte=0xa5,n=0;
	r=read_at(m,NULL,PAGE_SIZE+1,&byte,1,&n);
	expect(b,!r&&n==1&&byte==2,"an extended boundary refills after discard");
	r=filemap_fault(m,2,&f);
	expect(b,!r&&f&&*(uint8_t*)page_to_virt(f)==3,
		"a fault reaches the newly extended range");
	if(!r){
		folio_unlock(f);
		folio_put(f);
	}
	filemap_destroy(m);
}

static void failed_readahead(struct backing*b){
	struct address_space*m=&b->mapping;
	struct file_ra_state ra={.ra_pages=4};
	size_t n=0;
	uint8_t bytes[2]={};
	b->bad=2;
	expect(b,!read_at(m,&ra,0,bytes,1,&n)&&n==1&&bytes[0]==1&&b->reads==4,
		"without a batch callback each speculative page gets its own completion");
	expect(b,!xa_load(&m->i_pages,2)&&xa_load(&m->i_pages,1)&&xa_load(&m->i_pages,3)&&m->nrpages==3,
		"failed single-page readahead is removed without evicting successful neighbours");
	b->bad=UINT64_MAX;
	expect(b,!filemap_truncate(m,0)&&!filemap_truncate(m,128*PAGE_SIZE),"reset allocation fixture");
	/* Make index 64 require a new radix leaf as well as a new folio. */
	expect(b,!read_at(m,NULL,63*PAGE_SIZE,bytes,1,&n)&&n==1,"prime the allocation boundary");
	for(unsigned i=0;i<2;i++){
		m->test_fail_folio=i==0;
		m->i_pages.test_fail_node=i==1;
		int r=read_at(m,NULL,64*PAGE_SIZE-1,bytes,2,&n);
		expect(b,!r&&n==1&&bytes[0]==64,"cache allocation failure delivers the completed prefix");
		expect(b,read_at(m,NULL,64*PAGE_SIZE,bytes,1,&n)==ENOMEM&&!n&&m->nrpages==1&&
			!xa_load(&m->i_pages,64),"failed folio or radix allocation leaves no index reference");
	}
	m->test_fail_folio=m->i_pages.test_fail_node=false;
	expect(b,!read_at(m,NULL,64*PAGE_SIZE,bytes,1,&n)&&n==1&&bytes[0]==65,"retry after allocation failure");
	filemap_destroy(m);
}

static void alias_reads(struct backing*b){
	file*owner=file_new(),*parent=file_new(),*alias=NULL;
	if(owner&&parent){
		owner->f_mapping=&b->mapping;
		alias=file_new_alias(owner,parent,"cached");
	}
	file_unref(owner);
	file_unref(parent);
	expect(b,alias&&alias->f_mapping==&b->mapping,"file aliases retain the backing mapping");
	if(!alias)return;
	unsigned reads=b->reads;
	uint8_t byte=0;
	size_t n=0;
	for(unsigned i=0;i<12;i++)
		expect(b,!read_at(alias->f_mapping,&alias->f_ra,i*PAGE_SIZE,&byte,1,&n)&&n==1&&byte==i+1,
			"a separate file description sees the same bytes");
	expect(b,b->reads==reads,"a second file cursor shares the cache without backing I/O");
	file_unref(alias);
}

struct waiter{
	struct address_space*m;
	completion entered;
	folio*expected;
};

static int fault_again(void*arg){
	struct waiter*w=arg;
	folio*f=NULL;
	complete(&w->entered);
	int r=filemap_fault(w->m,1,&f);
	if(!r){
		r=f==w->expected?0:EIO;
		folio_unlock(f);
		folio_put(f);
	}
	return r;
}

static bool sleeping(task*t){
	task_info_snapshot info;
	return !task_info_get(task_get_pid(t),&info)&&info.state==TASK_UNINTERRUPT;
}

static int shrink(void*arg){
	struct waiter*w=arg;
	complete(&w->entered);
	return filemap_truncate(w->m,PAGE_SIZE+1);
}

static int shrink_pinned(struct backing*b,folio*pin){
	struct address_space*m=&b->mapping;
	if(!pin)return filemap_truncate(m,PAGE_SIZE+1);
	int r=folio_lock(pin);
	if(r)return r;
	struct waiter w={.m=m};
	completion_init(&w.entered,"filemap-truncate");
	task*t=task_create_kernel_ex("filemap-truncate",shrink,&w,TASK_PRIORITY_DEFAULT,false);
	if(t&&task_start(t)){task_free(t);t=NULL;}
	if(t){
		selftest_wait_completion(&w.entered);
		selftest_wait_while(!sleeping(t))task_yield();
		expect(b,xa_load(&m->i_pages,1)==pin,"truncate waits for the locked fault folio");
	}
	folio_unlock(pin);
	if(!t)return ENOMEM;
	int code=-1;
	r=selftest_task_join(t,&code);
	return r?r:code;
}

static int cache_test(void){
	struct backing b={.bad=UINT64_MAX};
	struct address_space*m=&b.mapping;
	filemap_init(m,&ops,4*PAGE_SIZE);
	published_folio_is_zeroed(&b);
	filemap_init(m,&ops,4*PAGE_SIZE);
	interrupted_truncate(&b);
	filemap_init(m,&ops,4*PAGE_SIZE);
	interrupted_extension(&b);
	filemap_init(m,&ops,4*PAGE_SIZE);
	b.reads=0;
	failed_readahead(&b);
	b.reads=0;
	filemap_init(m,&ops,40*PAGE_SIZE+3);
	struct file_ra_state ra={.ra_pages=16};
	size_t n=0;
	uint8_t pair[2]={};
	folio*absent=NULL;
	expect(&b,filemap_get_folio(m,0,&absent)==ENOENT&&!absent&&!b.reads,
		"cache-only lookup of a hole never fills it");
	unsigned initial=0;
	for(unsigned i=0;i<12;i++){
		expect(&b,!read_at(m,&ra,i*PAGE_SIZE,pair,1,&n)&&n==1&&pair[0]==i+1,
			"sequential access reads the requested file byte");
		if(!i)initial=ra.size;
	}
	expect(&b,initial>1&&ra.size>initial&&ra.size<=ra.ra_pages&&m->nrpages>12,
		"sequential window grows within its budget and populates future pages");
	alias_reads(&b);
	struct file_ra_state random={.ra_pages=16};
	unsigned reads=b.reads;
	expect(&b,!read_at(m,&random,39*PAGE_SIZE,pair,1,&n)&&random.size==1&&
		b.reads==reads+1,"random miss reads only the requested page");
	expect(&b,!read_at(m,&random,39*PAGE_SIZE,pair,1,&n)&&b.reads==reads+1,
		"repeat of a random page does not trigger readahead");
	folio*pin=NULL;
	int r=filemap_fault(m,1,&pin);
	if(!r){
		void*object=mm_slab_alloc(32);
		expect(&b,object&&mm_slab_size(object)>=32&&!mm_slab_size(page_to_virt(pin))&&
			pin->mapping==m&&pin->index==1,"allocator distinguishes slab owners from file folios");
		mm_slab_free(object);
		struct waiter w={.m=m,.expected=pin};
		completion_init(&w.entered,"filemap-fault");
		task*t=task_create_kernel_ex("filemap-fault",fault_again,&w,TASK_PRIORITY_DEFAULT,false);
		if(t&&task_start(t)){task_free(t);t=NULL;}
		expect(&b,t!=NULL&&!folio_trylock(pin),"fault returns a referenced locked folio");
		if(t){
			selftest_wait_completion(&w.entered);
			selftest_wait_while(!sleeping(t))task_yield();
		}
		folio_unlock(pin);
		int code=-1;
		if(t)expect(&b,!selftest_task_join(t,&code)&&!code,"fault waiter shares the same cache folio");
	}else expect(&b,false,"fault a populated page");
	expect(&b,!shrink_pinned(&b,pin)&&m->nrpages==1&&
		!xa_load(&m->i_pages,1)&&!xa_load(&m->i_pages,39),"truncate removes boundary and later pages");
	if(pin){
		expect(&b,!pin->mapping&&*(uint8_t*)page_to_virt(pin)==2&&page_ref_read(pin)==1,
			"a detached folio stays alive until its last pin");
		folio_put(pin);
	}
	expect(&b,!read_at(m,NULL,PAGE_SIZE,pair,2,&n)&&n==1&&pair[0]==2,"short EOF read");
	folio*f=NULL;
	expect(&b,filemap_fault(m,2,&f)==ENXIO&&!f,"fault past the new EOF fails");
	if(!filemap_fault(m,1,&f)){
		expect(&b,((uint8_t*)page_to_virt(f))[1]==0,"partial folio has a zero tail");
		folio_unlock(f);
		folio_put(f);
	}else expect(&b,false,"fault the last partial page");
	filemap_truncate(m,PAGE_SIZE*4);
	b.bad=2;
	expect(&b,!read_at(m,NULL,2*PAGE_SIZE-1,pair,2,&n)&&n==1,
		"a later I/O error returns the completed prefix");
	expect(&b,read_at(m,NULL,2*PAGE_SIZE,pair,1,&n)==EIO&&!n,
		"a failed demand fill does not expose an uptodate folio");
	folio*failed_fill=NULL;
	r=filemap_get_folio(m,2,&failed_fill);
	expect(&b,!r&&failed_fill&&!folio_test_uptodate(failed_fill),"failed I/O leaves the folio retryable");
	if(!r)folio_put(failed_fill);
	b.bad=UINT64_MAX;
	expect(&b,!read_at(m,NULL,2*PAGE_SIZE,pair,1,&n)&&n==1&&pair[0]==3,"a failed fill can be retried");
	folio*survivor=NULL;
	r=filemap_get_folio(m,2,&survivor);
	spinlock guard=spinlock_initiator;
	unsigned warnings=might_sleep_warning_count();
	spinlock_lock(&guard);
	filemap_destroy(m);
	spinlock_unlock(&guard);
	expect(&b,!m->nrpages&&!m->i_pages.root&&might_sleep_warning_count()==warnings,
		"final close drains the mapping without sleeping in VMA teardown");
	expect(&b,!r&&survivor&&!survivor->mapping&&page_ref_read(survivor)==1&&
		*(uint8_t*)page_to_virt(survivor)==3,"an external read pin survives final close");
	if(survivor)folio_put(survivor);
	log_info("filemap self test done: %u passed, %u failed",b.passed,b.failed);
	return b.failed?EIO:0;
}

REGISTER_SELFTEST(filemap,"filemap","fs_selftest","page cache reads and truncation",cache_test,SELFTEST_DEFAULT);
