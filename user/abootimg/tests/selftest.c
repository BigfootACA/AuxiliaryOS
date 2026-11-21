/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../abootimg-image.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

#ifdef ABOOTIMG_HOST_ALLOC_LIMIT
#include<dirent.h>
#include<limits.h>
#define SCRATCH "./"
static size_t allocation_limit=SIZE_MAX;
static size_t refused_allocations;
static size_t live_allocations;
extern void*__real_malloc(size_t);
extern void*__real_calloc(size_t,size_t);
extern void __real_free(void*);

void*__wrap_malloc(size_t size){
	void*pointer;
	if(size<=allocation_limit){
		pointer=__real_malloc(size);
		if(pointer)live_allocations++;
		return pointer;
	}
	refused_allocations++;
	errno=ENOMEM;
	return NULL;
}

void*__wrap_calloc(size_t count,size_t size){
	void*pointer;
	if(!count||size<=allocation_limit/count){
		pointer=__real_calloc(count,size);
		if(pointer)live_allocations++;
		return pointer;
	}
	refused_allocations++;
	errno=ENOMEM;
	return NULL;
}

void __wrap_free(void*pointer){
	if(pointer)live_allocations--;
	__real_free(pointer);
}

static unsigned open_fds(void){
	DIR*directory=opendir("/proc/self/fd");
	struct dirent*entry;
	unsigned count=0;
	if(!directory)return UINT_MAX;
	while((entry=readdir(directory)))
		if(strcmp(entry->d_name,".")&&strcmp(entry->d_name,".."))count++;
	closedir(directory);
	return count-1;
}
#else
#define SCRATCH "/tmp/"
#endif
#define TEST_IMAGE SCRATCH "abootimg-test.img"
#define TEST_KERNEL SCRATCH "abootimg-test-kernel"
#define TEST_INITRD SCRATCH "abootimg-test-initrd"
#define TEST_SECOND SCRATCH "abootimg-test-second"
#define TEST_DTBO SCRATCH "abootimg-test-dtbo"
#define TEST_DTB SCRATCH "abootimg-test-dtb"

#define MODERN_DIR SCRATCH "abootimg-modern-test"
#define MODERN_HEADER_DIR SCRATCH "abootimg-modern-header-test"
#define MODERN_OUTPUT SCRATCH "abootimg-modern-test.img"

static unsigned failures;

static void put32(uint8_t*bytes,uint32_t value){
	for(unsigned i=0;i<4;i++)bytes[i]=(uint8_t)(value>>(i*8));
}

static bool write_bytes(const char*path,const void*data,size_t size){
	FILE*file=fopen(path,"wb");
	if(!file)return false;
	bool ok=fwrite(data,1,size,file)==size;
	return fclose(file)==0&&ok;
}

#ifdef ABOOTIMG_HOST_ALLOC_LIMIT
static bool resize_file(const char*path,off_t size){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	if(fd<0)return false;
	bool ok=ftruncate(fd,size)==0;
	return close(fd)==0&&ok;
}
#endif

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void section_set(abootimg_section*section,const char*text){
	abootimg_section_clear(section);
	section->size=strlen(text);
	if(section->size&&(section->data=malloc(section->size)))
		memcpy(section->data,text,section->size);
}

static bool section_is(const abootimg_section*section,const char*text){
	return section->size==strlen(text)&&
		(!section->size||!memcmp(section->data,text,section->size));
}

