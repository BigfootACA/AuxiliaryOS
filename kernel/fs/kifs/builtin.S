#include<defines.h>
#include<limits.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>

.section .rodata,"a"

.macro incbin dir, file
	.incbin "\dir\file"
.endm

.balign 0x1000
DECL_ASM_VAR(fs_kifs_object_esysmgr_data)
	incbin OUTDIR /user/esysmgr.stripped.elf
END_ASM_VAR(fs_kifs_object_esysmgr_data)
DECL_ASM_VAR64(fs_kifs_object_esysmgr_len,(. - fs_kifs_object_esysmgr_data))

.balign 0x1000
DECL_ASM_VAR(fs_kifs_object_libyaml_data)
	incbin OUTDIR /user/libyaml.stripped.so
END_ASM_VAR(fs_kifs_object_libyaml_data)
DECL_ASM_VAR64(fs_kifs_object_libyaml_len,(. - fs_kifs_object_libyaml_data))

.balign 0x1000
DECL_ASM_VAR(fs_kifs_object_libcjson_data)
	incbin OUTDIR /user/libcjson.stripped.so
END_ASM_VAR(fs_kifs_object_libcjson_data)
DECL_ASM_VAR64(fs_kifs_object_libcjson_len,(. - fs_kifs_object_libcjson_data))

/* The units esysmgr needs here: a login on the console, and a test boot's test. */
DECL_ASM_VAR(fs_kifs_object_unit_getty_data)
	incbin UNITDIR /getty.yaml
END_ASM_VAR(fs_kifs_object_unit_getty_data)
DECL_ASM_VAR64(fs_kifs_object_unit_getty_len,(. - fs_kifs_object_unit_getty_data))

DECL_ASM_VAR(fs_kifs_object_unit_ktest_data)
	incbin UNITDIR /ktest.yaml
END_ASM_VAR(fs_kifs_object_unit_ktest_data)
DECL_ASM_VAR64(fs_kifs_object_unit_ktest_len,(. - fs_kifs_object_unit_ktest_data))

DECL_ASM_VAR(fs_kifs_object_unit_ktest_run_data)
	incbin UNITDIR /ktest-run.yaml
END_ASM_VAR(fs_kifs_object_unit_ktest_run_data)
DECL_ASM_VAR64(fs_kifs_object_unit_ktest_run_len,(. - fs_kifs_object_unit_ktest_run_data))

.balign 0x1000
DECL_ASM_VAR(fs_kifs_object_ktest_data)
	incbin OUTDIR /user/ktest.stripped.elf
END_ASM_VAR(fs_kifs_object_ktest_data)
DECL_ASM_VAR64(fs_kifs_object_ktest_len,(. - fs_kifs_object_ktest_data))

.balign 0x1000
DECL_ASM_VAR(fs_kifs_object_ktools_data)
	incbin OUTDIR /user/ktools.stripped.elf
END_ASM_VAR(fs_kifs_object_ktools_data)
DECL_ASM_VAR64(fs_kifs_object_ktools_len,(. - fs_kifs_object_ktools_data))

.balign 0x1000
DECL_ASM_VAR(fs_kifs_object_sh_data)
	incbin OUTDIR /user/sh.stripped.elf
END_ASM_VAR(fs_kifs_object_sh_data)
DECL_ASM_VAR64(fs_kifs_object_sh_len,(. - fs_kifs_object_sh_data))

.balign 0x1000
DECL_ASM_VAR(fs_kifs_object_toolbox_data)
	incbin OUTDIR /user/toolbox.stripped.elf
END_ASM_VAR(fs_kifs_object_toolbox_data)
DECL_ASM_VAR64(fs_kifs_object_toolbox_len,(. - fs_kifs_object_toolbox_data))

.balign 0x1000
DECL_ASM_VAR(fs_kifs_object_ldso_data)
	incbin OUTDIR /user/ldso.stripped.elf
END_ASM_VAR(fs_kifs_object_ldso_data)
DECL_ASM_VAR64(fs_kifs_object_ldso_len,(. - fs_kifs_object_ldso_data))

.balign 0x1000
DECL_ASM_VAR(fs_kifs_object_libc_data)
	incbin OUTDIR /user/libc.stripped.so
END_ASM_VAR(fs_kifs_object_libc_data)
DECL_ASM_VAR64(fs_kifs_object_libc_len,(. - fs_kifs_object_libc_data))
