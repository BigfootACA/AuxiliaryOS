#ifndef FILESYSTEM_H
#define FILESYSTEM_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct file file;
typedef struct filesystem filesystem;
typedef struct fs_driver fs_driver;
typedef enum file_type file_type;
typedef enum file_flag file_flag;

enum file_type{
	FILE_NORMAL,
	FILE_FOLDER,
};

enum file_flag{
	FILE_READ  = 0x01,
	FILE_WRITE = 0x02,
	FILE_EXEC  = 0x04,
	FILE_RW    = FILE_READ|FILE_WRITE,
	FILE_ROX   = FILE_READ|FILE_EXEC,
	FILE_RWX   = FILE_READ|FILE_WRITE|FILE_EXEC,
};

struct fs_driver{
	char name[256];
	uint64_t sign;
	int(*fs_open)(file*parent,file**out,const char*name,file_flag flag);
	int(*fs_close)(file*fo);
	int(*fs_remove)(file*fo);
	int(*fs_move)(file*fo,file*folder);
	int(*fs_map)(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag);
	int(*fs_read)(file*fo,void*buff,size_t to_read,size_t*reads);
	int(*fs_write)(file*fo,const void*buff,size_t to_write,size_t*writes);
	int(*fs_ioctl)(file*fo,uint64_t action,uint64_t value);
	int(*fs_set_pos)(file*fo,off_t pos);
	int(*fs_get_pos)(file*fo,off_t*pos);
	int(*fs_get_size)(file*fo,size_t*pos);
};
#define HAVE_fs_driver

struct filesystem{
	int refcnt;
	fs_driver*drv;
	file*mount;
	char name[256];
	void*userdata;
};
#define HAVE_filesystem

struct file{
	int refcnt;
	file*parent;
	filesystem*fs;
	char name[256];
	void*userdata;
	file_type type;
	mode_t mode;
};
#define HAVE_file

extern void filesystem_init(void);
extern file*filesystem_get_root(void);
extern filesystem*filesystem_ref(filesystem*f);
extern void filesystem_unref(filesystem*f);
extern filesystem*filesystem_new(void);
extern file*file_ref(file*f);
extern void file_unref(file*f);
extern file*file_new(void);
extern char*file_get_path(file*file,char*out,size_t len);
extern char*file_append_path(file*file,char*out,size_t len);
extern int file_open(file*parent,file**out,const char*name,file_flag flag);
extern int file_close(file*fo);
extern int file_remove(file*fo);
extern int file_move(file*fo,file*folder);
extern int file_map(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag);
extern int file_read(file*fo,void*buff,size_t to_read,size_t*reads);
extern int file_pread(file*fo,off_t off,void*buff,size_t to_read);
extern int file_write(file*fo,const void*buff,size_t to_write,size_t*writes);
extern int file_pwrite(file*fo,off_t off,const void*buff,size_t to_write);
extern int file_ioctl(file*fo,uint64_t action,uint64_t value);
extern int file_set_pos(file*fo,off_t pos);
extern int file_add_pos(file*fo,int64_t pos);
extern int file_get_pos(file*fo,off_t*pos);
extern int file_get_size(file*fo,size_t*pos);

#ifdef __cplusplus
}
#endif
#endif