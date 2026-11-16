/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "iov-iter-test"
#include<kernel/fs/uio.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/page.h>
#include<kernel/storage/block.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<string.h>

#define TEST_ADDRESS 0x2400000
static unsigned passed,failed;

static bool check(bool good,const char*text){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",text);
	return good;
}

static void kernel_vectors(void){
	char first[7]={0},second[9]={0},result[16]={0};
	static const char source[]="0123456789abcdef";
	struct kvec vec[]={{NULL,0},{first,7},{NULL,0},{second,9}};
	struct iov_iter iter;
	iov_iter_kvec(&iter,ITER_DEST,vec,4,16);
	check(copy_to_iter(source,5,&iter)==5&&iov_iter_count(&iter)==11,
		"a short transfer preserves the vector cursor");
	check(copy_to_iter(source+5,20,&iter)==11&&!iov_iter_count(&iter),
		"copy stops at count across empty vectors");
	iov_iter_kvec(&iter,ITER_SOURCE,vec,4,16);
	check(copy_from_iter(result,16,&iter)==16&&!memcmp(source,result,16),
		"KVEC reads back both segments");
	iov_iter_kvec(&iter,ITER_DEST,vec,4,3);
	check(!fault_in_iov_iter_readable(&iter,16)&&
		!fault_in_iov_iter_writeable(&iter,16),
		"kernel prefault ignores requests beyond count");
	check(copy_from_iter(result,3,&iter)==0&&iov_iter_count(&iter)==3,
		"copy rejects the wrong iterator direction");
	iov_iter_advance(&iter,20);
	check(!iov_iter_count(&iter),"advance clamps to count");
	check(!fault_in_iov_iter_readable(&iter,16)&&
		!fault_in_iov_iter_writeable(&iter,16),"empty kernel prefault returns zero");
	iov_iter_kvec(&iter,ITER_SOURCE,vec,4,20);
	check(copy_from_iter(result,16,&iter)==16&&copy_from_iter(result,4,&iter)==0&&
		iov_iter_count(&iter)==4,"exhausted metadata stops an oversized count");
	page*pages=alloc_pages(1);
	if(!check(pages!=NULL,"allocate page-backed block vectors"))return;
	char*data=page_to_virt(pages);
	bio_vec bvec[]={{.data=data+PAGE_SIZE-5,.len=12},{.data=data,.len=4}};
	iov_iter_bvec(&iter,ITER_DEST,bvec,2,16);
	check(copy_to_iter(source,16,&iter)==16,"BVEC copies across page boundaries");
	iov_iter_bvec(&iter,ITER_SOURCE,bvec,2,16);
	check(!fault_in_iov_iter_readable(&iter,16)&&
		copy_from_iter(result,16,&iter)==16&&!memcmp(result,source,16),
		"BVEC uses the native block buffer representation");
	check(!fault_in_iov_iter_readable(&iter,16)&&
		!fault_in_iov_iter_writeable(&iter,16),"empty block prefault returns zero");
	free_pages(pages,1);
}

static void prefault_init(struct iov_iter*i,mm_struct*mm,struct iovec*vec,bool vector,bool write){
	unsigned direction=write?ITER_DEST:ITER_SOURCE;
	if(vector)iov_iter_init(i,direction,vec,1,vec->iov_len);
	else iov_iter_ubuf(i,direction,vec->iov_base,vec->iov_len);
	i->mm=mm;
}

