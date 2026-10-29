/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<gui/window-client.h>
#include<libs/lodepng/lodepng.h>
#include<dlfcn.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>

static unsigned passed,failed;

static bool check(bool valid,const char*name){
	if(valid)passed++;
	else failed++,printf("FAIL: %s\n",name);
	return valid;
}

static void access_tests(uint8_t*data,const uint8_t*readonly){
	uint8_t reference[1024],copy[1024];
	void*(*volatile copy_bytes)(void*,const void*,size_t)=memcpy;
	void*(*volatile fill_bytes)(void*,int,size_t)=memset;
	for(size_t i=0;i<sizeof(reference);i++)reference[i]=(uint8_t)(i*37U+11U);
	bool valid=true;
	for(size_t size=1;size<=sizeof(reference);size+=7){
		copy_bytes(data+4093,reference,size);
		copy_bytes(copy,readonly+4093,size);
		valid=valid&&!memcmp(copy,reference,size);
		fill_bytes(data+8191,0x5a,size);
		for(size_t i=0;i<size;i++)valid=valid&&readonly[8191+i]==0x5a;
	}
	check(valid,"unaligned memcpy and memset cross NC shared and forwarded page boundaries");
#ifdef __aarch64__
	uint64_t expected=UINT64_C(0x123456789abcdef0),observed=0,second=0;
	__asm__ volatile("str %1,[%0]"::"r"(data+1),"r"(expected):"memory");
	__asm__ volatile("ldr %0,[%1]":"=r"(observed):"r"(readonly+1):"memory");
	check(observed==expected,"unaligned 64-bit load and store use Normal NC memory");
	__asm__ volatile("stp %1,%1,[%0]"::"r"(data+3),"r"(expected):"memory");
	__asm__ volatile("ldp %0,%1,[%2]":"=r"(observed),"=r"(second):"r"(readonly+3):"memory");
	check(observed==expected&&second==expected,"unaligned load and store pairs use Normal NC memory");
	uint64_t dczid;
	__asm__ volatile("mrs %0,dczid_el0":"=r"(dczid));
	if(!(dczid&16U)){
		size_t block=4U<<(dczid&15U);
		if(check(block<=4096,"DC ZVA block fits the owned NC shared mapping")){
			uint8_t*zero=(uint8_t*)(((uintptr_t)data+16383U)&~(uintptr_t)(block-1));
			fill_bytes(zero,0xa5,block);
			__asm__ volatile("dc zva,%0\n\tdsb ish"::"r"(zero):"memory");
			valid=true;
			for(size_t i=0;i<block;i++)valid=valid&&zero[i]==0;
			check(valid,"EL0 DC ZVA zeroes NC shared backing without an alignment fault");
		}
	}else printf("SKIP: EL0 DC ZVA prohibited by DCZID=0x%llx\n",(unsigned long long)dczid);
#endif
}

static void executable_cycles(const gui_window_create_options*options){
#ifdef __aarch64__
	bool valid=true;
	unsigned completed=0;
	for(unsigned cycle=0;cycle<64&&valid;cycle++){
		gui_window_client client;
		gui_window_client_init(&client);
		valid=!gui_window_client_open(&client,0)&&
			!gui_window_client_create(&client,options,NULL)&&!gui_window_client_map(&client);
		if(valid)memset(gui_window_client_pixels(&client),0xa5,32768);
		if(client.created)gui_window_client_destroy(&client);
		gui_window_client_close(&client);
		if(!valid)break;
		void*code=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(code==MAP_FAILED){valid=false;break;}
		uint32_t instructions[]={0x52800000U|((cycle+1U)<<5),0xd65f03c0U};
		memcpy(code,instructions,sizeof(instructions));
		valid=!mprotect(code,4096,PROT_READ|PROT_EXEC)&&((unsigned(*)(void))code)()==cycle+1U;
		if(valid)completed++;
		munmap(code,4096);
	}
	check(valid&&completed==64,"EL0 executes 64 generations after freeing NC shared buffers");
	printf("EL0 NC-to-exec generations: %u\n",completed);
#else
	(void)options;
#endif
}

int gui_uncached_selftest(void){
	gui_window_client client;
	gui_window_create_options options={.flags=WINDOW_CREATE_UNCACHED,
		.id=WINDOW_UAPI_ID_AUTO,.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=256,.height=32,.format=WINDOW_FORMAT_BGRA8888,.opacity=255};
	void*readonly=NULL,*cached=NULL;
	int cached_fd=-1;
	Dl_info symbol={0};
	gui_window_client_init(&client);
	passed=failed=0;
	if(dladdr(lodepng_info_cleanup,&symbol))printf("lodepng_info_cleanup=%p base=%p file=%s\n",
		(void*)lodepng_info_cleanup,symbol.dli_fbase,symbol.dli_fname);
	if(!check(!gui_window_client_open(&client,0)&&
		!gui_window_client_create(&client,&options,NULL)&&!gui_window_client_map(&client),
		"map an actual NC window buffer received over IPC"))goto done;
	if(!check(!ipcbus_shm_map(&client.buffer,false,&readonly),
		"map the IPC shared buffer a second time read-only"))goto done;
	access_tests(gui_window_client_pixels(&client),readonly);
	cached_fd=ipcbus_shm_create("snapshot-test",32768,&cached);
	if(check(cached_fd>=0,"allocate ordinary cached snapshot reply backing")){
		memcpy(cached,readonly,32768);
		check(!memcmp(cached,readonly,32768),"copy NC pixels into cached screenshot backing");
		unsigned char*png=NULL;
		size_t size=0;
		check(!lodepng_encode32(&png,&size,cached,256,32)&&size>0,
			"encode and clean up PNG state from cached snapshot pixels");
		free(png);
	}
done:
	if(cached){ipcbus_shm_ref ref={.fd=cached_fd,.size=32768};ipcbus_shm_unmap(&ref,cached);}
	if(cached_fd>=0)close(cached_fd);
	if(readonly)ipcbus_shm_unmap(&client.buffer,readonly);
	if(client.created)gui_window_client_destroy(&client);
	gui_window_client_close(&client);
	if(!failed)executable_cycles(&options);
	printf("gui-uncached-selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
