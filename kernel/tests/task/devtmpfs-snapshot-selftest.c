/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A devtmpfs initialization snapshot keeps removed entries alive. */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/tests/selftest.h>

struct devfs_entry;
extern int devtmpfs_test_snapshot(int(*visit)(struct devfs_entry*,void*),void*data);
extern unsigned devtmpfs_test_entry_refs(struct devfs_entry*e);
extern const char*devtmpfs_test_entry_name(struct devfs_entry*e);

static const char test_name[]="devtmpfs-snapshot-test";
static const dev_t test_rdev=makedev(511,254);
static const dev_t test_reused_rdev=makedev(511,253);
static const file_operations test_ops;

typedef struct snapshot_result{
	bool seen;
	bool removed;
	bool held;
	bool intact;
}snapshot_result;

static int visit_entry(struct devfs_entry*entry,void*data){
	snapshot_result*result=data;
	const char*name=devtmpfs_test_entry_name(entry);
	if(!name||strcmp(name,test_name))return 0;
	result->seen=true;
	if(devtmpfs_test_entry_refs(entry)!=2)return EIO;
	result->removed=devfs_unregister(test_name,FILE_CHAR,test_rdev)==0;
	result->held=devtmpfs_test_entry_refs(entry)==1;
	result->intact=!strcmp(devtmpfs_test_entry_name(entry),test_name);
	return result->removed&&result->held&&result->intact?0:EIO;
}

static int devtmpfs_snapshot_selftest(void){
	snapshot_result result={0};
	bool reused=false,cleaned=false;
	int r;
	if((r=devfs_register(test_name,FILE_CHAR,test_rdev,0600,&test_ops,NULL)))
		return r;
	r=devtmpfs_test_snapshot(visit_entry,&result);
	reused=devfs_register(test_name,FILE_CHAR,test_reused_rdev,0600,&test_ops,NULL)==0;
	cleaned=reused&&devfs_unregister(test_name,FILE_CHAR,test_reused_rdev)==0;
	bool good=!r&&result.seen&&result.removed&&result.held&&result.intact&&cleaned;
	log_info("devtmpfs snapshot self test: %s (seen=%d removed=%d held=%d intact=%d reused=%d)",
		good?"PASS":"FAIL",result.seen,result.removed,result.held,result.intact,reused);
	return good?0:EIO;
}
REGISTER_DRIVER_SELFTEST(devtmpfs_snapshot,"devtmpfs-snapshot",
	"initialization snapshots hold removed entries",devtmpfs_snapshot_selftest,
	SELFTEST_DEFAULT);
