/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Filesystem interface
 *
 * Each open has an independent file description and position. Inodes share
 * identity and backing state between descriptions of the same object.
 *
 * A file holds a reference on its parent and on its filesystem, so a path
 * stays alive for as long as any file below it does.
 *
 */

#ifndef FILESYSTEM_H
#define FILESYSTEM_H
#include<list.h>
#include<sys/mount.h>
#include<sys/statfs.h>
#include<kernel/core/iovec.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/perm.h>
#include<kernel/task/workqueue.h>
#include<kernel/mm/readahead.h>
#include<kernel/mm/filemap.h>
#include<kernel/mm/writeback.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct file file;
typedef struct filesystem filesystem;
typedef struct fs_driver fs_driver;
typedef struct perm_cred perm_cred;
typedef struct file_operations file_operations;
typedef struct file_times file_times;
typedef struct file_metadata file_metadata;
typedef struct file_read_guard file_read_guard;
typedef struct file_perm file_perm;
typedef struct file_dirent_info file_dirent_info;
typedef struct mnt_namespace mnt_namespace;
struct file_access_entry;
struct mount_entry;
struct address_space;
struct perm_acl;
struct perm_cred;
struct poll_table;
struct page;
struct iov_iter;
struct fd_snapshot;
struct fiemap_ctx;
struct record_request;
struct inode;
struct dentry;
struct gendisk;
typedef enum file_type file_type;
typedef enum file_flag file_flag;
struct mm_struct;

/* Format-neutral geometry exchanged by the filesystem resize framework. */
typedef struct fs_resize_info{
	uint64_t blocks,mapped_blocks,generation,granularity;
	uint8_t identity[16];
}fs_resize_info;
typedef int(*fs_resize_probe_fn)(struct gendisk*disk,uint64_t target,
	fs_resize_info*info);
typedef int(*fs_resize_apply_fn)(struct gendisk*disk,uint64_t target,
	const fs_resize_info*expected,bool check_only);

