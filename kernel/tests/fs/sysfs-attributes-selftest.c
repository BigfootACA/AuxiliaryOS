/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "sysfs-attributes-test"
#include<defines.h>
#include<kernel/fs/sysfs.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<string.h>
#include<errno.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

typedef struct attribute_context{
	const sysfs_attribute*attribute;
	bool overflow;
	int nested;
}attribute_context;

static const char contents[]="sysfs-data\n";

static int size(void*context,size_t*length){
	(void)context;
	*length=sizeof(contents)-1;
	return 0;
}

static int read(void*context,uint64_t offset,void*buffer,size_t length,size_t*done){
	attribute_context*state=context;
	state->nested=sysfs_unregister_attribute(state->attribute);
	if(state->overflow){
		*done=length+1;
		return 0;
	}
	*done=offset<sizeof(contents)-1?MIN(length,sizeof(contents)-1-(size_t)offset):0;
	if(*done)memcpy(buffer,contents+(size_t)offset,*done);
	return 0;
}

static int selftest(void){
	passed=failed=0;
	attribute_context context={0};
	sysfs_attribute attribute={.path="/kernel/selftest_attr",.context=&context,.read=read,.get_size=size};
	context.attribute=&attribute;
	file*opened=NULL,*alias=NULL,*directory=NULL;
	bool registered=false;
	if(!check(!sysfs_register_attribute(&attribute),"publish an owner-provided read-only attribute"))goto done;
	registered=true;
	check(sysfs_register_attribute(&attribute)==EEXIST,"duplicate publication cannot replace an owner");
	sysfs_attribute invalid=attribute;
	invalid.path="/kernel/not-a-directory/value";
	check(sysfs_register_attribute(&invalid)==ENOENT,"unknown parent directories cannot create hidden attributes");
	invalid.path="//invalid";
	check(sysfs_register_attribute(&invalid)==EINVAL,"attribute paths are canonical filesystem paths");
	invalid.path="/kernel/invalid-mode";
	invalid.mode=0644;
	check(sysfs_register_attribute(&invalid)==EINVAL,"a read-only attribute cannot advertise write permission");
	if(!check(!file_open(NULL,&opened,"/sys/kernel/selftest_attr",FILE_READ),"open the attribute through the mounted sysfs filesystem"))goto done;
	size_t length=0;
	check(!file_get_size(opened,&length)&&length==sizeof(contents)-1,"owner metadata supplies the binary file length");
	char buffer[16]={0};
	size_t copied=0;
	check(!file_read(opened,buffer,3,&copied)&&copied==3&&!memcmp(buffer,"sys",3),"read actual callback bytes and advance its cursor");
	check(context.nested==EBUSY,"callbacks run outside registry locks while their owner remains pinned");
	off_t before=0,after=0;
	file_get_pos(opened,&before);
	check(!file_pread(opened,0,buffer,2)&&!memcmp(buffer,"sy",2),"pread accesses an independent explicit offset");
	file_get_pos(opened,&after);
	check(before==after,"pread leaves the open file description's cursor unchanged");
	context.overflow=true;
	check(file_read(opened,buffer,4,&copied)==EOVERFLOW&&!copied,"an invalid callback byte count cannot escape its output bound");
	file_get_pos(opened,&after);
	check(after==before,"a refused callback does not advance the cursor");
	context.overflow=false;
	check(!file_open(NULL,&alias,"/sys/kernel/selftest_attr",FILE_READ),"a second open independently pins the same attribute");
	check(sysfs_unregister_attribute(&attribute)==EBUSY,"open references prevent owner storage from being unregistered");
	if(!file_open(NULL,&directory,"/sys/kernel",FILE_READ|FILE_DIR)){
		bool found=false;
		for(size_t index=0;index<64;index++){
			char name[FILE_NAME_MAX];
			if(file_readdir(directory,index,name,sizeof(name)))break;
			if(!strcmp(name,"selftest_attr"))found=true;
		}
		check(found,"normal directory enumeration includes registered attributes");
	}else check(false,"open the sysfs attribute parent directory");
	if(alias)file_unref(alias),alias=NULL;
	check(sysfs_unregister_attribute(&attribute)==EBUSY,"closing one reader preserves the remaining owner's pin");
	file_unref(opened);
	opened=NULL;
	if(!check(!sysfs_unregister_attribute(&attribute),"the owner can unregister after the last close"))goto done;
	registered=false;
	check(file_open(NULL,&opened,"/sys/kernel/selftest_attr",FILE_READ)==ENOENT&&!opened,"unregistration removes future lookup visibility");
done:
	if(directory)file_unref(directory);
	if(alias)file_unref(alias);
	if(opened)file_unref(opened);
	if(registered)(void)sysfs_unregister_attribute(&attribute);
	log_info("sysfs attribute self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(sysfs_attributes,"sysfs-attributes","Read-only sysfs owner references, callbacks and bounds",selftest,SELFTEST_DEFAULT);