static void prefault_ranges(void){
	mm_struct*mm=mm_new();
	if(!check(mm!=NULL,"create prefault boundary MM"))return;
	if(!check(!mm_map_area(mm,TEST_ADDRESS,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0),"map first prefault VMA"))goto out;
	if(!check(!mm_map_area(mm,TEST_ADDRESS+PAGE_SIZE,PAGE_SIZE,VM_READ|VM_WRITE|VM_EXEC,
		VM_PRIVATE|VM_ANON,NULL,0),"map a distinct adjacent writable VMA"))goto out;
	if(!check(!mm_map_area(mm,TEST_ADDRESS+2*PAGE_SIZE,PAGE_SIZE,0,
		VM_PRIVATE|VM_ANON,NULL,0),"map a PROT_NONE prefault VMA"))goto out;
	for(unsigned vector=0;vector<2;vector++)for(unsigned write=0;write<2;write++){
		size_t(*fault)(const struct iov_iter*,size_t)=write?
			fault_in_iov_iter_writeable:fault_in_iov_iter_readable;
		struct iov_iter i;
		struct iovec vec={(void*)TEST_ADDRESS,1};
		prefault_init(&i,mm,&vec,vector,write);
		check(fault(&i,16)==15,write?
			"writeable prefault counts the request beyond iterator length":
			"readable prefault counts the request beyond iterator length");
		check(i.count==1&&!i.iov_offset&&i.nr_segs==1,
			"oversized prefault preserves the iterator cursor");
		vec=(struct iovec){(void*)UINTN_MAX,0};
		prefault_init(&i,mm,&vec,vector,write);
		check(fault(&i,16)==16,write?
			"empty user iterator leaves the whole writeable request unfaulted":
			"empty user iterator leaves the whole readable request unfaulted");
		vec=(struct iovec){(void*)(TEST_ADDRESS+2*PAGE_SIZE-8),16};
		prefault_init(&i,mm,&vec,vector,write);
		check(fault(&i,24)==16,write?
			"partial writeable prefault includes bytes beyond count":
			"partial readable prefault includes bytes beyond count");
		check(fault(&i,16)==8&&i.count==16&&!i.iov_offset&&i.nr_segs==1,
			"PROT_NONE stops prefault after the accessible prefix without advancing");
		vec=(struct iovec){(void*)(TEST_ADDRESS+2*PAGE_SIZE),8};
		prefault_init(&i,mm,&vec,vector,write);
		check(fault(&i,8)==8,write?
			"PROT_NONE denies the entire writeable prefault":
			"PROT_NONE denies the entire readable prefault");
		vec=(struct iovec){(void*)(TEST_ADDRESS+PAGE_SIZE-8),16};
		prefault_init(&i,mm,&vec,vector,write);
		check(!fault(&i,16)&&i.count==16&&!i.iov_offset&&i.nr_segs==1,write?
			"writeable prefault traverses two distinct accessible VMAs":
			"readable prefault traverses two distinct accessible VMAs");
		vec=(struct iovec){(void*)TEST_ADDRESS,32};
		prefault_init(&i,mm,&vec,vector,write);
		iov_iter_advance(&i,8);
		check(fault(&i,32)==8&&i.count==24&&i.iov_offset==8&&i.nr_segs==1,
			"prefault preserves an already advanced cursor and original request");
		check(!fault(&i,0),"zero-sized user prefault returns zero");
	}
out:
	mm_unref(mm);
}

