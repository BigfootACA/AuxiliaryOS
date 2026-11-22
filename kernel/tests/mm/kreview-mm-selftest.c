/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kreview-mm-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/mm/vma.h>
#include<kernel/tests/selftest.h>

extern void mm_clone_test_set_hook(void(*hook)(mm_struct*));

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static mm_struct*release_test_mm;
static bool release_close_called;
static bool release_close_locked;

static int release_file_close(file*fo){
	(void)fo;
	release_close_called=true;
	release_close_locked=release_test_mm&&spinlock_locked(&release_test_mm->lock);
	return 0;
}

static const file_operations release_file_ops={.close=release_file_close};

static void test_deferred_vma_release(void){
	mm_struct*mm=NULL;
	file*fo=NULL;
	const uintn_t base=0x31000000;
	bool mapped=false;
	release_test_mm=NULL;
	release_close_called=false;
	release_close_locked=false;
	if(!(mm=mm_new())||!(fo=file_new())){
		check(false,"create an address space and a closable backing file");
		goto out;
	}
	fo->ops=&release_file_ops;
	release_test_mm=mm;
	if(mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_SHARED,fo,0)){
		check(false,"map the closable backing file");
		goto out;
	}
	mapped=true;
	file_unref(fo);
	fo=NULL;
	check(!mm_unmap_area(mm,base,PAGE_SIZE),
		"unmap the VMA holding the last backing-file reference");
	check(release_close_called,
		"munmap releases the final VMA backing-file reference");
	check(!release_close_locked,
		"VMA teardown does not run a sleeping close callback under mm->lock");
out:
	if(fo)file_unref(fo);
	release_test_mm=NULL;
	if(mm)mm_unref(mm);
	(void)mapped;
}

static bool clone_hook_ran;
static bool clone_hook_published;

static bool registry_contains(mm_struct*target){
	mm_struct**refs=NULL;
	size_t count=0;
	bool found=false;
	if(mm_snapshot_refs(&refs,&count))return false;
	for(size_t i=0;i<count;i++){
		if(refs[i]==target)found=true;
		mm_unref(refs[i]);
	}
	free(refs);
	return found;
}

static void clone_registry_hook(mm_struct*child){
	clone_hook_ran=true;
	clone_hook_published=registry_contains(child);
}

static void test_clone_registry_publication(void){
	mm_struct*parent=NULL,*child=NULL;
	const uintn_t base=0x32000000;
	clone_hook_ran=false;
	clone_hook_published=false;
	if(!check((parent=mm_new())!=NULL,
		"create an address space with a mapping to clone"))return;
	if(!check(!mm_map_area(
		parent,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	),"map the address space to clone"))goto out;
	mm_clone_test_set_hook(clone_registry_hook);
	child=mm_clone(parent);
	mm_clone_test_set_hook(NULL);
	check(clone_hook_ran,
		"mm_clone reports the child before returning it");
	check(!clone_hook_published,
		"mm_clone keeps a constructing child out of the registry");
	check(child&&registry_contains(child),
		"mm_clone publishes the completed child before returning");
out:
	if(child)mm_unref(child);
	mm_unref(parent);
}

static int kreview_mm_selftest(void){
	passed=failed=0;
	log_info("=== kreview mm regression self test start ===");
	test_deferred_vma_release();
	test_clone_registry_publication();
	log_info("=== kreview mm regression self test done: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(kreview_mm,"kreview-mm","Kernel review mm regressions",kreview_mm_selftest,SELFTEST_DEFAULT);
