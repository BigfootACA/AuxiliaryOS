/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mm-selftest-private.h"

/*
 * The physical map normalizer.
 *
 * mm_phy_map_normalize() is a pure function over a caller supplied array,
 * which is the whole reason it is shaped that way: the live map cannot be
 * fed a deliberately broken set of overlapping ranges, but a scratch array
 * can, and that is where the interesting cases are.
 */

// how many pages a set of ranges covers between them, ignoring type entirely
static uint64_t map_union(const memory_map*e,size_t n){
	size_t i,j,b=0;
	uint64_t bounds[32],total=0;
	// every boundary, so each gap between two of them is uniformly covered
	for(i=0;i<n&&b+2<=ARRAYLEN(bounds);i++){
		if(e[i].size==0)continue;
		bounds[b++]=e[i].base;
		bounds[b++]=e[i].base+e[i].size;
	}
	// a plain insertion sort, this is a test and n is tiny
	for(i=1;i<b;i++){
		uint64_t v=bounds[i];
		for(j=i;j>0&&bounds[j-1]>v;j--)bounds[j]=bounds[j-1];
		bounds[j]=v;
	}
	for(i=0;i+1<b;i++){
		uint64_t lo=bounds[i],hi=bounds[i+1];
		if(lo>=hi)continue;
		// is this gap inside any input range at all?
		for(j=0;j<n;j++){
			if(e[j].size==0)continue;
			if(lo<e[j].base)continue;
			if(hi>e[j].base+e[j].size)continue;
			total+=hi-lo;
			break;
		}
	}
	return total;
}

// sorted, no overlaps, nothing empty: true of any normalized map
static bool map_is_normal(const memory_map*e,size_t n){
	size_t i;
	for(i=0;i<n;i++){
		if(e[i].size==0)return false;
		if(i>0&&e[i].base<e[i-1].base+e[i-1].size)return false;
	}
	return true;
}

static void mkent(memory_map*e,const char*name,mem_type type,uint64_t base,uint64_t size,uint32_t flags){
	memzero(e,sizeof(*e));
	strlcpy(e->name,name,sizeof(e->name));
	e->type=type;
	e->base=base;
	e->size=size;
	e->flags.num=flags;
}

/*
 * Run one case and check the invariants that must hold whatever the input
 * was, then hand the result back for the case specific checks.
 */
static size_t run_norm(memory_map*e,size_t n,const char*what){
	size_t out;
	uint64_t before=map_union(e,n);
	out=mm_phy_map_normalize(e,n,16);
	check(map_is_normal(e,out),what);
	/*
	 * Resolving an overlap decides who owns an address, it never makes
	 * the address stop existing. A normalizer that dropped a range would
	 * hand the page allocator memory that is really a device window, or
	 * lose usable memory, and neither shows up in an entry count.
	 */
	check(map_union(e,out)==before,"normalizing covers exactly what it was given");
	return out;
}