static void test_roundtrip(void){
	abootimg_image image,loaded;
	void*data=NULL;
	size_t size=0;
	char error[128]="";
	abootimg_image_init(&image);
	image.page_size=2048;
	strlcpy(image.name,"auxiliary",sizeof(image.name));
	strlcpy(image.cmdline,"console=ttyAMA0 root=/dev/ram0",sizeof(image.cmdline));
	image.kernel_address=0x80000,image.ramdisk_address=0x1000000;
	image.second_address=0x2000000,image.tags_address=0x3000000;
	image.os_version=0x12345678;
	section_set(&image.kernel,"kernel payload");
	section_set(&image.ramdisk,"ramdisk payload");
	section_set(&image.second,"second payload");
	check(abootimg_image_build(&image,&data,&size,error,sizeof(error))==0,
		"a version 0 boot image builds");
	check(size==abootimg_total_size(&image)&&size>=image.page_size*4,
		"the built image covers every page-aligned section");
	abootimg_image_init(&loaded);
	check(abootimg_image_load(data,size,&loaded,error,sizeof(error))==0,
		"the built image loads back");
	check(loaded.header_version==0&&loaded.page_size==2048&&
		loaded.kernel_address==0x80000&&loaded.ramdisk_address==0x1000000&&
		loaded.second_address==0x2000000&&loaded.tags_address==0x3000000&&
		loaded.os_version==0x12345678,
		"header fields survive the round trip");
	check(!strcmp(loaded.name,"auxiliary")&&
		!strcmp(loaded.cmdline,"console=ttyAMA0 root=/dev/ram0"),
		"name and command line survive the round trip");
	check(section_is(&loaded.kernel,"kernel payload")&&
		section_is(&loaded.ramdisk,"ramdisk payload")&&
		section_is(&loaded.second,"second payload"),
		"kernel, ramdisk and second stage survive the round trip");
	abootimg_image_free(&loaded);
	abootimg_image_free(&image);
	free(data);
}

static void test_version_two(void){
	abootimg_image image,loaded;
	void*data=NULL;
	size_t size=0;
	char error[128]="";
	abootimg_image_init(&image);
	image.header_version=2;
	image.page_size=4096;
	image.dtb_address=0x140000000ULL;
	section_set(&image.kernel,"kernel v2");
	section_set(&image.ramdisk,"initrd v2");
	section_set(&image.recovery_dtbo,"dtbo v2");
	section_set(&image.dtb,"dtb v2");
	check(abootimg_image_build(&image,&data,&size,error,sizeof(error))==0,
		"a version 2 boot image builds with a DTBO and a DTB");
	abootimg_image_init(&loaded);
	check(abootimg_image_load(data,size,&loaded,error,sizeof(error))==0,
		"the version 2 image loads back");
	check(loaded.header_version==2&&loaded.page_size==4096&&
		loaded.dtb_address==0x140000000ULL,
		"version 2 header fields survive the round trip");
	check(section_is(&loaded.recovery_dtbo,"dtbo v2")&&
		section_is(&loaded.dtb,"dtb v2"),
		"the DTBO and the DTB survive the round trip");
	check(loaded.recovery_dtbo_offset>=image.page_size&&
		loaded.recovery_dtbo_offset%image.page_size==0,
		"the DTBO offset is page aligned");
	abootimg_image_free(&loaded);
	abootimg_image_free(&image);
	free(data);
}

static bool write_fixture(const char*path,const char*text){
	FILE*file=fopen(path,"wb");
	if(!file)return false;
	bool ok=fwrite(text,1,strlen(text),file)==strlen(text);
	if(fclose(file)<0)ok=false;
	return ok;
}

static bool read_fixture(const char*path,char*text,size_t capacity){
	FILE*file=fopen(path,"rb");
	if(!file)return false;
	size_t count=fread(text,1,capacity-1,file);
	fclose(file);
	text[count]=0;
	return true;
}

