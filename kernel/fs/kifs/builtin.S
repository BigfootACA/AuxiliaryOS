#include<kernel/core/asm.h>

.section .rodata,"a"

.macro incbin dir, file
	.incbin "\dir\file"
.endm

#ifdef CONFIG_KIFS_BUILTIN
#define KIFS_FILE(id,path,dir,file,mode) \
	.balign 0x1000; \
	DECL_ASM_VAR(fs_kifs_##id##_data); \
	incbin dir file; \
	END_ASM_VAR(fs_kifs_##id##_data); \
	.set fs_kifs_##id##_size,(. - fs_kifs_##id##_data); \
	.balign 8; \
	DECL_ASM_VAR64(fs_kifs_##id##_len,fs_kifs_##id##_size);
#else
#define KIFS_FILE(id,path,dir,file,mode)
#endif
#define KIFS_DIR(path)
#define KIFS_MASKED_FILE(id,path,dir,file,mode) KIFS_FILE(id,path,dir,file,mode)
#define KIFS_CAP_FILE(id,path,dir,file,mode,permitted,inheritable,effective) KIFS_FILE(id,path,dir,file,mode)
#undef linux
#define KIFS_LINK(path,target)
#define KIFS_TEXT(id,path,text)
#include"contents.h"
#ifdef KIFS_TEST_CONTENTS
#include"contents-test.h"
#endif