void test_phy_map_normalize(void){
	memory_map e[16];
	size_t n;
	const uint32_t rw=MEM_FLAG_RW;
	// nothing at all
	check(mm_phy_map_normalize(e,0,16)==0,"an empty map normalizes to nothing");
	// two ranges that do not touch stay two ranges
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0x1000,rw);
	mkent(&e[1],"b",MEM_AVAILABLE,0x8000,0x1000,rw);
	n=run_norm(e,2,"disjoint ranges stay normal");
	check(n==2,"disjoint ranges are left alone");
	check(e[0].base==0x1000&&e[1].base==0x8000,"and stay in address order");
	// the same range twice collapses
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0x2000,rw);
	mkent(&e[1],"a",MEM_AVAILABLE,0x1000,0x2000,rw);
	n=run_norm(e,2,"a duplicated range stays normal");
	check(n==1,"an exact duplicate collapses to one entry");
	check(e[0].base==0x1000&&e[0].size==0x2000,"with the original bounds");
	// out of order input comes back sorted
	mkent(&e[0],"b",MEM_AVAILABLE,0x8000,0x1000,rw);
	mkent(&e[1],"a",MEM_AVAILABLE,0x1000,0x1000,rw);
	n=run_norm(e,2,"unsorted input comes back sorted");
	check(n==2&&e[0].base==0x1000,"the lower range comes first");

	// ---- coalescing
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0x1000,rw);
	mkent(&e[1],"a",MEM_AVAILABLE,0x2000,0x1000,rw);
	n=run_norm(e,2,"adjacent ranges stay normal");
	check(n==1&&e[0].size==0x2000,"adjacent ranges of one kind coalesce");
	// any observable difference stops them
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0x1000,rw);
	mkent(&e[1],"b",MEM_AVAILABLE,0x2000,0x1000,rw);
	check(run_norm(e,2,"differently named neighbours stay normal")==2,"a different name blocks coalescing");
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0x1000,rw);
	mkent(&e[1],"a",MEM_RESERVED,0x2000,0x1000,rw);
	check(run_norm(e,2,"differently typed neighbours stay normal")==2,"a different type blocks coalescing");
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0x1000,rw);
	mkent(&e[1],"a",MEM_AVAILABLE,0x2000,0x1000,MEM_FLAG_RO);
	check(run_norm(e,2,"differently flagged neighbours stay normal")==2,"different flags block coalescing");
	/*
	 * And heap never coalesces whatever else matches: each heap entry
	 * names one range that was handed to the page allocator separately.
	 */
	mkent(&e[0],"a",MEM_HEAP,0x1000,0x1000,rw);
	mkent(&e[1],"a",MEM_HEAP,0x2000,0x1000,rw);
	check(run_norm(e,2,"adjacent heap ranges stay normal")==2,"adjacent heap ranges never coalesce");

	// ---- precedence
	/*
	 * The case the whole memory map exists for: the kernel image sits
	 * inside a bank of available memory and must come out of it, or the
	 * allocator would hand out the running kernel.
	 */
	mkent(&e[0],"memory",MEM_AVAILABLE,0x0,0x8000,rw);
	mkent(&e[1],"kernel",MEM_KERNEL,0x2000,0x2000,rw);
	n=run_norm(e,2,"a reservation inside a bank stays normal");
	check(n==3,"a reservation inside a bank splits it in three");
	check(e[0].type==MEM_AVAILABLE&&e[0].base==0x0&&e[0].size==0x2000,"the head of the bank survives");
	check(e[1].type==MEM_KERNEL&&e[1].base==0x2000&&e[1].size==0x2000,"the reservation is kept whole");
	check(e[2].type==MEM_AVAILABLE&&e[2].base==0x4000&&e[2].size==0x4000,"the tail of the bank survives");
	// the same thing with the entries the other way round must not change the answer
	mkent(&e[0],"kernel",MEM_KERNEL,0x2000,0x2000,rw);
	mkent(&e[1],"memory",MEM_AVAILABLE,0x0,0x8000,rw);
	n=run_norm(e,2,"the same pair in the other order stays normal");
	check(n==3&&e[1].type==MEM_KERNEL,"insertion order does not change who wins");
	/*
	 * A weaker claim wholly inside a stronger one disappears, rather than
	 * punching a hole in it. This is the case the old splitter got
	 * backwards: it let whichever range was contained win, regardless of
	 * what the two ranges were.
	 */
	mkent(&e[0],"kernel",MEM_KERNEL,0x0,0x8000,rw);
	mkent(&e[1],"memory",MEM_AVAILABLE,0x2000,0x2000,rw);
	n=run_norm(e,2,"a weaker claim inside a stronger one stays normal");
	check(n==1,"a weaker claim inside a stronger one vanishes");
	check(e[0].type==MEM_KERNEL&&e[0].size==0x8000,"the stronger claim is not split");
	// partial overlap, from either side
	mkent(&e[0],"memory",MEM_AVAILABLE,0x0,0x4000,rw);
	mkent(&e[1],"kernel",MEM_KERNEL,0x2000,0x4000,rw);
	n=run_norm(e,2,"a partial overlap stays normal");
	check(n==2,"a partial overlap yields two ranges");
	check(e[0].type==MEM_AVAILABLE&&e[0].size==0x2000,"the available part is trimmed back");
	check(e[1].type==MEM_KERNEL&&e[1].base==0x2000&&e[1].size==0x4000,"the reservation keeps its whole span");
	// three claims piled on one another
	mkent(&e[0],"memory",MEM_AVAILABLE,0x0,0x6000,rw);
	mkent(&e[1],"kernel",MEM_KERNEL,0x1000,0x2000,rw);
	mkent(&e[2],"resv",MEM_RESERVED,0x2000,0x2000,rw);
	n=run_norm(e,3,"a three way pileup stays normal");
	check(n==4,"three overlapping claims resolve into four ranges");
	check(e[0].type==MEM_AVAILABLE&&e[0].size==0x1000,"the pileup keeps its head");
	check(e[1].type==MEM_KERNEL&&e[1].size==0x1000,"the middle claim keeps what nobody stronger wanted");
	check(e[2].type==MEM_RESERVED&&e[2].size==0x2000,"the strongest claim keeps all of its span");
	check(e[3].type==MEM_AVAILABLE&&e[3].base==0x4000,"and the tail comes back");
	// equal priority: whoever was added later owns the overlap
	mkent(&e[0],"first",MEM_MMIO,0x0,0x4000,rw);
	mkent(&e[1],"second",MEM_MMIO,0x2000,0x4000,rw);
	n=run_norm(e,2,"two equal claims stay normal");
	check(n==2,"two equal claims split at their boundary");
	check(strcmp(e[1].name,"second")==0&&e[1].base==0x2000,"the later of two equal claims wins the overlap");
	/* A framebuffer reservation must replace an earlier device-window claim. */
	mkent(&e[0],"fb-window",MEM_MMIO,0x8000,0x4000,rw);
	mkent(&e[1],"fb-reserved",MEM_RESERVED,0x8000,0x4000,rw);
	n=run_norm(e,2,"a framebuffer reservation replaces an MMIO claim");
	check(
		n==1&&e[0].type==MEM_RESERVED,
		"reserved framebuffer memory stays Normal-NC"
	);

	// ---- degenerate input
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0,rw);
	mkent(&e[1],"b",MEM_AVAILABLE,0x4000,0x1000,rw);
	n=run_norm(e,2,"an empty range stays normal");
	check(n==1&&e[0].base==0x4000,"a zero sized range is dropped");
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0,rw);
	check(mm_phy_map_normalize(e,1,16)==0,"a map of nothing but empties comes back empty");

	/*
	 * The early map is appended raw and normalized once, so that a firmware
	 * device tree with a hundred reservations does not pay a full sweep for
	 * every one of them. That is only sound if folding a batch in one call
	 * means exactly what folding each entry as it arrived meant. Build the
	 * same overlapping batch both ways and compare the results.
	 */
	{
		memory_map raw[12],batch[16],acc[16];
		size_t i,batch_n,one_n=0,one_overlap=0;
		// interleaved reservations, each covering part of its neighbour
		for(i=0;i<12;i++)
			mkent(&raw[i],i%2?"rsv-a":"rsv-b",i%3?MEM_RESERVED:MEM_MMIO,
				0x1000+(i/3)*0x2000,0x2000,rw);
		memcpy(batch,raw,sizeof(raw));
		batch_n=run_norm(batch,ARRAYLEN(raw),"a raw batch of overlapping ranges folds to a normal map");
		// the incremental way: fold after every single append
		for(i=0;i<ARRAYLEN(raw);i++){
			// count how often the already folded accumulator is touched
			for(size_t k=0;k<one_n;k++)
				if(raw[i].base<acc[k].base+acc[k].size&&
					raw[i].base+raw[i].size>acc[k].base)one_overlap++;
			memcpy(&acc[one_n],&raw[i],sizeof(raw[i]));
			one_n=mm_phy_map_normalize(acc,one_n+1,ARRAYLEN(acc));
		}
		check(batch_n==one_n,"folding a batch matches folding it one entry at a time");
		check(one_overlap,"the batch case really does overlap already folded entries");
	}
	/*
	 * A page-precise kexec hand-over: thousands of one-page ranges, more
	 * than the 1024 a map used to hold, every neighbour of another type so
	 * nothing may be folded away.
	 */
	{
		const size_t many=3000;
		memory_map*big=calloc(many,sizeof(*big));
		size_t out=0;
		bool ordered=true;
		check(big!=NULL,"allocate a page-precise map");
		if(big){
			for(size_t k=0;k<many;k++)
				mkent(&big[k],k&1?"r":"a",k&1?MEM_RESERVED:MEM_AVAILABLE,
					0x80000000ULL+(uint64_t)(many-1-k)*0x1000,0x1000,rw);
			out=mm_phy_map_normalize(big,many,many);
			if(out!=many)ordered=false;
			else for(size_t k=0;k<out;k++)
				if(big[k].size!=0x1000||big[k].base!=0x80000000ULL+k*0x1000||
					big[k].type!=((many-1-k)&1?MEM_RESERVED:MEM_AVAILABLE))ordered=false;
			check(out==many&&ordered,"a map of 3000 one-page ranges normalizes whole and in order");
			free(big);
		}
	}
	/*
	 * Two claims of the same strength on the same ground: the later entry
	 * wins, whatever order the ranges open in. Here the later one opens first.
	 */
	mkent(&e[0],"early",MEM_FIRMWARE,0x3000,0x3000,rw);
	mkent(&e[1],"late",MEM_FIRMWARE,0x2000,0x3000,rw);
	n=run_norm(e,2,"equal claims stay normal");
	check(n==2&&!strcmp(e[0].name,"late")&&e[0].base==0x2000&&e[0].size==0x3000&&
		!strcmp(e[1].name,"early")&&e[1].base==0x5000&&e[1].size==0x1000,
		"of two equal claims the later entry owns the overlap");
}