static void test_files(void){
	abootimg_image image,loaded;
	char text[64];
	char error[128]="";
	abootimg_image_init(&image);
	image.page_size=2048;
	strlcpy(image.name,"files",sizeof(image.name));
	strlcpy(image.cmdline,"console=ttyS0",sizeof(image.cmdline));
	check(write_fixture(TEST_KERNEL,"file kernel")&&
		write_fixture(TEST_INITRD,"file initrd"),
		"section fixtures are written");
	check(abootimg_section_load(&image.kernel,TEST_KERNEL,error,sizeof(error))==0&&
		abootimg_section_load(&image.ramdisk,TEST_INITRD,error,sizeof(error))==0,
		"sections load from files");
	check(abootimg_image_save_file(TEST_IMAGE,&image,error,sizeof(error))==0,
		"the boot image is saved to a file");
	abootimg_image_init(&loaded);
	check(abootimg_image_load_file(TEST_IMAGE,&loaded,error,sizeof(error))==0,
		"the saved boot image loads from its file");
	check(section_is(&loaded.kernel,"file kernel")&&
		section_is(&loaded.ramdisk,"file initrd"),
		"file-backed sections survive the round trip");
	unlink(TEST_IMAGE),unlink(TEST_KERNEL),unlink(TEST_INITRD);
	check(abootimg_image_extract(&loaded,TEST_KERNEL,TEST_INITRD,NULL,NULL,NULL,
		error,sizeof(error))==0,
		"sections extract from the loaded image");
	check(read_fixture(TEST_KERNEL,text,sizeof(text))&&!strcmp(text,"file kernel"),
		"the extracted kernel matches");
	check(read_fixture(TEST_INITRD,text,sizeof(text))&&!strcmp(text,"file initrd"),
		"the extracted ramdisk matches");
	unlink(TEST_KERNEL),unlink(TEST_INITRD);
	check(abootimg_image_extract(&loaded,NULL,NULL,NULL,NULL,NULL,error,
		sizeof(error))<0,
		"extracting without a destination fails");
	abootimg_image_free(&loaded);
	abootimg_image_free(&image);
}

static void test_update_sections(void){
	abootimg_image image;
	char error[128]="";
	abootimg_image_init(&image);
	section_set(&image.kernel,"old kernel");
	section_set(&image.ramdisk,"old ramdisk");
	section_set(&image.second,"old second");
	section_set(&image.recovery_dtbo,"old dtbo");
	section_set(&image.dtb,"old dtb");
	check(write_fixture(TEST_KERNEL,"new kernel"),"write update kernel");
	check(abootimg_image_update_sections(&image,TEST_KERNEL,"","","","",
		error,sizeof(error))==0&&section_is(&image.kernel,"new kernel")&&
		section_is(&image.ramdisk,"old ramdisk")&&
		section_is(&image.second,"old second")&&
		section_is(&image.recovery_dtbo,"old dtbo")&&
		section_is(&image.dtb,"old dtb"),
		"updating the kernel preserves all unspecified sections");
	check(abootimg_image_update_sections(&image,TEST_KERNEL,
		"/nonexistent/abootimg-section","","","",error,sizeof(error))<0&&
		section_is(&image.kernel,"new kernel")&&
		section_is(&image.ramdisk,"old ramdisk"),
		"a failed update preserves the loaded image");
	check(write_fixture(TEST_KERNEL,"")&&
		abootimg_image_update_sections(&image,TEST_KERNEL,"","","","",
			error,sizeof(error))<0&&errno==EINVAL&&
		section_is(&image.kernel,"new kernel"),
		"an empty replacement kernel does not destroy the loaded kernel");
	abootimg_image_free(&image);
	abootimg_image_init(&image);
	check(abootimg_image_update_sections(&image,"","","","","",
		error,sizeof(error))<0&&errno==EINVAL&&!image.kernel.data,
		"a new image requires a kernel without changing its sections");
	abootimg_image_free(&image);
	unlink(TEST_KERNEL);
}

static void test_extract_paths(void){
	char path[64],small[4];
	check(abootimg_extract_path("/boot/boot.img","zImage",path,sizeof(path))==0&&
		!strcmp(path,"/boot/zImage"),"extract uses the image directory");
	check(abootimg_extract_path("boot.img","initrd.img",path,sizeof(path))==0&&
		!strcmp(path,"initrd.img"),"a relative image uses the current directory");
	check(abootimg_extract_path("/boot/boot.img","zImage",small,sizeof(small))<0&&
		errno==ENAMETOOLONG,"an oversized default extract path is rejected");
}

