/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PI_FIRMWARE_H
#define EFI_PI_FIRMWARE_H

#include"efi_types.h"

/* Layouts and constants from the PI Firmware Volume/File and Dependency formats. */
#define EFI_FIRMWARE_FILE_SYSTEM2_GUID {0x8c8ce578,0x8a3d,0x4f1c,{0x99,0x35,0x89,0x61,0x85,0xc3,0x2d,0xd3}}
#define EFI_FIRMWARE_FILE_SYSTEM3_GUID {0x5473c07a,0x3dcb,0x4dca,{0xbd,0x6f,0x1e,0x96,0x89,0xe7,0x34,0x9a}}
#define EFI_FV_HEADER_SIGNATURE UINT32_C(0x4856465f)
#define EFI_FV_HEADER_REVISION 2U
#define EFI_FFS_FIXED_CHECKSUM UINT8_C(0xaa)
#define EFI_SECTION_EXTENDED_SIZE UINT32_C(0xffffff)

typedef enum efi_fv_file_type{
	EFI_FV_FILE_ALL,
	EFI_FV_FILE_RAW,
	EFI_FV_FILE_FREEFORM,
	EFI_FV_FILE_SECURITY_CORE,
	EFI_FV_FILE_PEI_CORE,
	EFI_FV_FILE_DXE_CORE,
	EFI_FV_FILE_PEIM,
	EFI_FV_FILE_DRIVER,
	EFI_FV_FILE_COMBINED_PEIM_DRIVER,
	EFI_FV_FILE_APPLICATION,
	EFI_FV_FILE_MM,
	EFI_FV_FILE_VOLUME_IMAGE,
	EFI_FV_FILE_COMBINED_MM_DXE,
	EFI_FV_FILE_MM_CORE,
	EFI_FV_FILE_MM_STANDALONE,
	EFI_FV_FILE_MM_CORE_STANDALONE,
	EFI_FV_FILE_PAD=0xf0,
}efi_fv_file_type;

typedef enum efi_ffs_file_flag{
	EFI_FFS_LARGE_FILE=0x01,
	EFI_FFS_ALIGNMENT_2=0x02,
	EFI_FFS_FIXED=0x04,
	EFI_FFS_ALIGNMENT=0x38,
	EFI_FFS_CHECKSUM=0x40,
}efi_ffs_file_flag;

typedef enum efi_ffs_file_state{
	EFI_FFS_HEADER_CONSTRUCTION=0x01,
	EFI_FFS_HEADER_VALID=0x02,
	EFI_FFS_DATA_VALID=0x04,
	EFI_FFS_MARKED_FOR_UPDATE=0x08,
	EFI_FFS_DELETED=0x10,
	EFI_FFS_HEADER_INVALID=0x20,
}efi_ffs_file_state;

typedef enum efi_fvb_flag{
	EFI_FVB_READ_STATUS=0x00000004,
	EFI_FVB_MEMORY_MAPPED=0x00000400,
	EFI_FVB_ERASE_POLARITY=0x00000800,
	EFI_FVB_ALIGNMENT=0x001f0000,
}efi_fvb_flag;

typedef enum efi_fv_file_flag{
	EFI_FV_FILE_ALIGNMENT=0x1f,
	EFI_FV_FILE_FIXED=0x100,
	EFI_FV_FILE_MEMORY_MAPPED=0x200,
}efi_fv_file_flag;

typedef enum efi_section_type{
	EFI_SECTION_ALL=0x00,
	EFI_SECTION_COMPRESSION=0x01,
	EFI_SECTION_GUID_DEFINED=0x02,
	EFI_SECTION_DISPOSABLE=0x03,
	EFI_SECTION_PE32=0x10,
	EFI_SECTION_PIC=0x11,
	EFI_SECTION_TE=0x12,
	EFI_SECTION_DXE_DEPEX=0x13,
	EFI_SECTION_VERSION=0x14,
	EFI_SECTION_USER_INTERFACE=0x15,
	EFI_SECTION_COMPATIBILITY16=0x16,
	EFI_SECTION_VOLUME_IMAGE=0x17,
	EFI_SECTION_FREEFORM_GUID=0x18,
	EFI_SECTION_RAW=0x19,
	EFI_SECTION_PEI_DEPEX=0x1b,
	EFI_SECTION_MM_DEPEX=0x1c,
}efi_section_type;

