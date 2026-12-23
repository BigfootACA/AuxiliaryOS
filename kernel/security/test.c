/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/log.h>
#include <kernel/core/irq.h>
#include <kernel/security/security.h>
#include <kernel/security/read-file.h>
#include <kernel/security/attrs.h>
#include <kernel/net/socket.h>
#include <kernel/task/task.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/clocksource.h>
#include <kernel/mm/memory.h>
#include <kernel/firmware/firmware.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/devtmpfs.h>
#include <mmu.h>
#include "../ipc/ipcbus/ipcbus-private.h"

static bool test_enabled;
static bool blob_test_enabled;
static _Atomic(const struct task *) denied_task;
static unsigned calls;
static unsigned before_calls, after_calls;
static const struct task *firmware_denied_task;
static const struct task *inode_denied_task;
static unsigned firmware_post_calls;
static const struct task *blob_test_task;
static unsigned free_calls;
extern const struct task *security_test_blob_fail_task;
extern enum security_blob_kind security_test_blob_fail_kind;
static const struct security_operations test_ops;

REGISTER_CMDLINE(security_test) {
	.key = "security_test=", .type = cmd_cb_bool,
	.target.boolean = &test_enabled, .val_len = sizeof(test_enabled),
};
REGISTER_CMDLINE(security_blob_test) {
	.key = "security_blob_test=", .type = cmd_cb_bool,
	.target.boolean = &blob_test_enabled, .val_len = sizeof(blob_test_enabled),
};

static bool enabled(void) { return test_enabled; }
static bool blob_enabled(void) { return test_enabled&&blob_test_enabled; }

static bool selected(const struct task *task)
{
	return task && task->name && !strcmp(task->name,"lsm-deny");
}

static int deny_capable(const struct task *task, const struct security_identity *subject, unsigned cap, bool audit)
{
	(void)subject;
	(void)cap;
	(void)audit;
	if (!task) return 0;
	if (task != denied_task) {
		return selected(task) ? EACCES : 0;
	}
	calls++;
	return EACCES;
}

static int deny_kill(const struct task *sender, const struct task *target, int signal)
{
	(void)target; (void)signal;
	return selected(sender) ? EACCES : 0;
}

static int deny_nice(struct task *task, int nice)
{
	(void)nice;
	return selected(task) ? EACCES : 0;
}

static int deny_cred(struct security_cred *next, const struct security_cred *old)
{
	if(selected(task_current()))return EACCES;
	void *from=security_blob_get(old->security,SECURITY_BLOB_CRED,&test_ops);
	void *to=security_blob_get(next->security,SECURITY_BLOB_CRED,&test_ops);
	if(from&&to)memcpy(to,from,17);
	return 0;
}

static int deny_create(struct file *parent,const char *name,unsigned mode)
{
	(void)parent;(void)name;(void)mode;
	return selected(task_current())?EACCES:0;
}

static bool xattr_denied(void)
{
	struct task *task=task_current();
	return task&&task->name&&!strcmp(task->name,"lsm-xattr-deny");
}

static int deny_setxattr(struct file *file,const char *name,const void *value,size_t size,unsigned flags)
{
	(void)file;(void)name;(void)value;(void)size;(void)flags;
	return xattr_denied()?EACCES:0;
}

static int deny_getxattr(struct file *file,const char *name)
{
	(void)file;(void)name;
	return xattr_denied()?EACCES:0;
}

static int deny_listxattr(struct file *file)
{
	(void)file;
	return xattr_denied()?EACCES:0;
}

static int deny_init_security(struct file *file,struct file *parent)
{
	(void)parent;
	struct task *task=task_current();
	if(task!=inode_denied_task&&(!task||!task->name||strcmp(task->name,"lsm-init-deny")))return 0;
	return !blob_test_enabled||security_inode_blob(file)?EACCES:EIO;
}

static int deny_bind(struct socket *socket,const struct socket_address *address)
{
	(void)socket;(void)address;
	return selected(task_current())?EACCES:0;
}

static int deny_method(const struct perm_cred *sender,struct ipcbus_entry *entry)
{
	(void)sender;
	if(!strcmp(entry->key,"/ktest/security")&&!strcmp(entry->name,"Denied"))return EACCES;
	return selected(task_current())?EACCES:0;
}

static int deny_read_file(struct file *file,unsigned id,bool contents)
{
	(void)file;(void)contents;
	struct task *task=task_current();
	return id==READING_KEXEC_IMAGE&&task&&task->name&&
		!strcmp(task->name,"lsm-read-deny")?EACCES:0;
}

