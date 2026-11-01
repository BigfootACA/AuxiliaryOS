/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "sysfs-attributes-test"
#include<defines.h>
#include<kernel/fs/sysfs.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<stdio.h>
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
	state->nested=sysfs_register_attribute(state->attribute);
	if(state->overflow){
		*done=length+1;
		return 0;
	}
	*done=offset<sizeof(contents)-1?MIN(length,sizeof(contents)-1-(size_t)offset):0;
	if(*done)memcpy(buffer,contents+(size_t)offset,*done);
	return 0;
}

static char stored[16];
static size_t stored_length;

static int store(void*context,const void*buffer,size_t length){
	(void)context;
	if(length>sizeof(stored))return EINVAL;
	memcpy(stored,buffer,length);
	stored_length=length;
	return 0;
}

static void writable_checks(void){
	attribute_context context={0};
	sysfs_attribute attribute={
		.path="/kernel/selftest_store",.mode=0644,.context=&context,
		.read=read,.get_size=size,.write=store,
	};
	file*opened=NULL;
	size_t written=0;
	context.attribute=&attribute;
	stored_length=0;
	if(!check(!sysfs_register_attribute(&attribute),"an attribute with a store callback may advertise write permission"))return;
	if(check(!file_open(NULL,&opened,"/sys/kernel/selftest_store",FILE_READ|FILE_WRITE),"a writable attribute opens for writing")){
		check(!file_truncate(opened,0),"truncation of a writable attribute is accepted and ignored");
		check(
			!file_write(opened,"42\n",3,&written)&&written==3&&stored_length==3&&!memcmp(stored,"42\n",3),
			"a write reaches the store callback whole"
		);
		stored_length=0;
		check(!file_write(opened,"",0,&written)&&!written&&!stored_length,
		      "a zero-length store does not invoke the callback");
		check(file_write(opened,NULL,1,&written)==EINVAL&&!written,
		      "a NULL store buffer is refused before the callback");
		file_unref(opened);
		opened=NULL;
	}
	check(sysfs_register_attribute(&attribute)==EEXIST,"a writable attribute is still published once");
	(void)sysfs_unregister_attribute(&attribute);
}

static size_t count_entry(const char *path, const char *wanted)
{
	file *directory = NULL;
	size_t found = 0;

	if (file_open(NULL, &directory, path, FILE_READ | FILE_DIR))
		return SIZE_MAX;
	for (size_t index = 0; index < 256; index++) {
		char name[FILE_NAME_MAX];

		if (file_readdir(directory, index, name, sizeof(name)))
			break;
		found += !strcmp(name, wanted);
	}
	file_unref(directory);
	return found;
}

static int empty_read(void*context,uint64_t offset,void*buffer,size_t length,size_t*done){
	(void)context,(void)offset,(void)buffer,(void)length;
	*done=0;
	return 0;
}

typedef struct registration_race{
	unsigned id;
	unsigned iterations;
	int result;
	char path[96];
}registration_race;

static int registration_race_worker(void*context){
	registration_race*race=context;
	sysfs_attribute attribute={
		.read=empty_read,
	};
	for(unsigned i=0;i<race->iterations;i++){
		snprintf(race->path,sizeof(race->path),"/kernel/selftest_race_%u_%u",race->id,i);
		attribute.path=race->path;
		race->result=sysfs_register_attribute(&attribute);
		if(race->result)return race->result;
		race->result=sysfs_unregister_attribute(&attribute);
		if(race->result)return race->result;
	}
	return 0;
}

static void registration_race_checks(void){
	registration_race races[4]={0};
	task*workers[ARRAY_SIZE(races)]={NULL};
	bool started[ARRAY_SIZE(races)]={false};
	int code=0;
	for(size_t i=0;i<ARRAY_SIZE(races);i++){
		races[i].id=(unsigned)i;
		races[i].iterations=256;
		workers[i]=task_create_kernel_ex(
			"sysfs-registration-race",registration_race_worker,&races[i],
			TASK_PRIORITY_DEFAULT,false
		);
		if(check(workers[i]&&task_start(workers[i])==0,
			"start a concurrent sysfs registration worker"))
			started[i]=true;
	}
	for(size_t i=0;i<ARRAY_SIZE(workers);i++){
		if(started[i])
			check(task_join(workers[i],&code)==0&&!code&&!races[i].result,
				"concurrent registration and retirement stay consistent");
		else if(workers[i])
			task_free(workers[i]);
	}
}