typedef enum efi_section_compression{
	EFI_SECTION_NOT_COMPRESSED,
	EFI_SECTION_STANDARD_COMPRESSION,
}efi_section_compression;

typedef enum efi_guid_section_flag{
	EFI_GUID_SECTION_PROCESSING_REQUIRED=0x01,
	EFI_GUID_SECTION_AUTH_STATUS_VALID=0x02,
}efi_guid_section_flag;

typedef enum efi_section_authentication{
	EFI_AUTH_STATUS_PLATFORM_OVERRIDE=0x01,
	EFI_AUTH_STATUS_IMAGE_SIGNED=0x02,
	EFI_AUTH_STATUS_NOT_TESTED=0x04,
	EFI_AUTH_STATUS_TEST_FAILED=0x08,
	EFI_AUTH_STATUS_ALL=0x0f,
	EFI_AUTH_STATUS_LOCAL_MASK=0x000f0000,
}efi_section_authentication;

#define EFI_AUTH_STATUS_LOCAL_SHIFT 16U

typedef enum efi_dependency_opcode{
	EFI_DEP_BEFORE,
	EFI_DEP_AFTER,
	EFI_DEP_PUSH,
	EFI_DEP_AND,
	EFI_DEP_OR,
	EFI_DEP_NOT,
	EFI_DEP_TRUE,
	EFI_DEP_FALSE,
	EFI_DEP_END,
	EFI_DEP_SOR,
}efi_dependency_opcode;

typedef struct efi_fv_block_map{
	uint32_t count;
	uint32_t length;
}cdecl_attr_packed efi_fv_block_map;

typedef struct efi_fv_header{
	uint8_t zero_vector[16];
	efi_guid filesystem;
	uint64_t length;
	uint32_t signature;
	uint32_t attributes;
	uint16_t header_length;
	uint16_t checksum;
	uint16_t extension_offset;
	uint8_t reserved;
	uint8_t revision;
	efi_fv_block_map blocks[];
}cdecl_attr_packed efi_fv_header;

typedef struct efi_fv_extension{
	efi_guid name;
	uint32_t size;
}cdecl_attr_packed efi_fv_extension;

typedef struct efi_fv_extension_entry{
	uint16_t size;
	uint16_t type;
}cdecl_attr_packed efi_fv_extension_entry;

typedef struct efi_ffs_header{
	efi_guid name;
	uint8_t header_checksum;
	uint8_t data_checksum;
	uint8_t type;
	uint8_t attributes;
	uint8_t size[3];
	uint8_t state;
}cdecl_attr_packed efi_ffs_header;

typedef struct efi_ffs_header2{
	efi_ffs_header header;
	uint64_t extended_size;
}cdecl_attr_packed efi_ffs_header2;

typedef struct efi_section_header{
	uint8_t size[3];
	uint8_t type;
}cdecl_attr_packed efi_section_header;

typedef struct efi_section_header2{
	efi_section_header header;
	uint32_t extended_size;
}cdecl_attr_packed efi_section_header2;

static_assert(sizeof(efi_fv_header)==56,"PI FV header ABI");
static_assert(sizeof(efi_fv_extension)==20,"PI FV extension ABI");
static_assert(sizeof(efi_ffs_header)==24,"PI FFS header ABI");
static_assert(sizeof(efi_ffs_header2)==32,"PI FFS3 header ABI");
static_assert(sizeof(efi_section_header)==4,"PI section header ABI");
static_assert(sizeof(efi_section_header2)==8,"PI extended section ABI");

#endif