static int deny_device(struct file *file,const struct devfs_entry *entry)
{
	(void)file;(void)entry;
	struct task *task=task_current();
	return task&&task->name&&!strcmp(task->name,"lsm-device-deny")?EACCES:0;
}

static int deny_receive(struct file *file)
{
	(void)file;
	struct task *task=task_current();
	return task&&task->name&&!strcmp(task->name,"lsm-recv-deny")?EACCES:0;
}

static int deny_property(const struct perm_cred *sender,struct ipcbus_entry *entry)
{
	struct task *task=task_current();
	return sender&&task&&sender->uid==task->euid&&sender->gid==task->egid&&
		task->name&&!strcmp(task->name,"lsm-batch-deny")&&
		!strcmp(entry->name,"BatchB")?EACCES:0;
}

static int deny_post_read(struct file *file,const void *data,size_t size,unsigned id)
{
	(void)file;(void)data;(void)size;
	if(id!=READING_FIRMWARE||task_current()!=firmware_denied_task)return 0;
	firmware_post_calls++;
	return EACCES;
}

static int test_getattr(const struct task *task,unsigned attr,void *value,size_t *size,uint64_t *flags)
{
	if(attr==LSM_ATTR_FSCREATE){*size=SIZE_MAX;return E2BIG;}
	if(attr==LSM_ATTR_EXEC){
		if(*size<4097){*size=4097;return E2BIG;}
		memset(value,'x',4096);((char*)value)[4096]=0;*size=4097;*flags=0;return 0;
	}
	if(attr!=LSM_ATTR_CURRENT)return EOPNOTSUPP;
	if(task->name&&!strcmp(task->name,"lsm-attr-deny"))return EACCES;
	const char *label=security_blob_get(task->cred_security,SECURITY_BLOB_CRED,&test_ops);
	if(!label||!label[0])label="ktest";
	size_t length=strlen(label)+1;
	if(*size<length){*size=length;return E2BIG;}
	memcpy(value,label,length);*size=length;*flags=0;
	return 0;
}

static int test_setattr(struct task *task,unsigned attr,const void *value,size_t size,uint64_t flags)
{
	if(attr!=LSM_ATTR_CURRENT)return EOPNOTSUPP;
	if(task->name&&!strcmp(task->name,"lsm-attr-deny"))return EACCES;
	if(flags||!size||size>17||((const char*)value)[size-1]||strnlen(value,size)!=size-1)return EINVAL;
	char *label=security_blob_get(task->cred_security,SECURITY_BLOB_CRED,&test_ops);
	if(!label)return EINVAL;
	memset(label,0,17);memcpy(label,value,size);
	return 0;
}

static int test_getpeersec(struct socket *socket,void *value,size_t *size)
{
	if(socket->domain!=AF_UNIX)return ENOPROTOOPT;
	const char context[]="ktest-peer";
	struct task *task=task_current();
	if(task&&task->name&&!strcmp(task->name,"lsm-peer-large")){
		if(*size<4097){*size=4097;return E2BIG;}
		memset(value,'p',4096);((char*)value)[4096]=0;*size=4097;return 0;
	}
	if(*size<sizeof(context)){*size=sizeof(context);return E2BIG;}
	memcpy(value,context,sizeof(context));*size=sizeof(context);
	return 0;
}

static int fixture_method(ipcbus_kcall *call,void *data)
{
	(void)call;(void)data;
	return 0;
}

static void security_test_methods(void)
{
	if(!test_enabled)return;
	ipcbus_kmethod *method;
	int error=ipcbus_kmethod_create_group("/ktest/security","Allowed",0,0,0700,fixture_method,NULL,&method);
	if(!error)error=ipcbus_kmethod_create_group("/ktest/security","Denied",0,0,0700,fixture_method,NULL,&method);
	PANIC_IF(error,"cannot create security method fixtures");
}
REGISTER_TASK_INIT(security_test_methods);

#define TEST_FREE(name,type) static void test_##name(type *object) \
{ (void)object;if(task_current()==blob_test_task)free_calls++; }
TEST_FREE(task_free,struct task)
TEST_FREE(cred_free,struct security_cred)
TEST_FREE(file_free,struct file)
TEST_FREE(inode_free,void)
TEST_FREE(socket_free,struct socket)
TEST_FREE(conn_free,struct ipcbus_conn)
TEST_FREE(entry_free,struct ipcbus_entry)
TEST_FREE(devfs_free,struct devfs_entry)
TEST_FREE(sb_free,struct filesystem)
TEST_FREE(mm_free,struct mm_struct)
#undef TEST_FREE

