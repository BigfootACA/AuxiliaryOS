#include<kernel/core/asm.h>

.section .rodata,"a"

.macro incbin dir, file
	.incbin "\dir\file"
.endm

#if defined(__arm__)
#define KIFS_ASM_VAR64(_name,_val) DECL_ASM_VAR(_name);.long (_val), 0;DECL_ASM_END(_name)
#else
#define KIFS_ASM_VAR64(_name,_val) DECL_ASM_VAR64(_name,_val)
#endif

#ifdef CONFIG_KIFS_COMPRESS_ZSTD
.pushsection .kifs.raw,"a"
.Lpayload:
.popsection
#define KIFS_FILE(id,path,dir,file,mode) \
	.pushsection .kifs.raw,"a"; \
	.balign 0x1000; \
	.Lstart_##id:; incbin dir file; .Lend_##id:; \
	.popsection; \
	.balign 8; \
	KIFS_ASM_VAR64(fs_kifs_##id##_offset,.Lstart_##id - .Lpayload); \
	KIFS_ASM_VAR64(fs_kifs_##id##_len,.Lend_##id - .Lstart_##id);
#elif defined(CONFIG_KIFS_BUILTIN)
#define KIFS_FILE(id,path,dir,file,mode) \
	.balign 0x1000; \
	DECL_ASM_VAR(fs_kifs_##id##_data); \
	incbin dir file; \
	END_ASM_VAR(fs_kifs_##id##_data); \
	.set fs_kifs_##id##_size,(. - fs_kifs_##id##_data); \
	.balign 8; \
	KIFS_ASM_VAR64(fs_kifs_##id##_len,fs_kifs_##id##_size);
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

#ifdef CONFIG_KIFS_COMPRESS_ZSTD
.pushsection .kifs.raw,"a"
.balign 0x1000
.set kifs_raw_bytes,(. - .Lpayload)
.popsection
.balign 8
KIFS_ASM_VAR64(kifs_payload_size,kifs_raw_bytes)
#endif