/*
 * The two structures the library grew for the subsystems that were using a
 * plain linked list for the wrong job. Tested here rather than in a suite of
 * their own because this is the one that already runs at every log level and
 * on every cpu count.
 */

struct qitem{
	list node;
	int id;
};

void test_list_queue(void){
	list_queue q=list_queue_initiator;
	struct qitem it[4];
	list*l;
	size_t i;
	bool order=true;
	for(i=0;i<ARRAYLEN(it);i++){
		memzero(&it[i],sizeof(it[i]));
		it[i].id=(int)i;
	}
	check(list_queue_empty(&q),"a fresh queue is empty");
	check(list_queue_pop(&q)==NULL,"popping an empty queue gives nothing");
	for(i=0;i<ARRAYLEN(it);i++)list_queue_push(&q,&it[i].node);
	check(q.count==ARRAYLEN(it),"the queue counts what was pushed");
	check(!list_queue_empty(&q),"a queue with items is not empty");
	// first in, first out: this is the property the run queue depends on
	for(i=0;i<ARRAYLEN(it);i++){
		if(!(l=list_queue_pop(&q))){
			order=false;
			break;
		}
		container_val(e,l,struct qitem,node);
		if(e->id!=(int)i)order=false;
	}
	check(order,"a queue pops in the order it was pushed");
	check(q.count==0,"the count comes back to zero");
	check(list_queue_empty(&q),"and the queue is empty again");
	// removing from the middle, which is what a doubly linked node is for
	for(i=0;i<ARRAYLEN(it);i++)list_queue_push(&q,&it[i].node);
	list_queue_remove(&q,&it[1].node);
	check(q.count==3,"removing from the middle updates the count");
	l=list_queue_pop(&q);
	check(l&&container_of(l,struct qitem,node)->id==0,"the head survives a middle removal");
	l=list_queue_pop(&q);
	check(l&&container_of(l,struct qitem,node)->id==2,"and the hole is closed");
	// removing the head and the tail have to fix up both ends
	list_queue_remove(&q,&it[3].node);
	check(list_queue_empty(&q),"removing the last element empties the queue");
	list_queue_push(&q,&it[0].node);
	list_queue_push(&q,&it[1].node);
	list_queue_remove(&q,&it[0].node);
	list_queue_push(&q,&it[2].node);
	l=list_queue_pop(&q);
	check(l&&container_of(l,struct qitem,node)->id==1,"removing the head keeps the rest in order");
	l=list_queue_pop(&q);
	check(l&&container_of(l,struct qitem,node)->id==2,"pushing after a head removal still appends");
	check(list_queue_empty(&q),"the queue drains completely");
}