static const struct security_operations test_ops = {
	.id = 0xffff0001, .enabled = enabled, .capable = deny_capable,
	.task_kill = deny_kill, .task_setnice = deny_nice, .cred_prepare = deny_cred,
	.inode_create=deny_create,
	.inode_setxattr=deny_setxattr,.inode_getxattr=deny_getxattr,
	.inode_listxattr=deny_listxattr,.inode_removexattr=deny_getxattr,
	.inode_init_security=deny_init_security,
	.socket_bind=deny_bind,
	.ipcbus_method_call=deny_method,
	.file_receive=deny_receive,.ipcbus_property_write=deny_property,
	.kernel_read_file=deny_read_file,.device_open=deny_device,
	.kernel_post_read_file=deny_post_read,
	.getselfattr=test_getattr,.setselfattr=test_setattr,.getpeersec=test_getpeersec,
};
static const struct security_blob_sizes test_blobs = {
	.size[SECURITY_BLOB_TASK] = 17,
	.size[SECURITY_BLOB_CRED] = 17,
};
REGISTER_SECURITY_MODULE(ktest, 1000, &test_ops, &test_blobs);

static const struct security_operations blob_ops = {
	.id=0xffff0004,.enabled=blob_enabled,
	.task_free=test_task_free,.cred_free=test_cred_free,.file_free=test_file_free,
	.inode_free=test_inode_free,.socket_free=test_socket_free,
	.ipcbus_conn_free=test_conn_free,.ipcbus_entry_free=test_entry_free,
	.devfs_node_free=test_devfs_free,.sb_free=test_sb_free,.mm_free=test_mm_free,
};
static const struct security_blob_sizes fault_blobs = {
	.size[SECURITY_BLOB_INODE] = 17,
	.size[SECURITY_BLOB_FILE] = 17,
	.size[SECURITY_BLOB_SOCKET] = 17,
	.size[SECURITY_BLOB_IPCBUS_CONN] = 17,
	.size[SECURITY_BLOB_IPCBUS_ENTRY] = 17,
	.size[SECURITY_BLOB_DEVFS] = 17,
	.size[SECURITY_BLOB_MM] = 17,
};
REGISTER_SECURITY_MODULE(ktest_blob, 1002, &blob_ops, &fault_blobs);

static int before_capable(const struct task *task, const struct security_identity *subject, unsigned cap, bool audit)
{
	(void)subject;
	(void)cap;
	(void)audit;
	if (task && task == denied_task) before_calls++;
	return 0;
}

static int before_getattr(const struct task *task,unsigned attr,void *value,size_t *size,uint64_t *flags)
{
	(void)task;
	const char context[]="aux";
	if(attr!=LSM_ATTR_EXEC)return EOPNOTSUPP;
	if(*size<sizeof(context)){*size=sizeof(context);return E2BIG;}
	memcpy(value,context,sizeof(context));*size=sizeof(context);*flags=0;
	return 0;
}

static int after_capable(const struct task *task, const struct security_identity *subject, unsigned cap, bool audit)
{
	(void)subject;
	(void)cap;
	(void)audit;
	if (task && task == denied_task) after_calls++;
	return 0;
}

static const struct security_operations before_ops = {
	.id = 0xffff0002, .enabled = enabled, .capable = before_capable,
	.getselfattr=before_getattr,
};
static const struct security_operations after_ops = {
	.id = 0xffff0003, .enabled = enabled, .capable = after_capable,
};
REGISTER_SECURITY_MODULE(ktest_before, 999, &before_ops, &test_blobs);
REGISTER_SECURITY_MODULE(ktest_after, 1001, &after_ops, &test_blobs);