static void test_update_budget(void){
	abootimg_image image;
	char error[128]="";
	abootimg_image_init(&image);
	image.kernel.data=(uint8_t*)"k";
	image.kernel.size=ABOOTIMG_SECTION_MAX;
	image.ramdisk.data=(uint8_t*)"r";
	image.ramdisk.size=ABOOTIMG_SECTION_MAX;
	check(write_fixture(TEST_SECOND,"s"),"write budget fixture");
	check(abootimg_image_update_sections(&image,"","",TEST_SECOND,"","",
		error,sizeof(error))<0&&errno==EFBIG&&!image.second.data&&
		image.kernel.size==ABOOTIMG_SECTION_MAX&&
		image.ramdisk.size==ABOOTIMG_SECTION_MAX,
		"an update exceeding the aggregate budget leaves sections unchanged");
	image.kernel.data=NULL;
	image.ramdisk.data=NULL;
	abootimg_image_free(&image);
	unlink(TEST_SECOND);
}

#ifdef ABOOTIMG_HOST_ALLOC_LIMIT
static void test_update_preflight(void){
	abootimg_image image;
	char error[128]="";
	abootimg_image_init(&image);
	check(resize_file(TEST_KERNEL,ABOOTIMG_SECTION_MAX)&&
		resize_file(TEST_INITRD,ABOOTIMG_SECTION_MAX),
		"prepare over-budget update sections");
	allocation_limit=0;
	refused_allocations=0;
	check(abootimg_image_update_sections(&image,TEST_KERNEL,TEST_INITRD,"","","",
		error,sizeof(error))<0&&errno==EFBIG&&!refused_allocations&&
		!image.kernel.data&&!image.ramdisk.data,
		"section update sums all input sizes before loading");
	allocation_limit=SIZE_MAX;
	abootimg_image_free(&image);
	unlink(TEST_KERNEL),unlink(TEST_INITRD);
}
#endif

static void test_rejects(void){
	uint8_t header[ABOOTIMG_BASE_HEADER_SIZE];
	abootimg_image image;
	char error[128]="";
	memset(header,0,sizeof(header));
	memcpy(header,"ANDROID!",8);
	header[36]=0x00,header[37]=0x08,header[38]=0,header[39]=0;
	check(abootimg_image_load(header,sizeof(header)-1,&image,error,
		sizeof(error))<0,
		"an image shorter than its header is rejected");
	header[0]='X';
	check(abootimg_image_load(header,sizeof(header),&image,error,
		sizeof(error))<0,
		"a wrong magic is rejected");
	header[0]='A';
	header[36]=0x00,header[37]=0x09,header[38]=0,header[39]=0;
	check(abootimg_image_load(header,sizeof(header),&image,error,
		sizeof(error))<0,
		"a non power of two page size is rejected");
	header[36]=0x00,header[37]=0x08,header[38]=0,header[39]=0;
	header[40]=3;
	check(abootimg_image_load(header,sizeof(header),&image,error,
		sizeof(error))<0,
		"a boot header version above two is rejected");
	header[40]=0;
	header[8]=0x00,header[9]=0x10,header[10]=0,header[11]=0;
	check(abootimg_image_load(header,sizeof(header),&image,error,
		sizeof(error))<0,
		"a kernel that runs past the file is rejected");
#ifdef ABOOTIMG_HOST_ALLOC_LIMIT
	{
		abootimg_section section={0};
		FILE*file=fopen(TEST_IMAGE,"wb");
		bool opened=file&&!fclose(file);
		int descriptor=open(TEST_IMAGE,O_RDWR);
		opened=opened&&descriptor>=0&&!ftruncate(descriptor,
			ABOOTIMG_SECTION_MAX+1);
		if(descriptor>=0)close(descriptor);
		check(opened&&abootimg_section_load(&section,TEST_IMAGE,error,
			sizeof(error))<0&&errno==EFBIG,
			"an oversized section is refused before allocation");
		abootimg_section_clear(&section);
		descriptor=open(TEST_IMAGE,O_RDWR);
		opened=descriptor>=0&&!ftruncate(descriptor,ABOOTIMG_FILE_MAX+1);
		if(descriptor>=0)close(descriptor);
		check(opened&&abootimg_image_load_file(TEST_IMAGE,&image,error,
			sizeof(error))<0&&errno==EFBIG,
			"an oversized boot image is refused before allocation");
		unlink(TEST_IMAGE);
	}
#endif
}