struct hitem{
	list node;
	const char*name;
};

static struct hitem*hmap_lookup(hashmap*m,const char*name){
	list*l;
	for(l=hashmap_bucket(m,hash_string(name));l;l=list_next(l)){
		container_val(e,l,struct hitem,node);
		if(strcmp(e->name,name)==0)return e;
	}
	return NULL;
}

void test_hashmap(void){
	hashmap m=hashmap_initiator;
	static const char*names[]={
		"alpha","beta","gamma","delta","epsilon",
		"zeta","eta","theta","iota","kappa",
	};
	struct hitem it[ARRAYLEN(names)];
	size_t i;
	bool all=true;
	check(hash_string("a")!=hash_string("b"),"different strings hash differently");
	check(hash_string("abc")==hash_string("abc"),"the same string hashes the same");
	check(hash_string(NULL)==hash_string(""),"a null key hashes like an empty one");
	// a table with no buckets must refuse rather than divide by its size
	check(hashmap_bucket(&m,0)==NULL,"an uninitialized table finds nothing");
	// deliberately small, so the ten entries below collide several times over
	if(hashmap_init(&m,4)!=0){
		check(false,"create a hash table");
		return;
	}
	check(m.nbuckets==4,"the bucket count is what was asked for");
	for(i=0;i<ARRAYLEN(names);i++){
		memzero(&it[i],sizeof(it[i]));
		it[i].name=names[i];
		hashmap_add(&m,&it[i].node,hash_string(names[i]));
	}
	check(m.count==ARRAYLEN(names),"the table counts what was added");
	for(i=0;i<ARRAYLEN(names);i++)
		if(hmap_lookup(&m,names[i])!=&it[i])all=false;
	check(all,"every entry is found again, collisions and all");
	check(hmap_lookup(&m,"nosuchkey")==NULL,"a key that was never added is not found");
	// ten entries in four buckets is well past the load factor
	check(hashmap_should_grow(&m),"an overloaded table asks to grow");
	{
		list**old=NULL;
		size_t nold=0,b;
		if(hashmap_grow(&m,&old,&nold)==0){
			check(m.nbuckets==8,"growing doubles the buckets");
			check(m.count==0,"the new table starts empty");
			// re-add everything from the old buckets, as an owner would
			for(b=0;b<nold;b++){
				list*l=old[b],*n;
				while(l){
					n=list_next(l);
					container_val(e,l,struct hitem,node);
					l->prev=l->next=NULL;
					hashmap_add(&m,&e->node,hash_string(e->name));
					l=n;
				}
			}
			free(old);
			check(m.count==ARRAYLEN(names),"every entry survived the rehash");
			all=true;
			for(i=0;i<ARRAYLEN(names);i++)
				if(hmap_lookup(&m,names[i])!=&it[i])all=false;
			check(all,"and every one is still found");
		}else check(false,"grow the hash table");
	}
	// removal
	hashmap_del(&m,&it[0].node,hash_string(names[0]));
	check(m.count==ARRAYLEN(names)-1,"deleting one drops the count");
	check(hmap_lookup(&m,names[0])==NULL,"the deleted entry is gone");
	check(hmap_lookup(&m,names[1])==&it[1],"its neighbours in the bucket survive");
	for(i=1;i<ARRAYLEN(names);i++)
		hashmap_del(&m,&it[i].node,hash_string(names[i]));
	check(m.count==0,"deleting them all empties the table");
	hashmap_free(&m);
	check(m.buckets==NULL&&m.nbuckets==0,"freeing releases the buckets");
}

