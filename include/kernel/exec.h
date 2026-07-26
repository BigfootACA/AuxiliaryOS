#ifndef _KERNEL_EXEC_H
#define _KERNEL_EXEC_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct exec_loader exec_loader;
typedef struct exec_loader_handler exec_loader_handler;
typedef enum exec_type exec_type;

enum exec_type{
	EXEC_EXECUTABLE,
	EXEC_LINUX_EXEC,
	EXEC_EFI,
};

struct exec_loader_handler{
	const char*name;
	int(*probe)(file*fo);
	int(*init)(exec_loader*ld);
	int(*load_head)(exec_loader*ld);
	int(*fini)(exec_loader*ld);
};
#define HAVE_exec_loader_handler

#if defined(HAVE_file)
struct exec_loader{
	int refcnt;
	file*file;
	exec_type exec;
	exec_loader_handler*hand;
	void*userdata;
};
#define HAVE_exec_loader
#endif

#if defined(HAVE_exec_loader)
extern exec_loader*exec_loader_new_with(exec_loader_handler*hand);
extern exec_loader*exec_loader_new(const char*name);
extern void exec_loader_unref(exec_loader*ld);
extern int exec_loader_load_path(exec_loader*ld,const char*path);
extern exec_loader*exec_loader_new_path(const char*path);
#if defined(HAVE_file)
extern exec_loader_handler*exec_loader_probe(file*f);
extern exec_loader*exec_loader_new_file(file*f);
extern int exec_loader_load_file(exec_loader*ld,file*f);
#endif
#endif

#if defined(INITDATA)&&defined(HAVE_exec_loader_handler)
#define REGISTER_EXEC_HANDLER(_key) \
	static const exec_loader_handler exec_loader_handler_##_key;\
	INITDATA(exec_loader_handler_##_key,INITDATA_EXEC_HANDLER,&exec_loader_handler_##_key);\
	static const exec_loader_handler exec_loader_handler_##_key=
#endif
#ifdef __cplusplus
}
#endif
#endif