static void stale_metadata_checks(void){
	sysfs_attribute attribute={
		.path="/kernel/selftest_stale",.read=empty_read,
	};
	sysfs_attribute replacement={
		.path="/kernel/selftest_reused",.read=empty_read,
	};
	file*opened=NULL;
	if(!check(sysfs_register_attribute(&attribute)==0,
		"publish the metadata lifetime fixture"))return;
	if(!check(file_open(NULL,&opened,"/sys/kernel/selftest_stale",FILE_READ)==0,
		"pin an attribute across retirement")){
		(void)sysfs_unregister_attribute(&attribute);
		return;
	}
	check(sysfs_unregister_attribute(&attribute)==0,
		"retire the pinned attribute");
	attribute.path=replacement.path;
	if(check(sysfs_register_attribute(&replacement)==0,
		"retired metadata cannot shadow a republished owner"))
		check(sysfs_unregister_attribute(&replacement)==0,
			"withdraw the replacement attribute");
	file_unref(opened);
}

static void group_checks(void){
	sysfs_attribute first={
		.path="/kernel/selftest_group_a",.read=empty_read,
	},second={
		.path="/kernel/selftest_group_b",.read=empty_read,
	};
	const sysfs_attribute*attributes[]={&first,&second};
	char byte=0;
	size_t copied=0;
	file*opened=NULL;
	check(!sysfs_register_attributes(attributes,ARRAY_SIZE(attributes)),
		"publish an attribute group in one operation");
	if(!file_open(NULL,&opened,"/sys/kernel/selftest_group_a",FILE_READ)){
		check(!sysfs_unregister_attributes(attributes,ARRAY_SIZE(attributes)),
			"group withdrawal retires an open member");
		check(file_read(opened,&byte,1,&copied)==ENODEV&&!copied,
			"a retired group member fences its open reader");
		file_unref(opened),opened=NULL;
	}else check(false,"open a member of a published attribute group");
	check(sysfs_unregister_attributes(attributes,ARRAY_SIZE(attributes))==ENOENT,
		"a retired group is no longer published");
	check(sysfs_register_attribute(&second)==0,"publish the second group member alone");
	check(sysfs_register_attributes(attributes,ARRAY_SIZE(attributes))==EEXIST,
		"a failed group publication reports the duplicate");
	check(file_open(NULL,&opened,"/sys/kernel/selftest_group_a",FILE_READ)==ENOENT&&!opened,
		"a failed group publication withdraws earlier members");
	check(sysfs_unregister_attribute(&second)==0,"remove the remaining group member");
}

static void parse_checks(void){
	static const char maximum[]="18446744073709551615\n";
	static const char overflow[]="18446744073709551616\n";
	uint64_t u=0;
	int64_t i=0;
	check(!sysfs_parse_u64("42\n",3,&u)&&u==42,"a store number accepts one trailing newline");
	check(sysfs_parse_u64("4\0X",3,&u)==EINVAL,"a store number rejects embedded NUL");
	check(sysfs_parse_u64("4\n\n",3,&u)==EINVAL,"a store number rejects repeated newlines");
	check(sysfs_parse_u64(" 4",2,&u)==EINVAL,"a store number rejects leading whitespace");
	check(!sysfs_parse_u64(maximum,sizeof(maximum)-1,&u)&&u==UINT64_MAX,
	      "an unsigned store number reaches its full width");
	check(sysfs_parse_u64(overflow,sizeof(overflow)-1,&u)==EOVERFLOW,
	      "an unsigned store number reports overflow");
	check(!sysfs_parse_i64("-9223372036854775808\n",21,&i)&&i==INT64_MIN,
	      "a signed store number accepts its minimum");
	check(!sysfs_parse_i64("9223372036854775807\n",20,&i)&&i==INT64_MAX,
	      "a signed store number accepts 2^63-1");
	check(sysfs_parse_i64("-9223372036854775809\n",21,&i)==EOVERFLOW,
	      "a signed store number rejects values below its minimum");
	check(sysfs_parse_i64("9223372036854775808\n",20,&i)==EOVERFLOW,
	      "a signed store number reports overflow");
}