static void test_validate(void){
	abootimg_image image;
	char error[128]="";
	abootimg_image_init(&image);
	check(abootimg_image_validate(&image,error,sizeof(error))<0,
		"an image without a kernel does not validate");
	section_set(&image.kernel,"kernel");
	check(abootimg_image_validate(&image,error,sizeof(error))==0,
		"an image with a kernel validates");
	image.page_size=3000;
	check(abootimg_image_validate(&image,error,sizeof(error))<0,
		"a page size that is not a power of two does not validate");
	image.page_size=2048;
	section_set(&image.dtb,"dtb");
	check(abootimg_image_validate(&image,error,sizeof(error))<0,
		"a DTB needs boot header version 2");
	abootimg_image_free(&image);
}

static void test_legacy_layout(void){
	struct {
		unsigned field,value;
		const char*message;
	} cases[]={
		{1644,0,"version 2 rejects zero header size"},
		{1644,1648,"version 2 rejects a version 1 header size"},
		{1636,0,"a nonempty recovery DTBO requires an explicit offset"},
		{1636,128,"recovery DTBO cannot overlap the boot header"},
		{1636,4096,"recovery DTBO cannot overlap the kernel"},
		{1636,8193,"a recovery DTBO offset must be page aligned"},
		{1632,0,"an absent recovery DTBO must have a zero offset"},
		{1648,8192,"a truncated DTB is rejected"},
	};
	uint8_t*bytes=calloc(1,16384);
	abootimg_image image;
	check(bytes!=NULL,"allocate the legacy fixture");
	if(!bytes)return;
	abootimg_image_init(&image);
	for(size_t i=0;i<sizeof(cases)/sizeof(*cases);i++){
		memset(bytes,0,16384);
		memcpy(bytes,"ANDROID!",8);
		put32(bytes+8,4),put32(bytes+36,4096),put32(bytes+40,2);
		put32(bytes+1632,4),put32(bytes+1636,8192);
		put32(bytes+1644,1660),put32(bytes+1648,4);
		put32(bytes+cases[i].field,cases[i].value);
		check(abootimg_image_load(bytes,16384,&image,NULL,0)<0&&errno==EINVAL,
			cases[i].message);
	}
	put32(bytes+1648,4);
	check(abootimg_image_load(bytes,8194,&image,NULL,0)<0&&errno==EINVAL,
		"a truncated recovery DTBO is rejected");
	check(abootimg_image_load(bytes,16383,&image,NULL,0)<0&&errno==EINVAL,
		"a truncated final DTB page is rejected");
	put32(bytes+40,0),put32(bytes+1632,0),put32(bytes+1636,0);
	put32(bytes+1644,0),put32(bytes+1648,0);
	check(abootimg_image_load(bytes,4100,&image,NULL,0)<0&&errno==EINVAL,
		"a version 0 image requires final page padding");
	abootimg_image_free(&image);
	free(bytes);
}

