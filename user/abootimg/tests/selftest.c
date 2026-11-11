/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../abootimg-image.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define TEST_IMAGE "/tmp/abootimg-test.img"
#define TEST_KERNEL "/tmp/abootimg-test-kernel"
#define TEST_INITRD "/tmp/abootimg-test-initrd"
#define TEST_SECOND "/tmp/abootimg-test-second"
#define TEST_DTBO "/tmp/abootimg-test-dtbo"
#define TEST_DTB "/tmp/abootimg-test-dtb"

static unsigned failures;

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
	image.dtb_address=0x40000000ULL;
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
		loaded.dtb_address==0x40000000ULL,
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

int main(void){
	test_roundtrip();
	test_version_two();
	test_files();
	test_update_sections();
	test_extract_paths();
	test_update_budget();
	test_rejects();
	test_validate();
	unlink(TEST_IMAGE),unlink(TEST_KERNEL),unlink(TEST_INITRD);
	unlink(TEST_SECOND),unlink(TEST_DTBO),unlink(TEST_DTB);
	if(failures){
		printf("abootimg selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("abootimg selftest: all checks passed\n");
	return 0;
}