static void nested_checks(void)
{
	attribute_context first_context = { 0 }, second_context = { 0 };
	sysfs_attribute first = {
		.path = "/class/selftest-dev/device/attr", .context = &first_context,
		.read = read, .get_size = size,
	};
	sysfs_attribute second = {
		.path = "/class/selftest-dev/other", .context = &second_context,
		.read = read, .get_size = size,
	};
	sysfs_attribute clash = second;
	file *opened = NULL;
	char buffer[16] = { 0 };
	size_t copied = 0;

	first_context.attribute = &first;
	second_context.attribute = &second;
	if (!check(!sysfs_register_attribute(&first) && !sysfs_register_attribute(&second),
		   "publish attributes below implicit subdirectories"))
		goto out;
	clash.path = "/class/selftest-dev/other/value";
	check(sysfs_register_attribute(&clash) == ENOTDIR,
	      "an attribute file cannot also become an implicit directory");
	clash.path = "/class/selftest-dev/device";
	check(sysfs_register_attribute(&clash) == ENOTDIR,
	      "an implicit directory cannot also become an attribute file");
	check(count_entry("/sys/class", "selftest-dev") == 1 &&
	      count_entry("/sys/class/selftest-dev", "device") == 1 &&
	      count_entry("/sys/class/selftest-dev", "other") == 1,
	      "list each implicit subdirectory once beside sibling files");
	if (check(!file_open(NULL, &opened, "/sys/class/selftest-dev/device/attr", FILE_READ),
		  "open a nested attribute through implicit directories"))
		check(!file_read(opened, buffer, 6, &copied) && copied == 6 &&
		      !memcmp(buffer, "sysfs-", 6), "read a nested attribute's callback bytes");
	if (opened)
		file_unref(opened), opened = NULL;
out:
	(void)sysfs_unregister_attribute(&first);
	(void)sysfs_unregister_attribute(&second);
	check(file_open(NULL, &opened, "/sys/class/selftest-dev", FILE_READ | FILE_DIR) == ENOENT &&
	      !opened, "implicit directories vanish with their last attribute");
	if (opened)
		file_unref(opened);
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
	invalid.path = "/not-a-directory/value";
	check(sysfs_register_attribute(&invalid) == ENOENT,
	      "unknown top-level directories cannot create hidden attributes");
	invalid.path="//invalid";
	check(sysfs_register_attribute(&invalid)==EINVAL,"attribute paths are canonical filesystem paths");
	invalid.path="/kernel/invalid-mode";
	invalid.mode=0644;
	check(sysfs_register_attribute(&invalid)==EINVAL,"a read-only attribute cannot advertise write permission");
	check(file_open(NULL,&opened,"/sys/kernel/selftest_attr",FILE_READ|FILE_WRITE)==EACCES&&!opened,"a read-only attribute refuses to open for writing");
	if(!check(!file_open(NULL,&opened,"/sys/kernel/selftest_attr",FILE_READ),"open the attribute through the mounted sysfs filesystem"))goto done;
	size_t length=0;
	check(!file_get_size(opened,&length)&&length==sizeof(contents)-1,"owner metadata supplies the binary file length");
	char buffer[16]={0};
	size_t copied=0;
	check(!file_read(opened,buffer,3,&copied)&&copied==3&&!memcmp(buffer,"sys",3),"read actual callback bytes and advance its cursor");
	check(context.nested==EEXIST,"callbacks run outside registry locks while their owner remains pinned");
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
	check(!sysfs_unregister_attribute(&attribute),"retirement succeeds while a reader remains open");
	registered=false;
	check(file_read(opened,buffer,3,&copied)==ENODEV&&!copied,
	      "an open reader is fenced after retirement");
	check(file_open(NULL,&alias,"/sys/kernel/selftest_attr",FILE_READ)==ENOENT&&!alias,
	      "retirement removes future lookup visibility");
	file_unref(opened);
	opened=NULL;
	nested_checks();
	parse_checks();
	writable_checks();
	group_checks();
	registration_race_checks();
	stale_metadata_checks();
done:
	if(directory)file_unref(directory);
	if(alias)file_unref(alias);
	if(opened)file_unref(opened);
	if(registered)(void)sysfs_unregister_attribute(&attribute);
	log_info("sysfs attribute self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(sysfs_attributes,"sysfs-attributes","sysfs owner references, callbacks, stores and bounds",selftest,SELFTEST_DEFAULT);