static int security_empty_bench(void)
{
	clocksource *source = clocksource_get_current();
	if (!source || !source->frequency) return EIO;
	const unsigned iterations = security_hook_active(capable)?1U<<12:1U<<22;
	unsigned result = 0;
	uintn_t flags = irq_save();
	uint64_t start = source->read(source);
	for (unsigned i = 0; i < iterations; i++)
		__asm__ volatile("" ::: "memory");
	uint64_t baseline = (source->read(source) - start) & source->mask;
	start = source->read(source);
	for (unsigned i = 0; i < iterations; i++) {
		__asm__ volatile("" ::: "memory");
		result |= security_mm_alloc(NULL);
	}
	uint64_t elapsed = (source->read(source) - start) & source->mask;
	const struct task *task=task_current();
	start=source->read(source);
	for(unsigned i=0;i<iterations;i++){
		__asm__ volatile("" ::: "memory");
		result|=security_capable(task,0);
	}
	uint64_t capable=(source->read(source)-start)&source->mask;
	irq_restore(flags);
	uint64_t scale = source->frequency * iterations;
	log_info("security empty: iterations=%u baseline=%llu ps hook=%llu ps delta=%llu ps",
		iterations, (unsigned long long)(baseline * 1000000000000ULL / scale),
		(unsigned long long)(elapsed * 1000000000000ULL / scale),
		(unsigned long long)((elapsed > baseline ? elapsed - baseline : 0) *
			1000000000000ULL / scale));
	log_info("security capable: iterations=%u total=%llu ps delta=%llu ps",iterations,
		(unsigned long long)(capable*1000000000000ULL/scale),
		(unsigned long long)((capable>baseline?capable-baseline:0)*1000000000000ULL/scale));
	return result ? EIO : 0;
}

static bool review_check(bool valid,const char *name)
{
	log_info("security review: %s %s",name,valid?"PASS":"FAIL");
	return valid;
}

static int security_blob_failure_test(void)
{
	if(!blob_test_enabled)return 0;
	struct blob_fixture {
		struct task task;
		struct security_cred cred;
		struct file file;
		struct socket socket;
		struct ipcbus_conn conn;
		struct ipcbus_entry entry;
		void *devfs;
		struct filesystem fs;
		struct mm_struct mm;
		void *inode;
	} *objects=zalloc(sizeof(*objects));
	if(!objects)return ENOMEM;
	void **blobs[SECURITY_BLOB_COUNT]={
		&objects->cred.security,&objects->task.security,&objects->file.security,
		&objects->inode,&objects->socket.security,&objects->entry.lsm_security,
		&objects->conn.lsm_security,&objects->devfs,&objects->fs.security,
		&objects->mm.security,
	};
	bool valid=true;
	blob_test_task=task_current();free_calls=0;
	security_test_blob_fail_task=task_current();
	unsigned zero_storage=0;
	for(unsigned kind=0;kind<SECURITY_BLOB_COUNT;kind++){
		security_test_blob_fail_kind=kind;
		int error=security_blob_alloc(kind,blobs[kind]);
		valid&=security_blob_size(kind)?error==ENOMEM&&!*blobs[kind]:!error;
		if(!security_blob_size(kind)&&kind!=SECURITY_BLOB_DEVFS)zero_storage++;
	}
	static const file_operations operations={0};
	security_test_blob_fail_kind=SECURITY_BLOB_DEVFS;
	valid&=devfs_register("lsm-blob-test",FILE_CHAR,0,0600,&operations,NULL)==ENOMEM;
	security_test_blob_fail_task=NULL;
#define FREE_OBJECTS() do { \
	security_task_free(&objects->task);security_cred_free(&objects->cred); \
	security_file_free(&objects->file);security_inode_free(objects->inode); \
	security_socket_free(&objects->socket);security_ipcbus_conn_free(&objects->conn); \
	security_ipcbus_entry_free(&objects->entry); \
	security_sb_free(&objects->fs);security_mm_free(&objects->mm); \
} while(0)
	FREE_OBJECTS();
	valid&=review_check(free_calls==zero_storage,"blob ENOMEM skips free hooks; zero storage keeps callbacks");
	free_calls=0;
	for(unsigned kind=0;kind<SECURITY_BLOB_COUNT;kind++)
		if(security_blob_alloc(kind,blobs[kind]))valid=false;
	FREE_OBJECTS();
	valid&=review_check(free_calls==SECURITY_BLOB_COUNT-1,"allocated blob free hooks run");
	blob_test_task=NULL;
	for(unsigned kind=0;kind<SECURITY_BLOB_COUNT;kind++)security_blob_free(*blobs[kind]);
	free(objects);
#undef FREE_OBJECTS
	return valid?0:EIO;
}

static int security_inode_init_test(void)
{
	file *parent=NULL,*created=NULL,*found=NULL;
	if(file_open(NULL,&parent,"/tmp",FILE_READ))return EIO;
	bool valid=true;
	for(unsigned node=0;node<2;node++){
		const char *name=node?"lsm-init-node":"lsm-init-link";
		inode_denied_task=task_current();
		int error=node?file_mknod(parent,&created,name,FILE_CHAR,0600,makedev(1,3)):
			file_symlink(parent,&created,name,"lsm-missing-target");
		inode_denied_task=NULL;
		int lookup=file_lookup(parent,&found,name,FILE_READ|FILE_NOFOLLOW);
		valid&=review_check(error==EACCES&&!created&&lookup==ENOENT&&!found,
			node?"MF-1 mknod init veto has inode blob and removes node":
			"MF-1 symlink init veto has inode blob and removes node");
		if(created){file_remove(created);file_unref(created);created=NULL;}
		if(found){file_unref(found);found=NULL;}
	}
	file_unref(parent);
	return valid?0:EIO;
}