static void user_vectors(void){
	mm_struct*mm=mm_new();
	struct iov_iter iter;
	char source[40],result[40];
	memset(source,0x5a,sizeof(source));
	if(!check(mm!=NULL,"create an independent iterator MM"))return;
	if(!check(!mm_map_area(mm,TEST_ADDRESS,2*PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0),"map demand-paged iterator buffers"))goto out;
	iov_iter_ubuf(&iter,ITER_DEST,(void*)(TEST_ADDRESS+PAGE_SIZE-8),32);
	iter.mm=mm;
	check(!fault_in_iov_iter_writeable(&iter,32)&&iov_iter_count(&iter)==32,
		"prefault spans pages without advancing");
	check(copy_to_iter(source,32,&iter)==32&&!iov_iter_count(&iter),
		"UBUF writes across a page boundary");
	iov_iter_ubuf(&iter,ITER_SOURCE,(void*)(TEST_ADDRESS+PAGE_SIZE-8),32);
	iter.mm=mm;
	check(copy_from_iter(result,32,&iter)==32&&!memcmp(source,result,32),
		"UBUF reads across a page boundary");
	mm_struct*child=mm_clone(mm);
	if(check(child!=NULL,"clone pages before writable prefault")){
		iov_iter_ubuf(&iter,ITER_DEST,(void*)(TEST_ADDRESS+PAGE_SIZE-8),32);
		iter.mm=mm;
		check(!fault_in_iov_iter_writeable(&iter,32)&&
			!mm_copy_from_user(mm,result,TEST_ADDRESS+PAGE_SIZE-8,32)&&
			!memcmp(source,result,32),
			"writable prefault resolves CoW without changing data");
		memset(result,0x33,32);
		check(copy_to_iter(result,32,&iter)==32&&
			!mm_copy_from_user(child,result,TEST_ADDRESS+PAGE_SIZE-8,32)&&
			!memcmp(source,result,32),
			"prefault preserves a forked child's original data");
		mm_unref(child);
		check(!mm_copy_to_user(mm,TEST_ADDRESS+PAGE_SIZE-8,source,32),
			"restore source bytes after CoW validation");
	}
	struct iovec vec[]={{NULL,0},{(void*)(TEST_ADDRESS+PAGE_SIZE-8),8},
		{(void*)(TEST_ADDRESS+PAGE_SIZE),24},{(void*)(TEST_ADDRESS+2*PAGE_SIZE),8}};
	iov_iter_init(&iter,ITER_SOURCE,vec,4,40);
	iter.mm=mm;
	check(fault_in_iov_iter_readable(&iter,40)==8&&iov_iter_count(&iter)==40,
		"prefault returns the inaccessible tail and preserves state");
	check(copy_from_iter(result,40,&iter)==32&&!memcmp(source,result,32)&&
		copy_from_iter(result,8,&iter)==0&&iov_iter_count(&iter)==8,
		"IOVEC stops at EFAULT after successful segments");
	iov_iter_init(&iter,ITER_DEST,vec,4,40);
	iter.mm=mm;
	check(copy_to_iter(source,40,&iter)==32&&iov_iter_count(&iter)==8,
		"IOVEC reports a partial write at the first invalid segment");
	iov_iter_ubuf(&iter,ITER_DEST,(void*)(TEST_ADDRESS+2*PAGE_SIZE-8),16);
	iter.mm=mm;
	check(copy_to_iter(source,16,&iter)==8&&iov_iter_count(&iter)==8,
		"UBUF reports the exact prefix before a missing page");
	check(!mm_protect_area(mm,TEST_ADDRESS+PAGE_SIZE,PAGE_SIZE,VM_READ),
		"protect the second user page");
	iov_iter_ubuf(&iter,ITER_DEST,(void*)(TEST_ADDRESS+PAGE_SIZE-8),16);
	iter.mm=mm;
	check(fault_in_iov_iter_writeable(&iter,16)==8&&
		copy_to_iter(source,16,&iter)==8&&iov_iter_count(&iter)==8,
		"write fault stops at a read-only page");
	iov_iter_ubuf(&iter,ITER_SOURCE,(void*)(TEST_ADDRESS+PAGE_SIZE-8),16);
	iter.mm=mm;
	check(!fault_in_iov_iter_readable(&iter,16)&&copy_from_iter(result,16,&iter)==16,
		"read prefault accepts read-only pages");
	iov_iter_ubuf(&iter,ITER_SOURCE,(void*)(UINTN_MAX-3),16);
	iter.mm=mm;
	check(copy_from_iter(result,16,&iter)==0&&fault_in_iov_iter_readable(&iter,16)==16,
		"wrapped user addresses fail without copying");
	iov_iter_ubuf(&iter,ITER_DEST,NULL,0);
	iter.mm=mm;
	check(!copy_to_iter(NULL,0,&iter)&&!fault_in_iov_iter_writeable(&iter,0),
		"empty iterators never touch their addresses");
out:
	mm_unref(mm);
}

static int iov_iter_selftest(void){
	passed=failed=0;
	kernel_vectors();
	user_vectors();
	prefault_ranges();
	log_info("iov_iter self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_SELFTEST(iov_iter,"iov-iter","fs_selftest","buffer iterators",
	iov_iter_selftest,SELFTEST_DEFAULT);
