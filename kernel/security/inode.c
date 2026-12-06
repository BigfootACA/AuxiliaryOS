/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <kernel/fs/filesystem.h>
#include <kernel/security/security.h>

int security_inode_getsecurity(struct file *file,const char *name,
	void *value,size_t capacity,size_t *length)
{
	for(unsigned i=0;i<security_module_count();i++){
		const struct security_operations *ops=security_module_at(i)->ops;
		if(!ops->getsecurity)continue;
		int error=ops->getsecurity(file,name,value,capacity,length);
		if(error!=EOPNOTSUPP)return error;
	}
	return EOPNOTSUPP;
}

void *security_inode_blob(struct file *file)
{
	fs_driver *driver = file && file->fs ? file->fs->drv : NULL;
	return driver && driver->fs_get_security ? driver->fs_get_security(file) : NULL;
}

int security_inode_ensure(struct file *file)
{
	if (!security_blob_size(SECURITY_BLOB_INODE)) return 0;
	fs_driver *driver = file && file->fs ? file->fs->drv : NULL;
	if (!driver || !driver->fs_get_security || !driver->fs_set_security) return EOPNOTSUPP;
	if (driver->fs_get_security(file)) return 0;
	void *blob;
	int result = security_blob_alloc(SECURITY_BLOB_INODE, &blob);
	if (result) return result;
	result = security_inode_alloc(file, blob);
	if (!result) result = driver->fs_set_security(file, blob);
	if (result) {
		security_inode_free(blob);
		security_blob_free(blob);
	}
	return result == EEXIST ? 0 : result;
}