/* Place a filesystem type in the initcall table consumed by filesystem_init. */
#define REGISTER_FILESYSTEM_DRIVER(_driver) \
	INITDATA(filesystem_##_driver,INITDATA_FILESYSTEM,&(_driver))

// longest single path component, including the terminator
#define FILE_NAME_MAX 256

// longest full path the core will assemble, keep it off the stack limit
#define FILE_PATH_MAX 1024

#define FILE_URL_NEST_MAX 8U

#define FILE_RENAME_NOREPLACE 1U
#define FILE_RENAME_EXCHANGE 2U
#define FILE_RENAME_TARGET_DIR 8U

enum file_type{
	FILE_NORMAL,
	FILE_FOLDER,
	FILE_SYMLINK,
	FILE_CHAR,
	FILE_BLOCK,
	FILE_SOCKET,
	FILE_PIPE,
};
#define HAVE_file_type

struct file_dirent_info{
	uint64_t ino;
	uint8_t type;
	// the position after this entry, index+1 unless the driver sets another
	size_t next;
};

enum file_dirent_type{
	FILE_DT_UNKNOWN=0,FILE_DT_FIFO=1,FILE_DT_CHR=2,FILE_DT_DIR=4,
	FILE_DT_BLK=6,FILE_DT_REG=8,FILE_DT_LNK=10,FILE_DT_SOCK=12,
};

header_func uint8_t file_type_to_dtype(file_type type){
	switch(type){
		case FILE_NORMAL:return FILE_DT_REG;
		case FILE_FOLDER:return FILE_DT_DIR;
		case FILE_SYMLINK:return FILE_DT_LNK;
		case FILE_CHAR:return FILE_DT_CHR;
		case FILE_BLOCK:return FILE_DT_BLK;
		case FILE_SOCKET:return FILE_DT_SOCK;
		case FILE_PIPE:return FILE_DT_FIFO;
		default:return FILE_DT_UNKNOWN;
	}
}

enum file_flag{
	FILE_READ   = 0x01,
	FILE_WRITE  = 0x02,
	FILE_EXEC   = 0x04,
	// create the final component if it does not exist
	FILE_CREATE = 0x08,
	// with FILE_CREATE, create a folder rather than a normal file
	FILE_DIR    = 0x10,
	// fail if the final component already exists
	FILE_EXCL   = 0x20,
	/*
	 * Every write goes to the end of the file, whatever the position was.
	 * This belongs to the open file description rather than to the
	 * descriptor, so dup() and fork() share it, as POSIX requires.
	 */
	FILE_APPEND = 0x40,
	// a read or write that would block fails with EAGAIN instead
	FILE_NONBLOCK = 0x80,
	// do not follow the final symbolic link
	FILE_NOFOLLOW = 0x100,
	// resolve metadata without opening a special device
	FILE_PATH     = 0x200,
	// do not acquire a controlling terminal while opening a tty device
	FILE_NOCTTY   = 0x400,
	/*
	 * With FILE_CREATE, or creating: the mode is the caller's, which its
	 * umask narrows, unless the folder's default access list decides.
	 */
	FILE_UMASK    = 0x800,
	/* Allow this open to resolve a filesystem URL. */
	FILE_URL      = 0x1000,
	/* Keep the handle inside its current filesystem and mount tree. */
	FILE_PRIVATE  = 0x20000,
	FILE_DIRECT   = 0x2000,
	FILE_DSYNC    = 0x4000,
	FILE_SYNC     = 0x8000,
	FILE_NOATIME  = 0x10000,
	FILE_RW     = FILE_READ|FILE_WRITE,
	FILE_ROX    = FILE_READ|FILE_EXEC,
	FILE_RWX    = FILE_READ|FILE_WRITE|FILE_EXEC,
	// access bits, passed with status and path flags to fs_open
	FILE_ACCESS = FILE_READ|FILE_WRITE|FILE_EXEC,
	// the bits a handle keeps and that fcntl may change afterwards
	FILE_STATUS = FILE_APPEND|FILE_NONBLOCK|FILE_DIRECT|FILE_DSYNC|FILE_SYNC|FILE_NOATIME,
	FILE_SETFL = FILE_APPEND|FILE_NONBLOCK|FILE_DIRECT|FILE_NOATIME,
};

#if defined(HAVE_uint64_t)&&defined(HAVE_size_t)&&defined(HAVE_off_t)&&defined(HAVE_dev_t)
/*
 * The three timestamps stat() reports, in wall-clock seconds and nanoseconds:
 * last read, last write, and last change to the file or its metadata.
 */
struct file_times{
	int64_t access;
	uint64_t access_nsec;
	int64_t modify;
	uint64_t modify_nsec;
	int64_t change;
	uint64_t change_nsec;
};
#define HAVE_file_times

/* Operations attached to a character or block device after path lookup. */
struct file_operations{
	int(*open)(file*fo,void*data);
	int(*close)(file*fo);
	int (*flock)(file *fo, unsigned int operation);
	int (*record_lock)(file *fo, void *process, struct fd_snapshot *snapshot,
			   struct record_request *request, unsigned int operation);
	/* Last installed descriptor closed, while active operations may remain. */
	void(*last_fd)(file*fo);
	/*
	 * Read or write through pos. A caller that passes NULL uses the
	 * description's own cursor; a positioned call passes a private offset
	 * that the callback advances without touching the description.
	 */
	int(*read)(file*fo,void*buff,size_t to_read,size_t*reads,off_t*pos);
	int(*write)(file*fo,const void*buff,size_t to_write,size_t*writes,off_t*pos);
	/* Direct positional I/O used by file-backed block devices. */
	int(*read_direct)(file*fo,void*buff,size_t to_read,size_t*reads,off_t*pos);
	int(*write_direct)(file*fo,const void*buff,size_t to_write,size_t*writes,off_t*pos);
	int(*read_iter)(file*fo,struct iov_iter*iter,off_t*pos);
	int(*write_iter)(file*fo,struct iov_iter*iter,off_t*pos);
	int(*read_user)(
		file*fo,struct mm_struct*mm,uintn_t buff,
		size_t to_read,size_t*reads
	);
	int(*readv_user)(file*fo,struct mm_struct*mm,const kernel_iovec*iov,size_t count,size_t*reads);
	int(*write_user)(
		file*fo,struct mm_struct*mm,uintn_t buff,
		size_t to_write,size_t*writes
	);
	int(*writev_user)(file*fo,struct mm_struct*mm,const kernel_iovec*iov,size_t count,size_t*writes);
	int(*ioctl)(
		file*fo,uint64_t action,uint64_t value,
		struct mm_struct*mm,intn_t*result
	);
	uint32_t(*poll)(file*fo,struct poll_table*table);
	int(*map)(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag);
	/* Map a page and take a reference while holding the owner lock. */
	int(*map_ref)(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag,struct page**ref);
	/* A special file can install referenced user mappings directly. */
	int(*map_user)(file*fo,struct mm_struct*mm,uintn_t address,off_t offset,size_t length,uint32_t prot,uint32_t flags);
	int(*truncate)(file*fo,uint64_t size);
	int(*sync)(file*fo);
	size_t(*direct_alignment)(file*fo);
	int(*set_pos)(file*fo,off_t pos);
	int(*get_pos)(file*fo,off_t*pos);
	int(*get_size)(file*fo,size_t*size);
	int(*get_size64)(file*fo,uint64_t*size);
	/*
	 * Wall-clock timestamps for stat(). A filesystem that keeps none leaves
	 * this NULL and reports zeroes, which is what every one of them did
	 * before: `ls -l` and the file manager had nothing to show.
	 */
	int(*get_times)(file*fo,file_times*times);
	/*
	 * The file whose pages a mapping of this one shows, for a view onto
	 * another such as a window of shared memory: a change to that one,
	 * as pages cut off, has to reach mappings made through this one too.
	 */
	file*(*mapped_from)(file*fo);
	/* Whether read and write use the description's explicit offset. */
	bool positional_io;
	/* Pages of this file may back an ipcbus SHM value. */
	bool shm_backing;
	/* Keep direct shared PFN mappings non-cacheable when the backing store
	 * is shared with hardware which cannot participate in CPU coherency. */
	bool map_uncached;
	/* Storage stays owned by the file; mappings hold no allocator page refs. */
	bool map_external;
	/* Recheck a shared mapping under the MM lock. Must not sleep. */
	int(*check_map_access)(file*fo,struct mm_struct*mm,uint32_t prot);
};
#define HAVE_file_operations

/*
 * Who owns a file and what others may do with it, see <kernel/task/perm.h>:
 * the access list, when there is one, is referenced.
 */
struct file_perm{
	uid_t uid;
	gid_t gid;
	// permission, set-id and sticky bits, 07777
	mode_t mode;
	struct perm_acl*acl;
	/*
	 * Whether the filesystem keeps who owns the file: one that does not
	 * reports root, and a set-id bit there grants nobody anything.
	 */
	bool owned;
};

// fs_set_perm: what of a file_perm to change
#define FILE_PERM_OWNER 0x1U
#define FILE_PERM_GROUP 0x2U
#define FILE_PERM_MODE  0x4U
#define FILE_PERM_ACL   0x8U

typedef struct fs_volume_metadata{
	char uuid[64];
	char label[FILE_NAME_MAX];
}fs_volume_metadata;

#define FS_WRITE_FEATURE_WORDS 4U

typedef struct fs_write_features{
	uint32_t word[FS_WRITE_FEATURE_WORDS];
}fs_write_features;

typedef struct fs_write_gate{
	/* On-disk feature sets this driver has been verified to write safely. */
	fs_write_features writable;
	/* Snapshot the mounted volume's active feature sets. */
	int(*snapshot)(filesystem*fs,fs_write_features*out);
	/* Validate recovery state: 0 writable, EROFS fallback, else refuse. */
	int(*check)(filesystem*fs);
	/* A driver with mount-time metadata writes must call the gate before them. */
	/* True while the driver holds an exclusive whole-device range claim. */
	bool(*exclusive_claim)(filesystem*fs);
	/* Drop writer state when an unforced mount falls back to read-only. */
	int(*fallback)(filesystem*fs);
	/* Flush and close the durable write session before RW-to-RO remount. */
	int(*remount_readonly)(filesystem*fs);
}fs_write_gate;

struct fs_driver{
	void *(*fs_get_security)(file *file);
	int (*fs_set_security)(file *file, void *blob);
	char name[FILE_NAME_MAX];
	uint64_t sign;
	/* Device-backed formats omit Linux's "nodev" /proc/filesystems prefix. */
	bool requires_device;
	/* fs_mount parses the filesystem-specific option string. */
	bool accepts_options;
	/* fs_open already matches names regardless of case. */
	bool case_insensitive;
	/* A pipe accepts splice/tee/vmsplice and has no seekable position. */
	bool is_pipe;
	bool buffered_direct_io;
	bool supports_acl;
	/* Independent filesystem write gate; NULL keeps block mounts read-only. */
	const fs_write_gate*write_gate;
	/* Identify media without acquiring a filesystem claim or writing it. */
	int(*fs_probe)(void*source,bool*match);
	/* Generic offline filesystem geometry and resize operations. */
	fs_resize_probe_fn fs_resize_probe;
	fs_resize_apply_fn fs_resize_apply;
	/* Mount a file URL source using a borrowed, access-checked backing file. */
	int(*fs_url_mount)(filesystem*fs,file*root,file*backing,const char*description,size_t length);
	/* Read stable volume metadata without mounting or modifying the media. */
	int(*fs_probe_metadata)(void*source,fs_volume_metadata*metadata);
	/*
	 * Turn `root` into this filesystem's root directory: attach whatever
	 * per file state the driver needs and set its type and mode. Called
	 * once at mount time, and again for every handle that resolves onto
	 * the mount point, because there is no dentry cache to remember it.
	 * Block drivers must call filesystem_write_gate_check() before any
	 * mount-time metadata write; the core checks admission again after this
	 * callback returns.
	 */
	int(*fs_mount)(filesystem*fs,file*root);
	/*
	 * Release anything fs_mount attached to the filesystem itself.  This
	 * runs after detachment when the last open handle has gone away, not
	 * necessarily during filesystem_umount().
	 */
	int(*fs_umount)(filesystem*fs);
	/* Abort operations which can outlive detachment, before mount refs drop. */
	void(*fs_abort)(filesystem*fs);
	/* Finish writes with the mount still reachable. Lost media can detach with an error. */
	int(*fs_shutdown)(filesystem*fs,bool*finished);
	/* Write filesystem metadata and its backing store to stable storage. */
	int(*fs_sync)(filesystem*fs);
	int(*fs_fsync)(file*fo,off_t start,off_t end,bool datasync);
	int(*fs_writeback)(file*fo,off_t start,off_t end,unsigned int flags);
	int(*fs_flush)(file*fo);
	int(*fs_permission)(file*fo,const struct perm_cred*cred,uint32_t want);
	/* Shared by metadata changes and writers of the same underlying object. */
	mutex*(*fs_perm_mutex)(file*fo);
	/* cgroup2 checks metadata mutations with the opener's file credential. */
	bool perm_uses_open_cred;
	/*
	 * A write neither depends on nor changes the owner, mode or capabilities
	 * of the file, and the driver keeps its own writers in order. Writes run
	 * without the lock metadata changes take, and drop no privileges.
	 */
	bool write_skips_perm_lock;
	/* Fill the Linux statfs fields which are meaningful for this driver. */
	int(*fs_statfs)(filesystem*fs,struct statfs*st);
	/*
	 * Look one component up inside parent and hand back a new file.
	 * The core never passes "", "." or ".." down, and never passes a
	 * name containing a separator. Use file_new_child() to build the
	 * result so that the parent and filesystem references are right.
	 */
	int(*fs_open)(file*parent,file**out,const char*name,file_flag flag);
	/* Optional lookup which also returns an absolute negative-entry expiry. */
	int(*fs_open_cached)(file*parent,file**out,const char*name,file_flag flag,
		uint64_t*negative_until);
	/* Open a resolved path as an independent description, returning a reference. */
	int(*fs_open_file)(file*path,file**out,file_flag flag);
	/* The inode owns one backing reference until its final iput. */
	void*(*fs_inode_get)(file*fo);
	void(*fs_inode_put)(void*data);
	uint64_t(*fs_inode_number)(file*fo);
	int(*fs_open_inode)(file*parent,file**out,const char*name,struct inode*node,file_flag flags);
	bool(*fs_d_revalidate)(file*parent,struct inode*node,uint64_t time);
	// create a normal file, or a folder when flag has FILE_DIR
	int(*fs_create)(file*parent,file**out,const char*name,file_flag flag,mode_t mode);
	int(*fs_create_with_perm)(file*parent,file**out,const char*name,file_flag flag,const file_perm*perm);
	int(*fs_mknod)(file*parent,file**out,const char*name,file_type type,mode_t mode,dev_t rdev);
	int(*fs_symlink)(file*parent,file**out,const char*name,const char*target);
	int(*fs_link)(file*source,file*parent,const char*name);
	int(*fs_get_nlink)(file*fo,unsigned*links);
	int(*fs_symlink_with_perm)(file*parent,file**out,const char*name,const char*target,const file_perm*perm);
	/*
	 * A magic symlink may open as an object of its own instead of being
	 * followed.  Returns 1 when it produced a handle, 0 to follow normally.
	 */
	int(*fs_open_link)(file*link,file**out);
	int(*fs_readlink)(file*fo,char*target,size_t len,size_t*used);
	// release whatever fs_open attached to fo->userdata
	int(*fs_close)(file*fo);
	int (*fs_flock)(file *fo, unsigned int operation);
	int (*fs_record_lock)(file *fo, void *process, struct fd_snapshot *snapshot,
			      struct record_request *request, unsigned int operation);
	int(*fs_remove)(file*fo);
	int(*fs_move)(file*fo,file*folder);
	int(*fs_rename)(file*fo,file*folder,const char*name,file*target,unsigned flags);
	/* Case-only renames must reach the driver even for the same inode. */
	bool fs_rename_case;
	int(*fs_map)(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag);
	/* Map a page and retain its reference under the filesystem lock. */
	int(*fs_map_ref)(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag,struct page**ref);
	int(*fs_read)(file*fo,void*buff,size_t to_read,size_t*reads,off_t*pos);
	int(*fs_write)(file*fo,const void*buff,size_t to_write,size_t*writes,off_t*pos);
	/* Advance iter and pos only by bytes transferred; NULL pos uses file.pos. */
	int(*fs_read_iter)(file*fo,struct iov_iter*iter,off_t*pos);
	int(*fs_write_iter)(file*fo,struct iov_iter*iter,off_t*pos);
	int(*fs_tee)(file*in,file*out,size_t len,size_t*copied);
	int(*fs_ioctl)(
		file*fo,uint64_t action,uint64_t value,
		struct mm_struct*mm,intn_t*result
	);
	int(*fs_fiemap)(file*fo,struct fiemap_ctx*ctx);
	uint32_t(*fs_poll)(file*fo,struct poll_table*table);
	// name of the entry at position index inside the folder fo, ENOENT when done
	int(*fs_readdir)(file*fo,size_t index,char*name,size_t len,file_dirent_info*info);
	// set the file length, growing with zeroes or discarding the tail
	int(*fs_truncate)(file*fo,uint64_t size);
	// optional, the core keeps a position in file.pos when these are absent
	/* Validate a generic position without taking ownership of its storage. */
	int(*fs_check_pos)(file*fo,off_t pos);
	int(*fs_set_pos)(file*fo,off_t pos);
	int(*fs_get_pos)(file*fo,off_t*pos);
	int(*fs_get_size)(file*fo,size_t*size);
	int(*fs_get_size64)(file*fo,uint64_t*size);
	/* Wall-clock timestamps for stat(); NULL when the format keeps none. */
	int(*fs_get_times)(file*fo,file_times*times);
	/* Persistent inode metadata; check never mutates the filesystem. */
	int(*fs_get_metadata)(file*fo,file_metadata*metadata);
	int(*fs_check_metadata)(file*fo,const file_metadata*metadata);
	int(*fs_set_metadata)(file*fo,const file_metadata*metadata);
	int(*fs_get_label)(filesystem*fs,char*label,size_t capacity);
	int(*fs_set_label)(filesystem*fs,const char*label);
	/*
	 * Owners and access lists, for a format that keeps them. Without
	 * fs_get_perm every file is root's, with the mode fo->mode says.
	 * fs_get_perm reports them as they are now, not as when fo was
	 * opened, the list referenced; fs_set_perm changes what FILE_PERM_*
	 * in what says, the mode and list in one step, taking no reference.
	 */
	int(*fs_get_perm)(file*fo,file_perm*perm);
	int(*fs_set_perm)(file*fo,unsigned what,const file_perm*perm);
	// a folder's default access list, referenced, NULL for none; NULL to remove
	int(*fs_get_default_acl)(file*fo,struct perm_acl**acl);
	int(*fs_set_default_acl)(file*fo,struct perm_acl*acl);
	int (*fs_getxattr)(file *fo, const char *name, void *value, size_t size,
			   size_t *len);
	int (*fs_setxattr)(file *fo, const char *name, const void *value,
			   size_t size, int flags);
	int (*fs_listxattr)(file *fo, char *list, size_t size, size_t *len);
	int (*fs_removexattr)(file *fo, const char *name);
};
#define HAVE_fs_driver

header_func bool fs_driver_writable(const fs_driver*drv){
	if(!drv||!drv->write_gate||!drv->write_gate->snapshot||
	   !drv->write_gate->check||!drv->write_gate->exclusive_claim)return false;
	for(unsigned i=0;i<FS_WRITE_FEATURE_WORDS;i++)
		if(drv->write_gate->writable.word[i])return true;
	return false;
}

struct filesystem{
	int refcnt;
	void *security;
	unsigned cache_refs;
	/* Memory kept while nothing uses it, which bounds the idle URL mounts. */
	size_t idle_bytes;
	mutex namespace_lock;
	struct dentry*dentries,*dentry_tail;
	size_t dentry_count;
	uint64_t cache_generation;
	fs_driver*drv;
	/* Anonymous URL filesystems never participate in the global mount table. */
	bool anonymous;
	/* A background media probe reads without becoming a mounted volume owner. */
	bool probe_only;
	/* Stable identities exported through stat(2), statfs(2), and snapshots. */
	uint64_t mount_id;
	dev_t dev;
	uint64_t mount_flags;
	/* Driver policy flags that remount cannot clear. */
	uint64_t fixed_flags;
	/* Flags requested by the mount caller, visible during fs_mount(). */
	uint64_t request_flags;
	bool mount_readonly;
	/* A plain remount made the superblock read-only for every mount. */
	bool fs_readonly;
	/* Writable descriptions across every mount of this filesystem. */
	unsigned fs_writers;
	/* This mount passed the filesystem write gate with an exclusive claim. */
	bool write_admitted;
	/* The core mounted this block volume through the write gate. */
	bool write_gate_required;
	/* Mount options explicitly requested read-write. */
	bool explicit_rw;
	/* Writes stopped after a read-only fallback or driver write error. */
	bool write_stopped;
	/* An unrecoverable write error poisoned this superblock. */
	bool poisoned;
	// the folder this filesystem is mounted at, holds a reference
	file*mount;
	char name[FILE_NAME_MAX];
	/* Persistent display form; never points back into syscall scratch memory. */
	char source_name[FILE_PATH_MAX];
	/* Filesystem-specific option string supplied by the mount caller. */
	char mount_options[FILE_PATH_MAX];
	/* One delayed whole-filesystem flush shared by all open files. */
	writeback_entry f_writeback;
	mutex f_writeback_lock;
	/* First asynchronous whole-filesystem writeback error not yet fsynced. */
	int f_writeback_error;
	bool f_writeback_ref;
	bool f_writeback_blocked;
	unsigned f_writeback_active;
	/* The source is a disposable kernel-owned RAM media copy. */
	bool volatile_media;
	/* A failed final release retries once, then waits for a writeback event. */
	bool release_retry_attempted,release_retry_pending;
	bool release_retry_running,release_retry_queued,release_retry_event;
	work_struct release_retry;
	/* Immutable mount source/options supplied by filesystem_mount(). */
	void*source;
	/* Optional owner release for source objects held by anonymous filesystems. */
	void(*source_release)(void*source);
	/* Driver-owned superblock state. */
	void*userdata;
};
#define HAVE_filesystem

struct file{
	int refcnt;
	void *security;
	struct inode*f_inode;
	uint64_t cache_time;
	/* Installed descriptors plus SCM_RIGHTS references in transit. */
	unsigned fd_refs;
	bool flock_hook_used;
	/* Counts the writable description until its final close, including VMAs. */
	struct file_access_entry*write_access;
	/* Whether pread/pwrite and their vector forms may use this description. */
	bool positional_io;
	/* Credential captured when this open file description was created. */
	perm_cred*open_cred;
	/* Opened through a read-only filesystem URL view. */
	bool url_view;
	/* Object-independent notification after refcnt is decremented. */
	void(*ref_changed)(void);
	/* Serializes the position of an open file description shared by fork/dup. */
	mutex pos_lock;
	/* Cached file data and its per-open readahead state. */
	struct address_space*f_mapping;
	/* The filesystem supplied an authoritative size during truncate. */
	bool mapping_truncate_done;
	/* One delayed-writeback entry for this open file description. */
	writeback_entry f_writeback;
	mutex f_writeback_lock;
	/* First asynchronous writeback error not yet reported by fsync. */
	int f_writeback_error;
	bool f_writeback_ref;
	unsigned f_writeback_reservations;
	struct file_ra_state f_ra;
	// holds a reference, NULL only for the filesystem root
	file*parent;
	/* Temporary intrusive link used while dropping a deep path iteratively. */
	file*release_next;
	// holds a reference, NULL for the bare rootfs placeholder
	filesystem*fs;
	/* Retains mount identity and flags across lazy unmount. */
	struct mount_entry*mount;
	/* A bind alias shares this inode but owns no driver state of its own. */
	struct file*alias_of;
	/* The alias borrows fs through alias_of; this file owns a filesystem ref. */
	bool fs_borrowed;
	/* Number of live aliases that keep this file's backing stable. */
	unsigned alias_users;
	char name[FILE_NAME_MAX];
	// driver private state
	void*userdata;
	// per-open special-device state, separate from filesystem state
	void*private;
	/* Optional installer range claim on this block description. */
	struct disk_claim *block_claim;
	const file_operations*ops;
	file_type type;
	mode_t mode;
	/* Anonymous views such as procfs may have a live task owner. */
	uid_t owner_uid;
	gid_t owner_gid;
	bool owner_valid;
	dev_t rdev;
	/* Stable within the lifetime of the containing filesystem. */
	uint64_t ino;
	/* Namespace-scoped mount-edge identity for resolved handles. */
	uint64_t mount_id;
	// flags this handle was opened with
	file_flag flags;
	// generic position, used unless the driver implements fs_set_pos
	off_t pos;
};
#define HAVE_file

extern uint64_t file_mount_flags(const file*fo);
extern uint64_t filesystem_mount_flags(file*fo);
extern bool filesystem_mount_has_option(const filesystem*fs,const char*option);
extern bool filesystem_write_requested(const filesystem*fs);
extern bool filesystem_write_required(const filesystem*fs);
extern int filesystem_write_gate_check(filesystem*fs);
extern void filesystem_write_fallback(filesystem*fs);
extern int filesystem_write_fallback_driver(filesystem*fs);
extern void filesystem_write_failed(filesystem*fs,int error);
/* The volume's device is gone: nothing can be written back any more. */
extern bool filesystem_gone(const filesystem*fs);
/* Write back what mounted volumes on disk, or stacked above it, still hold. */
extern int filesystem_sync_disk(struct gendisk*disk);
extern int file_mapping_policy(file*fo,file_flag access);
extern void file_mapping_invalidate_mount(
	filesystem*fs,uint64_t mount_id,uint64_t old_flags,uint64_t new_flags
);
extern void file_mapping_invalidate_fs(filesystem*fs,uint64_t flags);
/* Hold a mount writer slot across a check and its filesystem mutation. */
extern int file_mount_writer_get(file *fo);
extern void file_mount_writer_put(file *fo);
#ifdef CONFIG_FULL_SELFTEST
typedef void (*filesystem_mutation_test_hook)(file *fo);
typedef int (*filesystem_sync_test_hook)(filesystem *fs);
extern void filesystem_set_mutation_test_hook(
	filesystem_mutation_test_hook hook
);
extern void filesystem_set_sync_test_hook(filesystem_sync_test_hook hook);
extern void filesystem_test_mutation_hook(file *fo);
extern int filesystem_test_set_superblock_readonly(file *fo, bool readonly);
#endif
extern struct file*file_mount_namespace_rebind(struct file*fo,mnt_namespace*to);

header_func bool file_same_mount(const file*left,const file*right){
	return left&&right&&left->fs==right->fs&&left->mount==right->mount;
}

/* The offset an I/O callback operates on, and where a completed I/O lands. */
header_func off_t file_io_offset(file*fo,off_t*pos){
	return pos?*pos:fo->pos;
}

header_func void file_io_advance(file*fo,off_t*pos,size_t done){
	if(pos)*pos+=(off_t)done;
	else fo->pos+=(off_t)done;
}

/* Kernel-internal mount table record; this is not a userspace ABI. */
typedef struct filesystem_mount_record{
	uint64_t mount_id;
	uint64_t parent_id;
	dev_t dev;
	uint64_t flags;
	uint64_t magic;
	char root[FILE_PATH_MAX];
	char source[FILE_PATH_MAX];
	char target[FILE_PATH_MAX];
	char type[FILE_NAME_MAX];
	char options[FILE_PATH_MAX];
}filesystem_mount_record;
#endif

#if defined(HAVE_file)

// kernel/fs/core/init.c: create the root of the filesystem tree
extern void filesystem_init(void);

// kernel/fs/core/init.c: the root folder, no reference is taken
extern file*filesystem_get_root(void);

// kernel/fs/core/fs.c: reference counting
extern filesystem*filesystem_ref(filesystem*f);
extern filesystem*filesystem_ref_live(filesystem*f);
extern void filesystem_unref(filesystem*f);
extern filesystem*filesystem_new(void);
extern void filesystem_release_retry(filesystem*f);
extern file*file_ref(file*f);
extern void file_unref(file*f);
extern int file_unref_close(file*f);
extern int file_ref_count(file*f);
#ifdef CONFIG_SELFTEST
/* How many file sources are mounted by URL. */
extern unsigned file_url_cached_sources(void);
#endif
extern void file_fd_ref(file*f);
extern void file_fd_unref(file*f);
extern bool file_fd_last(file*f);
extern file*file_new(void);
extern void file_set_mount(file *fo, struct mount_entry *mount);
extern void file_get_open_cred(const file*fo,perm_cred*cred);
/* A directory alias for a bind mount, rooted at parent/name. */
extern file*file_new_alias(file*source,file*parent,const char*name);
/* A private handle view sharing an inode while carrying independent flags. */
extern file *file_new_mount_view(file *source, struct mount_entry *mount);
/* A child whose opener credential is inherited before publication. */
extern file*file_new_child_open_cred(file*parent,const char*name,file_type type);

#if defined(HAVE_fs_driver)
// kernel/fs/core/driver.c: make a filesystem driver available for mounting
extern int fs_driver_register(fs_driver*drv);

/* Snapshot registered filesystem types; registry entries never unregister. */
extern int fs_driver_snapshot(
	fs_driver**out,size_t cap,size_t*written,size_t*total
);
// kernel/fs/core/driver.c: advances when a filesystem type is registered
extern uint64_t fs_driver_generation(void);

// kernel/fs/core/driver.c: find a registered driver by name
extern fs_driver*fs_driver_lookup(const char*name);

// kernel/fs/core/driver.c: log every registered driver
extern void fs_driver_dump(void);

/*
 * kernel/fs/core/driver.c: attach a filesystem to the folder at.
 *
 * The mount is recorded against the folder's resolved path, so it survives
 * the fact that there is no dentry cache: every later resolution that lands
 * on that path is redirected into the mounted filesystem.
 */
extern int filesystem_mount(
	file*at,
	const char*driver,
	const char*name,
	void*userdata,
	filesystem**out
);

/* Extended mount entry point used by mount(2); the legacy wrapper uses zero. */
extern int filesystem_mount_ex(
	file*at,const char*driver,const char*name,void*userdata,
	uint64_t flags,const char*options,filesystem**out
);
/* Serialize path-keyed mount table changes with directory renames. */
extern int filesystem_mount_path_begin(void);
extern void filesystem_mount_path_end(void);

// kernel/fs/core/driver.c: detach the filesystem mounted at a folder
extern int filesystem_umount(file*at);
extern int filesystem_umount2(file*at,unsigned flags);
/* New mount edge sharing source's inode, rooted at target. */
extern int filesystem_bind(file*source,file*target,bool recursive);
/* Move the mount rooted at source to target, preserving its identity. */
extern int filesystem_move(file*source,file*target);
extern int filesystem_remount(file*at,uint64_t flags);
extern int filesystem_set_propagation(file*at,uint64_t flags,bool recursive);
/* Atomically make new_root the task root and reattach the old root at put_old. */
extern int filesystem_pivot_root(file*new_root,file*put_old);

/* Boot-only root replacement; ordinary unmount deliberately refuses "/". */
extern int filesystem_replace_root(file*root);

/* EAGAIN means a mount move is in flight; NULL means genuinely unmounted. */
extern int filesystem_lookup_mount_checked(const char*path,filesystem**out);

// kernel/fs/core/driver.c: log every mount
extern void filesystem_dump_mounts(void);

/* Flush every currently mounted filesystem, continuing after an error. */
extern int filesystem_sync_all(void);

/*
 * Take a coherent, read-only snapshot of the mount table.  The first cap
 * entries are copied, written reports how many fitted, and total reports the
 * complete table size.  Callers can query with a NULL output and cap zero.
 */
extern int filesystem_mount_snapshot(
	filesystem_mount_record*out,size_t cap,size_t*written,size_t*total
);

/* kernel/fs/core/mount-view.c: the caller's mount namespace. */
extern uint64_t filesystem_mount_namespace_current(void);
/* The namespace of a task instance, 0 when it does not exist. */
extern int filesystem_mount_namespace_of_task(
	pid_t pid,uint64_t start_ns,uint64_t*id
);
extern bool filesystem_mount_namespace_may_read(
	const struct task*target,uid_t reader_uid,bool reader_cap_sys_ptrace
);
/* A namespace's lifetime identity and current generation, 0 when unknown. */
extern uint64_t filesystem_mount_namespace_instance(uint64_t id);
extern uint64_t filesystem_mount_namespace_generation(uint64_t id);
/* One namespace's coherent mount snapshot; ns must be held by the caller. */
extern int filesystem_mount_snapshot_ns(
	mnt_namespace*ns,filesystem_mount_record*out,size_t cap,
	size_t*written,size_t*total
);
/* One namespace's coherent mount snapshot. */
extern int filesystem_mount_namespace_snapshot(
	uint64_t id,filesystem_mount_record*out,size_t cap,
	size_t*written,size_t*total
);

/*
 * Shared mount option and escaping serializer: the text views and the bus
 * Entries snapshot take IDs, options and escaping from the same record.
 */
extern size_t filesystem_mount_option_count(uint64_t flags,const char*extra);
extern int filesystem_mount_option(
	uint64_t flags,const char*extra,size_t index,char*out,size_t size
);
extern int filesystem_mount_escape(
	char*out,size_t size,const char*value,size_t*used
);
#endif

// kernel/fs/core/fs.c: allocate a child of parent, for driver use
extern file*file_new_child(file*parent,const char*name,file_type type);

// kernel/fs/core/path.c: absolute path of a file
extern char*file_get_path(file*file,char*out,size_t len);
/* Path relative to root, or NULL when the file is not below it. */
extern char*file_get_path_from_root(file*root,file*file,char*out,size_t len);

// kernel/fs/core/path.c: append the path of a file to out
extern char*file_append_path(file*file,char*out,size_t len);

/*
 * kernel/fs/core/open.c: resolve path relative to parent (or to the root
 * when parent is NULL or path is absolute) and return a new handle.
 * Filesystem URLs use driver://[source]/path and never enter the mount table.
 * A source is a block selector, a path, or another URL; nested brackets pair,
 * and %5B, %5D and %25 stand for literal brackets and percent signs.
 * "." and ".." are handled by the core, ".." at the root stays at the root.
 */
extern int file_open(file*parent,file**out,const char*name,file_flag flag);
extern int file_open_retry(
	file*parent,file**out,const char*name,file_flag flag
);

typedef enum fs_mount_restart_action{
	FS_MOUNT_RESTART_SKIP,
	FS_MOUNT_RESTART_WAITED,
	FS_MOUNT_RESTART_EXPIRED,
}fs_mount_restart_action;

extern fs_mount_restart_action filesystem_mount_restart_retry(
	uint64_t*deadline
);

/* As file_open(), with an explicit mode for a newly created final component. */
extern int file_open_mode(
	file*parent,file**out,const char*name,file_flag flag,mode_t mode
);
/* Open one component without consulting the process mount or alias tree. */
extern int file_open_private(
	file*parent,file**out,const char*name,file_flag flag,mode_t mode
);
/* True when path starts with a valid filesystem URL scheme and ://. */
extern bool file_path_is_url(const char*path);
/* Decode and return the bracketed URL source; the caller frees it. */
extern int file_url_get_source(const char*url,char**source);

// kernel/fs/core/open.c: resolve exactly one component inside parent
extern int file_lookup(file*parent,file**out,const char*name,file_flag flag);

// kernel/fs/core/open.c: drop a handle, an alias of file_unref
extern int file_close(file*fo);

// kernel/fs/core/ops.c: true when a handle was opened with every given flag
extern bool file_has_flag(file*fo,file_flag flag);

extern int file_remove(file*fo);
/* Kernel-owned removal: the caller has already fixed and trusted the name. */
extern int file_remove_kernel(file*fo);
extern int file_remove_name_kernel(file*parent,const char*name);
extern int file_sync(file*fo);
extern int file_fsync(file*fo,off_t start,off_t end,bool datasync);
extern int file_writeback(file*fo,off_t start,off_t end,unsigned int flags);
extern int file_mark_writeback(file*fo,size_t bytes);
extern int file_writeback_reserve(file*fo,filesystem**reserved_fs);
extern void file_writeback_release_reservation(file*fo,filesystem*fs);
extern bool file_can_direct(file*fo);
extern int file_link(file*source,file*parent,const char*name);
extern int file_move(file*fo,file*folder);
extern int file_rename(file*fo,file*folder,const char*name);
extern int file_rename_flags(file*fo,file*folder,const char*name,unsigned flags);
extern int file_rename_target_check_cred(
	const perm_cred*cred,uid_t folder_uid,mode_t folder_mode,uid_t target_uid
);
extern int file_rename_target_check(file*folder,file*target);
extern int file_map(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag);
/* An optional page result owns a reference that the caller must release. */
extern int file_map_ref(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag,struct page**ref);
extern int file_ioctl(
	file*fo,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result
);
extern uint32_t file_poll(file*fo,struct poll_table*table);
extern bool file_can_poll(file*fo);

// kernel/fs/core/ops.c: filesystem statistics for the handle's mount
extern int file_statfs(file*fo,struct statfs*st);

// kernel/fs/core/map.c: read a whole file into a new zero terminated buffer
extern int file_read_all(file*fo,void**data,size_t*len);

/*
 * kernel/fs/core/ops.c: name of the entry at a position in a folder. Start at
 * zero and go on from info->next, or from *pos, which file_readdir() moves.
 */
extern int file_readdir(file*fo,size_t*pos,char*name,size_t len);
extern int file_readdir_info(file*fo,size_t index,char*name,size_t len,file_dirent_info*info);

// kernel/fs/core/ops.c: create a file or, with FILE_DIR, a folder
extern int file_create(file*parent,file**out,const char*name,file_flag flag,mode_t mode);
/* Create as the kernel, then give the trusted result to uid/gid with mode 0600. */
extern int file_create_owner(
	file*parent,file**out,const char*name,file_flag flag,
	mode_t mode,uid_t uid,gid_t gid
);

// kernel/fs/core/ops.c: convenience wrappers over file_create
extern int file_mkdir(file*parent,file**out,const char*name,mode_t mode);

// create a character, block, or socket special file
extern int file_mknod(
	file*parent,file**out,const char*name,
	file_type type,mode_t mode,dev_t rdev
);

// create and inspect symbolic links
extern int file_symlink(file*parent,file**out,const char*name,const char*target);
extern int file_readlink(file*fo,char*target,size_t len,size_t*used);

// mode bits including the file type, for stat-compatible callers
extern mode_t file_get_mode(file*fo);

/*
 * kernel/fs/core/perm.c: owners, permissions and access lists.
 *
 * Every lookup takes search permission on the folder it looks in, an open
 * the permissions its flags ask for, and making, removing or renaming a
 * name write and search permission on its folder, the sticky bit keeping
 * others' names in it theirs. All of them are the current task's to pass,
 * with its effective ids; root passes them all, but runs only what someone
 * may execute.
 */
// as they are now: the list referenced, let go with file_perm_fini
extern int file_get_perm(file*fo,file_perm*perm);
extern int file_noatime_permission(file*fo);
extern void file_perm_fini(file_perm*perm);
// 0 or EACCES: whether the current task, or cred, may do want (PERM_*) to fo
extern int file_permission(file*fo,uint32_t want);
extern int file_permission_cred(file*fo,const struct perm_cred*cred,uint32_t want);
// chmod and chown, -1 keeping an id, by the owner or root as POSIX says
extern int file_chmod(file*fo,mode_t mode);
/*
 * A file cut by a user other than root runs as nobody else after: its
 * set-id bits go. A write drops them in the driver, under the lock it
 * writes under, as tmpfs does, rather than at a cost for every write.
 */
extern int file_chown(file*fo,uid_t uid,gid_t gid);
/*
 * The access or default list (ACL_TYPE_*) in its extended attribute form:
 * get writes up to cap bytes and says the length in *len, ERANGE when it
 * does not fit and ENODATA when there is none; set takes len 0 to remove.
 */
extern int file_get_acl(file*fo,int type,void*buf,size_t cap,size_t*len);
extern int file_set_acl(file*fo,int type,const void*data,size_t len);

// kernel/fs/core/ops.c: set the length of a file
extern int file_truncate(file*fo,uint64_t size);
extern bool file_mapping_uncached(file*fo);
extern bool file_mapping_external(file*fo);

extern int file_read(file*fo,void*buff,size_t to_read,size_t*reads);
extern int file_read_iter(file*fo,struct iov_iter*iter,off_t*pos);
extern int file_write_iter(file*fo,struct iov_iter*iter,off_t*pos);
extern int file_read_at(
	file*fo,off_t off,void*buff,size_t to_read,size_t*reads
);
extern int file_read_user(
	file*fo,struct mm_struct*mm,uintn_t buff,size_t to_read,size_t*reads
);
extern int file_pread(file*fo,off_t off,void*buff,size_t to_read);
extern int file_pread_direct(file*fo,off_t off,void*buff,size_t to_read);
/* Refuse existing writers and block new writable opens until release. The
 * guard owns a file reference; callbacks/IO run without access-table locks. */
extern int file_read_guard_acquire(file*fo,file_read_guard**out);
extern file_read_guard*file_read_guard_ref(file_read_guard*guard);
extern void file_read_guard_release(file_read_guard*guard);
extern int file_extent_pin_acquire(file*fo,file_read_guard**out);
extern bool file_is_extent_pinned(file*fo);
extern file*file_read_guard_file(file_read_guard*guard);
extern bool gendisk_has_extent_pin(const void*disk);
extern bool gendisk_ino_is_extent_pinned(const void*disk,ino_t ino);
extern int file_write(file*fo,const void*buff,size_t to_write,size_t*writes);
extern int file_write_at(
	file*fo,off_t off,const void*buff,size_t to_write,size_t*writes
);
extern int file_tee(file*in,file*out,size_t len,size_t*copied);
extern bool file_is_pipe(file*fo);
/*
 * kernel/fs/core/transfer.c: move up to size bytes, at *in_off and *out_off,
 * which it advances, or for NULL at the position of the file. Once some moved
 * it is no error if the rest cannot, and unless the whole is asked for it
 * waits for no pipe then.
 */
extern int file_transfer_data(
	file*in,off_t*in_off,file*out,off_t*out_off,
	size_t size,bool whole,size_t*moved
);
extern int file_write_user(
	file*fo,struct mm_struct*mm,uintn_t buff,size_t to_write,size_t*writes
);
extern int file_pwrite(file*fo,off_t off,const void*buff,size_t to_write);
extern int file_pwrite_direct(file*fo,off_t off,const void*buff,size_t to_write);
extern int file_set_pos(file*fo,off_t pos);
extern int file_add_pos(file*fo,int64_t pos);
extern int file_get_pos(file*fo,off_t*pos);
extern int file_get_pos_snapshot(file *fo, off_t *pos);
extern int file_get_size(file*fo,size_t*pos);
extern int file_get_size64(file*fo,uint64_t*size);
extern int file_get_times(file*fo,file_times*times);
extern int file_seek(file*fo,off_t off,int whence,off_t*pos);

// kernel/fs/procfs/procfs.c: mount the kernel proc filesystem at /proc
extern int procfs_init(void);

// kernel/fs/kifs/kifs.c: register the in kernel filesystem and mount the root
extern int kifs_init(void);
/* Immutable image bytes for trusted kernel bootstrap consumers. */
extern int kifs_image_file(const char*path,const void**data,size_t*size);

#endif

#ifdef __cplusplus
}
#endif
#endif