static void test_modern_headers(void){
	uint8_t*bytes=calloc(1,8192);
	check(bytes!=NULL,"allocate the modern header fixture");
	if(!bytes)return;
	check(mkdir(MODERN_HEADER_DIR,0700)==0,"create the modern header directory");
	memcpy(bytes,"ANDROID!",8),put32(bytes+20,1580),put32(bytes+40,3);
	check(write_bytes(TEST_IMAGE,bytes,4096)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_HEADER_DIR)==0,
		"a version 3 boot header fits one page");
	unlink(MODERN_HEADER_DIR "/header"),unlink(MODERN_HEADER_DIR "/kernel");
	unlink(MODERN_HEADER_DIR "/ramdisk");
	put32(bytes+20,1580),put32(bytes+40,4);
	check(write_bytes(TEST_IMAGE,bytes,4096)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_HEADER_DIR)==EINVAL,
		"a version 4 boot image rejects a version 3 header size");
	put32(bytes+20,1584);
	check(write_bytes(TEST_IMAGE,bytes,1583)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_HEADER_DIR)==EINVAL,
		"a truncated version 4 boot header is rejected");
	put32(bytes+40,2);
	check(write_bytes(TEST_IMAGE,bytes,4096)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_HEADER_DIR)==ENOTSUP,
		"an unsupported boot header version is rejected");
	memset(bytes,0,8192),memcpy(bytes,"VNDRBOOT",8);
	put32(bytes+8,3),put32(bytes+12,4096),put32(bytes+2096,2112);
	check(write_bytes(TEST_IMAGE,bytes,4096)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_HEADER_DIR)==0,
		"a version 3 vendor boot header fits one page");
	unlink(MODERN_HEADER_DIR "/header"),unlink(MODERN_HEADER_DIR "/ramdisk");
	unlink(MODERN_HEADER_DIR "/dtb");
	put32(bytes+12,3000);
	check(write_bytes(TEST_IMAGE,bytes,4096)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_HEADER_DIR)==EINVAL,
		"a vendor boot rejects a non power of two page size");
	put32(bytes+12,4096),put32(bytes+2096,2128);
	check(write_bytes(TEST_IMAGE,bytes,4096)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_HEADER_DIR)==EINVAL,
		"a version 3 vendor boot rejects a version 4 header size");
	put32(bytes+8,4);
	check(write_bytes(TEST_IMAGE,bytes,2127)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_HEADER_DIR)==EINVAL,
		"a truncated version 4 vendor header is rejected");
	put32(bytes+2096,2132);
	check(write_bytes(TEST_IMAGE,bytes,4096)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_HEADER_DIR)==EINVAL,
		"a vendor boot rejects an oversized header field");
	rmdir(MODERN_HEADER_DIR),unlink(TEST_IMAGE);
	free(bytes);
}