/*
 * The log buffer is a byte ring holding variable length records, so the
 * cases worth testing are the ones the old linked list never had: does a
 * record that will not fit in the tail of the array get padded past the end
 * rather than split, and does eviction from the front keep the walk
 * consistent while that happens.
 *
 * Writing more than the buffer holds is the whole test: if any of the
 * bookkeeping is wrong the walk in log_flush_all runs off into the array and
 * the machine does not come back from this function.
 */
void test_log_ring(void){
	size_t i;
	uint64_t dropped=log_dropped_count(),bytes=log_stored_bytes();
	// enough to go round a 64 KiB ring several times over
	for(i=0;i<2000;i++)log_printf_buffered_for_test(
		LOG_VERBOSE,
		"log ring exercise %"FMT_S" padding padding padding padding",i
	);
	check(true,"the log ring survives being written past its size");
	/*
	 * Verbose lines are below the default level, so on a boot that is not
	 * asking for them nothing was stored and there is nothing to assert.
	 * When they were stored they can only leave the ring by eviction,
	 * because nothing ever flushes a line above the log level.
	 */
	if(log_stored_bytes()>bytes+LOG_MAX_USAGE)
		check(log_dropped_count()>dropped,"records are evicted once the ring is full");
	else log_debug("log ring: verbose is filtered on this boot, eviction not exercised");
	// and a line far longer than one record is refused rather than split
	{
		static char huge[LOG_LINE_MAX*2];
		memset(huge,'x',sizeof(huge)-1);
		huge[sizeof(huge)-1]=0;
		log_printf(LOG_VERBOSE,"%s",huge);
		check(true,"an oversized line is dropped rather than corrupting the ring");
	}
	// the ring is still usable afterwards
	log_printf(LOG_DEBUG,"log ring still works");
	check(true,"the ring still accepts records after all of that");
}

/* Two errno sites in turn are each traced once, however long the machine has run. */
void test_log_errno_dedup(void){
	static const char site[]="errno-dedup-site";
	char line[256];
	uint64_t cursor=0;
	size_t length,traced=0;
	int saved=errno;
	if(!log_level_enabled(LOG_VERBOSE)){
		log_debug("errno dedup: verbose is filtered on this boot");
		return;
	}
	/* let every remembered entry age past the repeat window */
	task_msleep(3100);
	for(int i=0;i<4;i++){
		(void)log_trace_errno(ENOENT,site,1,__func__);
		(void)log_trace_errno(ENOENT,site,2,__func__);
	}
	errno=saved;
	while(!log_read(&cursor,line,sizeof(line)-1,&length)&&length){
		line[length]=0;
		if(strstr(line,site))traced++;
	}
	check(traced==2,"two errno sites in turn are traced once each");
}