static int security_firmware_test(void)
{
	const char *path="/tmp/lsm-firmware.bin";
	const unsigned char image[]={1,3,5,7,9};
	unsigned char buffer[sizeof(image)],untouched[sizeof(image)];
	file *writer=NULL,*reader=NULL;
	const firmware *fw=NULL;
	bool valid=true;
	size_t written=0;
	int error=file_open(NULL,&writer,path,FILE_CREATE|FILE_RW);
	if(!error)error=file_truncate(writer,0);
	if(!error)error=file_write(writer,image,sizeof(image),&written);
	if(error||written!=sizeof(image)){valid=false;goto out;}
	memset(untouched,0xa5,sizeof(untouched));
	memcpy(buffer,untouched,sizeof(buffer));
	error=request_firmware_into_buf(&fw,path,NULL,buffer,sizeof(buffer));
	valid&=review_check(error==ETXTBSY&&!fw&&!memcmp(buffer,untouched,sizeof(buffer)),
		"MF-5 writable firmware guard");
	release_firmware(fw);fw=NULL;
	file_unref(writer);writer=NULL;
	if(file_open(NULL,&reader,path,FILE_READ)){valid=false;goto out;}
	memcpy(buffer,untouched,sizeof(buffer));
	firmware_denied_task=task_current();firmware_post_calls=0;
	error=request_firmware_into_buf(&fw,path,NULL,buffer,sizeof(buffer));
	firmware_denied_task=NULL;
	valid&=review_check(error==EACCES&&!fw&&firmware_post_calls==1&&
		!memcmp(buffer,untouched,sizeof(buffer)),"MF-5 post veto preserves buffer");
	release_firmware(fw);fw=NULL;
	error=request_firmware_into_buf(&fw,path,NULL,buffer,sizeof(buffer));
	valid&=review_check(!error&&fw&&fw->size==sizeof(image)&&
		!memcmp(buffer,image,sizeof(image)),"MF-5 firmware recovery");
out:
	firmware_denied_task=NULL;
	release_firmware(fw);
	if(reader){file_remove(reader);file_unref(reader);}
	if(writer){file_remove(writer);file_unref(writer);}
	return valid?0:EIO;
}

static int security_core_test(void)
{
	uint8_t level;
	uintn_t address = (uintn_t)&security_hook_table;
	table_desc *mapping = mmu_lookup_map(address, &level);
	if (!mapping || mmu_leaf_writable(mapping)) return EIO;
	address = mm_phys_to_virt(mm_virt_to_phys(address));
	mapping = mmu_lookup_map(address, &level);
	if (!mapping || mmu_leaf_writable(mapping)) return EIO;
	if (!test_enabled) return security_empty_bench();
	void *blob = NULL;
	if (security_blob_alloc(SECURITY_BLOB_TASK, &blob)) return ENOMEM;
	unsigned char *part = security_blob_get(blob, SECURITY_BLOB_TASK, &test_ops);
	unsigned char *before = security_blob_get(blob, SECURITY_BLOB_TASK, &before_ops);
	unsigned char *after = security_blob_get(blob, SECURITY_BLOB_TASK, &after_ops);
	bool valid = part && before && after && ((uintptr_t)part & 15) == 0 &&
		part - before == 32 && after - part == 32;
	if (valid) for (unsigned i = 0; i < 17; i++) if (part[i]) valid = false;
	security_blob_free(blob);
	if (!valid) return EIO;
	denied_task = task_current();
	calls = 0;
	int result = security_capable(denied_task, 0);
	denied_task = NULL;
	if (result != EACCES || calls != 1 || before_calls != 1 || after_calls) return EIO;
	log_info("security core: blob and denial propagation passed");
	int blob_error=security_blob_failure_test();
	int inode_error=security_inode_init_test();
	int firmware_error=security_firmware_test();
	return blob_error?blob_error:inode_error?inode_error:firmware_error;
}
REGISTER_DRIVER_SELFTEST(security_core, "security-core", "Security hook core",
	security_core_test, SELFTEST_DEFAULT);