static void test_vendor_table(void){
	static const char ramdisk[]="abcdefghijkl";
	uint8_t*bytes=calloc(1,12288);
	check(bytes!=NULL,"allocate the vendor fixture");
	if(!bytes)return;
	memcpy(bytes,"VNDRBOOT",8);
	put32(bytes+8,4),put32(bytes+12,4096),put32(bytes+24,12);
	put32(bytes+2096,2128),put32(bytes+2112,216);
	put32(bytes+2116,2),put32(bytes+2120,108);
	memcpy(bytes+4096,ramdisk,12);
	put32(bytes+8192,4),put32(bytes+8200,1);
	put32(bytes+8192+108,8),put32(bytes+8192+112,4),put32(bytes+8192+116,1);
	check(mkdir(MODERN_DIR,0700)==0&&write_bytes(TEST_IMAGE,bytes,12288),
		"create a two-fragment vendor boot image");
	check(abootimg_modern_unpack(TEST_IMAGE,MODERN_DIR)==0&&
		abootimg_modern_repack(MODERN_DIR,MODERN_OUTPUT)==0,
		"unchanged vendor ramdisk and table repack");
	check(write_bytes(MODERN_OUTPUT,"keep",4)&&
		write_bytes(MODERN_DIR "/ramdisk","abcdefghijkl+",13)&&
		abootimg_modern_repack(MODERN_DIR,MODERN_OUTPUT)==EINVAL,
		"vendor repack rejects an enlarged ramdisk with a stale table");
	char marker[8];
	check(read_fixture(MODERN_OUTPUT,marker,sizeof(marker))&&!strcmp(marker,"keep"),
		"vendor repack failure preserves the output file");
	check(write_bytes(MODERN_DIR "/ramdisk","bacdefghijkl",12)&&
		abootimg_modern_repack(MODERN_DIR,MODERN_OUTPUT)==EINVAL,
		"vendor repack rejects a changed payload with the old table");
	check(write_bytes(MODERN_DIR "/ramdisk",ramdisk,12),
		"restore the original vendor ramdisk");
	uint8_t split[216];
	memcpy(split,bytes+8192,sizeof(split));
	put32(split,6),put32(split+4,0),put32(split+108,6),put32(split+112,6);
	check(write_bytes(MODERN_DIR "/ramdisk-table",split,sizeof(split))&&
		abootimg_modern_repack(MODERN_DIR,MODERN_OUTPUT)==EINVAL,
		"vendor repack rejects a new split with the old layout");
	check(write_bytes(MODERN_DIR "/ramdisk-table",bytes+8192,216),
		"restore the original vendor table");
	put32(bytes+8192+112,3);
	check(write_bytes(TEST_IMAGE,bytes,12288)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_DIR)==EINVAL,
		"vendor unpack rejects overlapping ramdisk fragments");
	put32(bytes+8192+112,5);
	{
#ifdef ABOOTIMG_HOST_ALLOC_LIMIT
		size_t allocations=live_allocations;
		unsigned fds=open_fds();
#endif
		check(write_bytes(TEST_IMAGE,bytes,12288)&&
			abootimg_modern_unpack(TEST_IMAGE,MODERN_DIR)==EINVAL,
			"vendor unpack rejects a gap between ramdisk fragments");
#ifdef ABOOTIMG_HOST_ALLOC_LIMIT
		check(live_allocations==allocations&&open_fds()==fds,
			"a rejected vendor table releases its resources");
#endif
	}
	put32(bytes+8192+112,4),put32(bytes+8192,13);
	check(write_bytes(TEST_IMAGE,bytes,12288)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_DIR)==EINVAL,
		"vendor unpack rejects a ramdisk fragment past the payload");
	put32(bytes+8192,4),put32(bytes+2116,3);
	check(write_bytes(TEST_IMAGE,bytes,12288)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_DIR)==EINVAL,
		"vendor unpack rejects a table row count mismatch");
	put32(bytes+2116,2);
	put32(bytes+8192+112,4),put32(bytes+2120,107);
	check(write_bytes(TEST_IMAGE,bytes,12288)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_DIR)==EINVAL,
		"vendor unpack rejects a short table stride");
	put32(bytes+2120,108);
	check(write_bytes(TEST_IMAGE,bytes,8192+215)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_DIR)==EINVAL,
		"vendor unpack rejects a truncated ramdisk table");
	put32(bytes+2112,108),put32(bytes+2116,1),put32(bytes+8192,12);
	check(write_bytes(TEST_IMAGE,bytes,12288)&&
		abootimg_modern_unpack(TEST_IMAGE,MODERN_DIR)==0&&
		unlink(MODERN_DIR "/ramdisk-layout.sha256")==0&&
		abootimg_modern_repack(MODERN_DIR,MODERN_OUTPUT)==0,
		"a legacy extraction with one complete fragment remains repackable");
	free(bytes);
	unlink(MODERN_DIR "/header"),unlink(MODERN_DIR "/ramdisk");
	unlink(MODERN_DIR "/dtb"),unlink(MODERN_DIR "/ramdisk-table");
	unlink(MODERN_DIR "/bootconfig"),unlink(MODERN_DIR "/ramdisk-layout.sha256");
	rmdir(MODERN_DIR),unlink(MODERN_OUTPUT),unlink(TEST_IMAGE);
}

