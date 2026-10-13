#ifndef _PE_H
#define _PE_H
#ifndef _ASM_FILE
#include <stdint.h>
#endif
#ifdef __cplusplus
extern "C"{
#endif
#define PE_MAGIC                        0x4550
#define PE32_MAGIC                      0x010B
#define PE64_MAGIC                      0x020B
#define PE_MACH_I386                    0x014c
#define PE_MACH_R3000                   0x0162
#define PE_MACH_R4000                   0x0166
#define PE_MACH_R10000                  0x0168
#define PE_MACH_WCEMIPSV2               0x0169
#define PE_MACH_ALPHA                   0x0184
#define PE_MACH_SH3                     0x01a2
#define PE_MACH_SH3DSP                  0x01a3
#define PE_MACH_SH3E                    0x01a4
#define PE_MACH_SH4                     0x01a6
#define PE_MACH_SH5                     0x01a8
#define PE_MACH_ARM                     0x01c0
#define PE_MACH_ARMV7                   0x01c4
#define PE_MACH_ARMNT                   0x01c4
#define PE_MACH_ARM64                   0xaa64
#define PE_MACH_THUMB                   0x01c2
#define PE_MACH_AM33                    0x01d3
#define PE_MACH_POWERPC                 0x01F0
#define PE_MACH_POWERPCFP               0x01f1
#define PE_MACH_IA64                    0x0200
#define PE_MACH_MIPS16                  0x0266
#define PE_MACH_ALPHA64                 0x0284
#define PE_MACH_MIPSFPU                 0x0366
#define PE_MACH_MIPSFPU16               0x0466
#define PE_MACH_AXP64                   PE_MACH_ALPHA64
#define PE_MACH_TRICORE                 0x0520
#define PE_MACH_CEF                     0x0CEF
#define PE_MACH_EBC                     0x0EBC
#define PE_MACH_AMD64                   0x8664
#define PE_MACH_M32R                    0x9041
#define PE_MACH_CEE                     0xc0ee
#define PE_FLAG_RELOCS_STRIPPED         0x0001
#define PE_FLAG_EXECUTABLE_IMAGE        0x0002
#define PE_FLAG_LINE_NUMS_STRIPPED      0x0004
#define PE_FLAG_LOCAL_SYMS_STRIPPED     0x0008
#define PE_FLAG_AGGRESIVE_WS_TRIM       0x0010
#define PE_FLAG_LARGE_ADDRESS_AWARE     0x0020
#define PE_FLAG_BYTES_REVERSED_LO       0x0080
#define PE_FLAG_32BIT_MACHINE           0x0100
#define PE_FLAG_DEBUG_STRIPPED          0x0200
#define PE_FLAG_REMOVABLE_RUN_FROM_SWAP 0x0400
#define PE_FLAG_NET_RUN_FROM_SWAP       0x0800
#define PE_FLAG_SYSTEM                  0x1000
#define PE_FLAG_DLL                     0x2000
#define PE_FLAG_UP_SYSTEM_ONLY          0x4000
#define PE_FLAG_BYTES_REVERSED_HI       0x8000
#define PE_SUBSYS_NATIVE                0x01
#define PE_SUBSYS_WIN_GUI               0x02
#define PE_SUBSYS_WIN_CUI               0x03
#define PE_SUBSYS_OS2_CUI               0x05
#define PE_SUBSYS_POSIX_CUI             0x07
#define PE_SUBSYS_NATIVE_WIN            0x08
#define PE_SUBSYS_WINCE_GUI             0x09
#define PE_SUBSYS_EFI_APP               0x0A
#define PE_SUBSYS_EFI_BS_DXE            0x0B
#define PE_SUBSYS_EFI_RT_DXE            0x0C
#define PE_SUBSYS_EFI_ROM               0x0D
#define PE_SUBSYS_XBOX                  0x0E
#define PE_SUBSYS_WINBOOT               0x0F
#define PE_SCN_TYPE_NO_PAD              0x00000008
#define PE_SCN_CNT_CODE                 0x00000020
#define PE_SCN_HAVE_INIT_DATA           0x00000040
#define PE_SCN_HAVE_UNINIT_DATA         0x00000080
#define PE_SCN_LNK_OTHER                0x00000100
#define PE_SCN_LNK_INFO                 0x00000200
#define PE_SCN_LNK_REMOVE               0x00000800
#define PE_SCN_LNK_COMDAT               0x00001000
#define PE_SCN_NO_DEFER_SPEC_EXC        0x00004000
#define PE_SCN_GPREL                    0x00008000
#define PE_SCN_MEM_PURGEABLE            0x00020000
#define PE_SCN_MEM_LOCKED               0x00040000
#define PE_SCN_MEM_PRELOAD              0x00080000
#define PE_SCN_ALIGN_1BYTES             0x00100000
#define PE_SCN_ALIGN_2BYTES             0x00200000
#define PE_SCN_ALIGN_4BYTES             0x00300000
#define PE_SCN_ALIGN_8BYTES             0x00400000
#define PE_SCN_ALIGN_16BYTES            0x00500000
#define PE_SCN_ALIGN_32BYTES            0x00600000
#define PE_SCN_ALIGN_64BYTES            0x00700000
#define PE_SCN_ALIGN_128BYTES           0x00800000
#define PE_SCN_ALIGN_256BYTES           0x00900000
#define PE_SCN_ALIGN_512BYTES           0x00A00000
#define PE_SCN_ALIGN_1024BYTES          0x00B00000
#define PE_SCN_ALIGN_2048BYTES          0x00C00000
#define PE_SCN_ALIGN_4096BYTES          0x00D00000
#define PE_SCN_ALIGN_8192BYTES          0x00E00000
#define PE_SCN_ALIGN_MASK               0x00F00000
#define PE_SCN_LNK_NRELOC_OVFL          0x01000000
#define PE_SCN_MEM_DISCARDABLE          0x02000000
#define PE_SCN_MEM_NOT_CACHED           0x04000000
#define PE_SCN_MEM_NOT_PAGED            0x08000000
#define PE_SCN_MEM_SHARED               0x10000000
#define PE_SCN_MEM_EXECUTE              0x20000000
#define PE_SCN_MEM_READ                 0x40000000
#define PE_SCN_MEM_WRITE                0x80000000
#define PE_SCN_MEM_RO                   PE_SCN_MEM_READ
#define PE_SCN_MEM_WO                   PE_SCN_MEM_WRITE
#define PE_SCN_MEM_RW                   PE_SCN_MEM_RO|PE_SCN_MEM_WO
#define PE_SCN_MEM_ROX                  PE_SCN_MEM_RO|PE_SCN_MEM_EXECUTE
#define PE_SCN_MEM_WOX                  PE_SCN_MEM_WO|PE_SCN_MEM_EXECUTE
#define PE_SCN_MEM_RWX                  PE_SCN_MEM_RW|PE_SCN_MEM_EXECUTE
#define PE_CLASS_NULL                   0x00
#define PE_CLASS_AUTOMATIC              0x01
#define PE_CLASS_EXTERNAL               0x02
#define PE_CLASS_STATIC                 0x03
#define PE_CLASS_REGISTER               0x04
#define PE_CLASS_EXTERNAL_DEF           0x05
#define PE_CLASS_LABEL                  0x06
#define PE_CLASS_UNDEFINED_LABEL        0x07
#define PE_CLASS_MEMBER_OF_STRUCT       0x08
#define PE_CLASS_ARGUMENT               0x09
#define PE_CLASS_STRUCT_TAG             0x0A
#define PE_CLASS_MEMBER_OF_UNION        0x0B
#define PE_CLASS_UNION_TAG              0x0C
#define PE_CLASS_TYPE_DEFINITION        0x0D
#define PE_CLASS_UNDEFINED_STATIC       0x0E
#define PE_CLASS_ENUM_TAG               0x0F
#define PE_CLASS_MEMBER_OF_ENUM         0x10
#define PE_CLASS_REGISTER_PARAM         0x11
#define PE_CLASS_BIT_FIELD              0x12
#define PE_CLASS_FAR_EXTERNAL           0x44
#define PE_CLASS_BLOCK                  0x64
#define PE_CLASS_FUNCTION               0x65
#define PE_CLASS_END_OF_STRUCT          0x66
#define PE_CLASS_FILE                   0x67
#define PE_CLASS_SECTION                0x68
#define PE_CLASS_WEAK_EXTERNAL          0x69
#define PE_CLASS_CLR_TOKEN              0x6B
#define PE_REL_ABSOLUTE                 0x00
#define PE_REL_HIGH                     0x01
#define PE_REL_LOW                      0x02
#define PE_REL_HIGHLOW                  0x03
#define PE_REL_HIGHADJ                  0x04
#define PE_REL_JMPADDR                  0x05
#define PE_REL_SECTION                  0x06
#define PE_REL_REL                      0x07
#define PE_REL_RISCV_LOW12S             0x08
#define PE_REL_JMPADDR16                0x09
#define PE_REL_DIR64                    0x0A
#define PE_REL_HIGH3ADJ                 0x0B
#ifndef _ASM_FILE
typedef enum pe_machine_type{
	MACHINE_I386      = PE_MACH_I386,
	MACHINE_R3000     = PE_MACH_R3000,
	MACHINE_R4000     = PE_MACH_R4000,
	MACHINE_R10000    = PE_MACH_R10000,
	MACHINE_WCEMIPSV2 = PE_MACH_WCEMIPSV2,
	MACHINE_ALPHA     = PE_MACH_ALPHA,
	MACHINE_SH3       = PE_MACH_SH3,
	MACHINE_SH3DSP    = PE_MACH_SH3DSP,
	MACHINE_SH3E      = PE_MACH_SH3E,
	MACHINE_SH4       = PE_MACH_SH4,
	MACHINE_SH5       = PE_MACH_SH5,
	MACHINE_ARM       = PE_MACH_ARM,
	MACHINE_ARMV7     = PE_MACH_ARMV7,
	MACHINE_ARMNT     = PE_MACH_ARMNT,
	MACHINE_ARM64     = PE_MACH_ARM64,
	MACHINE_THUMB     = PE_MACH_THUMB,
	MACHINE_AM33      = PE_MACH_AM33,
	MACHINE_POWERPC   = PE_MACH_POWERPC,
	MACHINE_POWERPCFP = PE_MACH_POWERPCFP,
	MACHINE_IA64      = PE_MACH_IA64,
	MACHINE_MIPS16    = PE_MACH_MIPS16,
	MACHINE_ALPHA64   = PE_MACH_ALPHA64,
	MACHINE_MIPSFPU   = PE_MACH_MIPSFPU,
	MACHINE_MIPSFPU16 = PE_MACH_MIPSFPU16,
	MACHINE_AXP64     = PE_MACH_AXP64,
	MACHINE_TRICORE   = PE_MACH_TRICORE,
	MACHINE_CEF       = PE_MACH_CEF,
	MACHINE_EBC       = PE_MACH_EBC,
	MACHINE_AMD64     = PE_MACH_AMD64,
	MACHINE_M32R      = PE_MACH_M32R,
	MACHINE_CEE       = PE_MACH_CEE,
}pe_machine_type;

typedef enum pe_flag{
	FLAG_RELOCS_STRIPPED         = PE_FLAG_RELOCS_STRIPPED,
	FLAG_EXECUTABLE_IMAGE        = PE_FLAG_EXECUTABLE_IMAGE,
	FLAG_LINE_NUMS_STRIPPED      = PE_FLAG_LINE_NUMS_STRIPPED,
	FLAG_LOCAL_SYMS_STRIPPED     = PE_FLAG_LOCAL_SYMS_STRIPPED,
	FLAG_AGGRESIVE_WS_TRIM       = PE_FLAG_AGGRESIVE_WS_TRIM,
	FLAG_LARGE_ADDRESS_AWARE     = PE_FLAG_LARGE_ADDRESS_AWARE,
	FLAG_BYTES_REVERSED_LO       = PE_FLAG_BYTES_REVERSED_LO,
	FLAG_32BIT_MACHINE           = PE_FLAG_32BIT_MACHINE,
	FLAG_DEBUG_STRIPPED          = PE_FLAG_DEBUG_STRIPPED,
	FLAG_REMOVABLE_RUN_FROM_SWAP = PE_FLAG_REMOVABLE_RUN_FROM_SWAP,
	FLAG_NET_RUN_FROM_SWAP       = PE_FLAG_NET_RUN_FROM_SWAP,
	FLAG_SYSTEM                  = PE_FLAG_SYSTEM,
	FLAG_DLL                     = PE_FLAG_DLL,
	FLAG_UP_SYSTEM_ONLY          = PE_FLAG_UP_SYSTEM_ONLY,
	FLAG_BYTES_REVERSED_HI       = PE_FLAG_BYTES_REVERSED_HI,
}pe_flag;

typedef enum pe_subsystem{
	SUBSYS_NATIVE     = PE_SUBSYS_NATIVE,
	SUBSYS_WIN_GUI    = PE_SUBSYS_WIN_GUI,
	SUBSYS_WIN_CUI    = PE_SUBSYS_WIN_CUI,
	SUBSYS_OS2_CUI    = PE_SUBSYS_OS2_CUI,
	SUBSYS_POSIX_CUI  = PE_SUBSYS_POSIX_CUI,
	SUBSYS_NATIVE_WIN = PE_SUBSYS_NATIVE_WIN,
	SUBSYS_WINCE_GUI  = PE_SUBSYS_WINCE_GUI,
	SUBSYS_EFI_APP    = PE_SUBSYS_EFI_APP,
	SUBSYS_EFI_BS_DXE = PE_SUBSYS_EFI_BS_DXE,
	SUBSYS_EFI_RT_DXE = PE_SUBSYS_EFI_RT_DXE,
	SUBSYS_EFI_ROM    = PE_SUBSYS_EFI_ROM,
	SUBSYS_XBOX       = PE_SUBSYS_XBOX,
	SUBSYS_WINBOOT    = PE_SUBSYS_WINBOOT,
}pe_subsystem;

typedef enum pe_section_flag{
	SCN_TYPE_NO_PAD            = PE_SCN_TYPE_NO_PAD,
	SCN_CNT_CODE               = PE_SCN_CNT_CODE,
	SCN_HAVE_INIT_DATA         = PE_SCN_HAVE_INIT_DATA,
	SCN_HAVE_UNINIT_DATA       = PE_SCN_HAVE_UNINIT_DATA,
	SCN_LNK_OTHER              = PE_SCN_LNK_OTHER,
	SCN_LNK_INFO               = PE_SCN_LNK_INFO,
	SCN_LNK_REMOVE             = PE_SCN_LNK_REMOVE,
	SCN_LNK_COMDAT             = PE_SCN_LNK_COMDAT,
	SCN_NO_DEFER_SPEC_EXC      = PE_SCN_NO_DEFER_SPEC_EXC,
	SCN_GPREL                  = PE_SCN_GPREL,
	SCN_MEM_PURGEABLE          = PE_SCN_MEM_PURGEABLE,
	SCN_MEM_LOCKED             = PE_SCN_MEM_LOCKED,
	SCN_MEM_PRELOAD            = PE_SCN_MEM_PRELOAD,
	SCN_ALIGN_1BYTES           = PE_SCN_ALIGN_1BYTES,
	SCN_ALIGN_2BYTES           = PE_SCN_ALIGN_2BYTES,
	SCN_ALIGN_4BYTES           = PE_SCN_ALIGN_4BYTES,
	SCN_ALIGN_8BYTES           = PE_SCN_ALIGN_8BYTES,
	SCN_ALIGN_16BYTES          = PE_SCN_ALIGN_16BYTES,
	SCN_ALIGN_32BYTES          = PE_SCN_ALIGN_32BYTES,
	SCN_ALIGN_64BYTES          = PE_SCN_ALIGN_64BYTES,
	SCN_ALIGN_128BYTES         = PE_SCN_ALIGN_128BYTES,
	SCN_ALIGN_256BYTES         = PE_SCN_ALIGN_256BYTES,
	SCN_ALIGN_512BYTES         = PE_SCN_ALIGN_512BYTES,
	SCN_ALIGN_1024BYTES        = PE_SCN_ALIGN_1024BYTES,
	SCN_ALIGN_2048BYTES        = PE_SCN_ALIGN_2048BYTES,
	SCN_ALIGN_4096BYTES        = PE_SCN_ALIGN_4096BYTES,
	SCN_ALIGN_8192BYTES        = PE_SCN_ALIGN_8192BYTES,
	SCN_ALIGN_MASK             = PE_SCN_ALIGN_MASK,
	SCN_LNK_NRELOC_OVFL        = PE_SCN_LNK_NRELOC_OVFL,
	SCN_MEM_DISCARDABLE        = PE_SCN_MEM_DISCARDABLE,
	SCN_MEM_NOT_CACHED         = PE_SCN_MEM_NOT_CACHED,
	SCN_MEM_NOT_PAGED          = PE_SCN_MEM_NOT_PAGED,
	SCN_MEM_SHARED             = PE_SCN_MEM_SHARED,
	SCN_MEM_EXECUTE            = PE_SCN_MEM_EXECUTE,
	SCN_MEM_READ               = PE_SCN_MEM_READ,
	SCN_MEM_WRITE              = PE_SCN_MEM_WRITE,
}pe_section_flag;

typedef enum pe_symbol_storage_class{
	CLASS_NULL             = PE_CLASS_NULL,
	CLASS_AUTOMATIC        = PE_CLASS_AUTOMATIC,
	CLASS_EXTERNAL         = PE_CLASS_EXTERNAL,
	CLASS_STATIC           = PE_CLASS_STATIC,
	CLASS_REGISTER         = PE_CLASS_REGISTER,
	CLASS_EXTERNAL_DEF     = PE_CLASS_EXTERNAL_DEF,
	CLASS_LABEL            = PE_CLASS_LABEL,
	CLASS_UNDEFINED_LABEL  = PE_CLASS_UNDEFINED_LABEL,
	CLASS_MEMBER_OF_STRUCT = PE_CLASS_MEMBER_OF_STRUCT,
	CLASS_ARGUMENT         = PE_CLASS_ARGUMENT,
	CLASS_STRUCT_TAG       = PE_CLASS_STRUCT_TAG,
	CLASS_MEMBER_OF_UNION  = PE_CLASS_MEMBER_OF_UNION,
	CLASS_UNION_TAG        = PE_CLASS_UNION_TAG,
	CLASS_TYPE_DEFINITION  = PE_CLASS_TYPE_DEFINITION,
	CLASS_UNDEFINED_STATIC = PE_CLASS_UNDEFINED_STATIC,
	CLASS_ENUM_TAG         = PE_CLASS_ENUM_TAG,
	CLASS_MEMBER_OF_ENUM   = PE_CLASS_MEMBER_OF_ENUM,
	CLASS_REGISTER_PARAM   = PE_CLASS_REGISTER_PARAM,
	CLASS_BIT_FIELD        = PE_CLASS_BIT_FIELD,
	CLASS_FAR_EXTERNAL     = PE_CLASS_FAR_EXTERNAL,
	CLASS_BLOCK            = PE_CLASS_BLOCK,
	CLASS_FUNCTION         = PE_CLASS_FUNCTION,
	CLASS_END_OF_STRUCT    = PE_CLASS_END_OF_STRUCT,
	CLASS_FILE             = PE_CLASS_FILE,
	CLASS_SECTION          = PE_CLASS_SECTION,
	CLASS_WEAK_EXTERNAL    = PE_CLASS_WEAK_EXTERNAL,
	CLASS_CLR_TOKEN        = PE_CLASS_CLR_TOKEN,
}pe_symbol_storage;

typedef enum pe_relocation_type{
	REL_ABSOLUTE       = PE_REL_ABSOLUTE,
	REL_HIGH           = PE_REL_HIGH,
	REL_LOW            = PE_REL_LOW,
	REL_HIGHLOW        = PE_REL_HIGHLOW,
	REL_HIGHADJ        = PE_REL_HIGHADJ,
	REL_JMPADDR        = PE_REL_JMPADDR,
	REL_SECTION        = PE_REL_SECTION,
	REL_REL            = PE_REL_REL,
	REL_RISCV_LOW12S   = PE_REL_RISCV_LOW12S,
	REL_JMPADDR16      = PE_REL_JMPADDR16,
	REL_DIR64          = PE_REL_DIR64,
	REL_HIGH3ADJ       = PE_REL_HIGH3ADJ,
}pe_relocation_type;

typedef struct pe_file_header{
	union{
		char str[4];
		uint32_t u32;
	}magic;
	pe_machine_type machine:16;
	uint16_t sections_cnt;
	uint32_t timestamp;
	uint32_t symbol_table;
	uint32_t symbols_cnt;
	uint16_t opt_hdr_size;
	uint16_t flags;
}cdecl_attr_packed pe_file_header;
static_assert(sizeof(pe_file_header)==24,"pe_file_header size mismatch");
typedef struct pe_data_dir{
	uint32_t virt_addr;
	uint32_t size;
}cdecl_attr_packed pe_data_dir;
static_assert(sizeof(pe_data_dir)==8,"pe_data_dir size mismatch");
typedef struct pe_opt_header_common{
	uint16_t magic;
	uint8_t linker_major;
	uint8_t linker_minor;
	uint32_t code_size;
	uint32_t init_data_size;
	uint32_t uninit_data_size;
	uint32_t entrypoint;
	uint32_t code_base;
}cdecl_attr_packed pe_opt_header_common;
static_assert(sizeof(pe_opt_header_common)==24,"pe_opt_header_common size mismatch");
typedef struct pe_opt_header_pe32{
	uint32_t data_base;
	uint32_t image_base;
	uint32_t section_align;
	uint32_t file_align;
	uint16_t os_major;
	uint16_t os_minor;
	uint16_t image_major;
	uint16_t image_minor;
	uint16_t subsystem_major;
	uint16_t subsystem_minor;
	uint32_t win32_version;
	uint32_t image_size;
	uint32_t headers_size;
	uint32_t checksum;
	pe_subsystem subsystem:16;
	uint16_t dll_flags;
	uint32_t stack_reserve_size;
	uint32_t stack_commit_size;
	uint32_t heap_reserve_size;
	uint32_t heap_commit_size;
	uint32_t loader_flags;
	uint32_t data_dir_size;
	pe_data_dir data_dir[16];
}cdecl_attr_packed pe_opt_header_pe32;
static_assert(sizeof(pe_opt_header_pe32)==200,"pe_opt_header_pe32 size mismatch");
typedef struct pe_opt_header_pe64{
	uint64_t image_base;
	uint32_t section_align;
	uint32_t file_align;
	uint16_t os_major;
	uint16_t os_minor;
	uint16_t image_major;
	uint16_t image_minor;
	uint16_t subsystem_major;
	uint16_t subsystem_minor;
	uint32_t win32_version;
	uint32_t image_size;
	uint32_t headers_size;
	uint32_t checksum;
	pe_subsystem subsystem:16;
	uint16_t dll_flags;
	uint64_t stack_reserve_size;
	uint64_t stack_commit_size;
	uint64_t heap_reserve_size;
	uint64_t heap_commit_size;
	uint32_t loader_flags;
	uint32_t data_dir_size;
	pe_data_dir data_dir[16];
}cdecl_attr_packed pe_opt_header_pe64;
static_assert(sizeof(pe_opt_header_pe64)==216,"pe_opt_header_pe64 size mismatch");
typedef struct pe_opt_header{
	pe_opt_header_common common;
	union{
		pe_opt_header_pe32 pe32;
		pe_opt_header_pe64 pe64;
	}cdecl_attr_packed;
}cdecl_attr_packed pe_opt_header;
static_assert(sizeof(pe_opt_header)==240,"pe_opt_header size mismatch");
typedef struct pe_section_header{
	char name[8];
	union{
		uint32_t physical_address;
		uint32_t virtual_size;
	}cdecl_attr_packed misc;
	uint32_t virtual_address;
	uint32_t raw_data_size;
	uint32_t raw_data_ptr;
	uint32_t relocations_ptr;
	uint32_t line_numbers_ptr;
	uint16_t relocations_cnt;
	uint16_t line_numbers_cnt;
	uint32_t flags;
}cdecl_attr_packed pe_section_header;
static_assert(sizeof(pe_section_header)==40,"pe_section_header size mismatch");
typedef struct pe_symbol{
	union{
		char short_name[8];
		struct{
			uint32_t short_num;
			uint32_t long_num;
		}cdecl_attr_packed name;
		uint32_t long_name[2];
	}cdecl_attr_packed name;
	uint32_t value;
	uint16_t section;
	uint16_t type;
	uint8_t storage;
	uint8_t aux_symbols;
}cdecl_attr_packed pe_symbol;
static_assert(sizeof(pe_symbol)==18,"pe_symbol size mismatch");
typedef struct pe_relocation_base{
	uint32_t virtual_address;
	uint32_t block_size;
}cdecl_attr_packed pe_relocation_base;
static_assert(sizeof(pe_relocation_base)==8,"pe_relocation_base size mismatch");
typedef struct pe_relocation{
	uint16_t offset:12;
	pe_relocation_type type:4;
}cdecl_attr_packed pe_relocation;
static_assert(sizeof(pe_relocation)==2,"pe_relocation size mismatch");
#endif
#ifdef __cplusplus
}
#endif
#endif