#ifdef ABOOTIMG_HOST_ALLOC_LIMIT
static void test_peak_memory(void){
	static uint8_t header[4096];
	const size_t section=6*1024*1024;
	abootimg_image image;
	void*output=NULL;
	size_t length=0;
	abootimg_image_init(&image);
	memcpy(header,"ANDROID!",8);
	put32(header+20,1584),put32(header+40,4);
	check(mkdir(MODERN_DIR,0700)==0&&
		write_bytes(MODERN_DIR "/header",header,sizeof(header))&&
		resize_file(MODERN_DIR "/kernel",section)&&
		resize_file(MODERN_DIR "/ramdisk",section)&&
		resize_file(MODERN_DIR "/signature",0),"prepare the boot repack fixture");
	allocation_limit=section+4096;
	refused_allocations=0;
	check(abootimg_modern_repack(MODERN_DIR,MODERN_OUTPUT)==0&&!refused_allocations,
		"modern repack needs no full-image allocation");
	allocation_limit=SIZE_MAX;
	check(resize_file(MODERN_DIR "/kernel",ABOOTIMG_SECTION_MAX)&&
		resize_file(MODERN_DIR "/ramdisk",ABOOTIMG_SECTION_MAX)&&
		resize_file(MODERN_DIR "/signature",ABOOTIMG_SECTION_MAX),
		"prepare over-budget sparse section files");
	allocation_limit=section+4096;
	refused_allocations=0;
	check(abootimg_modern_repack(MODERN_DIR,MODERN_OUTPUT)==EFBIG&&!refused_allocations,
		"modern repack rejects the aggregate size before allocating payloads");
	unlink(MODERN_DIR "/header"),unlink(MODERN_DIR "/kernel");
	unlink(MODERN_DIR "/ramdisk"),unlink(MODERN_DIR "/signature");
	rmdir(MODERN_DIR),unlink(MODERN_OUTPUT);
	memset(header,0,sizeof(header));
	memcpy(header,"ANDROID!",8);
	put32(header+8,section),put32(header+16,section),put32(header+36,4096);
	check(write_bytes(TEST_IMAGE,header,sizeof(header))&&
		truncate(TEST_IMAGE,4096+2*section)==0,"prepare the file-backed legacy fixture");
	refused_allocations=0;
	check(abootimg_image_load_file(TEST_IMAGE,&image,NULL,0)==0&&!refused_allocations&&
		image.kernel.size==section&&image.ramdisk.size==section,
		"legacy file load allocates sections without a duplicate full input");
	abootimg_image_free(&image),unlink(TEST_IMAGE);
	image.kernel=(abootimg_section){header,ABOOTIMG_SECTION_MAX};
	image.ramdisk=(abootimg_section){header,ABOOTIMG_SECTION_MAX};
	refused_allocations=0;
	check(abootimg_image_build(&image,&output,&length,NULL,0)<0&&errno==EFBIG&&
		!output&&!length&&!refused_allocations,
		"legacy build enforces the aggregate budget before allocation");
	free(output);
	allocation_limit=SIZE_MAX;
}
#endif

int main(void){
	test_roundtrip();
	test_version_two();
	test_files();
	test_update_sections();
	test_extract_paths();
	test_update_budget();
	test_rejects();
	test_validate();
	test_legacy_layout();
	test_modern_headers();
	test_vendor_table();
#ifdef ABOOTIMG_HOST_ALLOC_LIMIT
	test_update_preflight();
	test_peak_memory();
	check(live_allocations==0,"every test allocation is released");
#endif
	unlink(TEST_IMAGE),unlink(TEST_KERNEL),unlink(TEST_INITRD);
	unlink(TEST_SECOND),unlink(TEST_DTBO),unlink(TEST_DTB);
	if(failures){
		printf("abootimg selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("abootimg selftest: all checks passed\n");
	return 0;
}
