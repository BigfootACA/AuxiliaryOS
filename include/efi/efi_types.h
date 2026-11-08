//
// Created by bigfoot on 2023/4/1.
//

#ifndef EFI_WRAPPER_EFI_TYPES_H
#define EFI_WRAPPER_EFI_TYPES_H
#include<assert.h>
#include<stdarg.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<wchar.h>
#include"defines.h"
#if defined(__x86_64__)||defined(__amd64__)
#define efiapi cdecl_attr_msabi
typedef __builtin_ms_va_list VA_LIST;
#define VA_START(va,param)      __builtin_ms_va_start(va,param)
#define VA_ARG(va,type)         ((sizeof(type)<sizeof(uintn_t))?(type)(__builtin_va_arg(va,uintn_t)):(type)(__builtin_va_arg(va,type)))
#define VA_END(va)              __builtin_ms_va_end(va)
#define VA_COPY(dest,start)     __builtin_ms_va_copy(dest, start)
#else
#define efiapi
typedef va_list VA_LIST;
#define VA_START(va,param)      va_start(va,param)
#define VA_ARG(va,type)         va_arg(va,type)
#define VA_END(va)              va_end(va)
#define VA_COPY(dest,start)     va_copy(dest,start)
#endif
#define SIGNATURE_16(A,B)((A)|(B<<8))
#define SIGNATURE_32(A,B,C,D)(SIGNATURE_16(A,B)|(SIGNATURE_16(C,D)<<16))
#define SIGNATURE_64(A,B,C,D,E,F,G,H)(SIGNATURE_32(A,B,C,D)|((uint64_t)(SIGNATURE_32(E,F,G,H))<<32))
#define EFI_HANDLE_SIGN SIGNATURE_64('E','F','I','_','H','A','N','D')
#define EFI_EVENT_SIGN SIGNATURE_64('E','F','I','E','V','E','N','T')
#define EVT_TIMER                               0x80000000
#define EVT_RUNTIME                             0x40000000
#define EVT_NOTIFY_WAIT                         0x00000100
#define EVT_NOTIFY_SIGNAL                       0x00000200
#define EVT_SIGNAL_EXIT_BOOT_SERVICES           0x00000201
#define EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE       0x60000202
#define TPL_APPLICATION         0x04
#define TPL_CALLBACK            0x08
#define TPL_NOTIFY              0x10
#define TPL_HIGH_LEVEL          0x1F
#define EFI_MEMORY_UC               0x0000000000000001ULL
#define EFI_MEMORY_WC               0x0000000000000002ULL
#define EFI_MEMORY_WT               0x0000000000000004ULL
#define EFI_MEMORY_WB               0x0000000000000008ULL
#define EFI_MEMORY_UCE              0x0000000000000010ULL
#define EFI_MEMORY_WP               0x0000000000001000ULL
#define EFI_MEMORY_RP               0x0000000000002000ULL
#define EFI_MEMORY_XP               0x0000000000004000ULL
#define EFI_MEMORY_RO               0x0000000000020000ULL
#define EFI_MEMORY_NV               0x0000000000008000ULL
#define EFI_MEMORY_MORE_RELIABLE    0x0000000000010000ULL
#define EFI_MEMORY_SP               0x0000000000040000ULL
#define EFI_MEMORY_CPU_CRYPTO       0x0000000000080000ULL
#define EFI_MEMORY_RUNTIME          0x8000000000000000ULL
#define EFI_CACHE_ATTRIBUTE_MASK (EFI_MEMORY_UC | EFI_MEMORY_WC | EFI_MEMORY_WT | EFI_MEMORY_WB | EFI_MEMORY_UCE | EFI_MEMORY_WP)
#define EFI_MEMORY_ACCESS_MASK (EFI_MEMORY_RP | EFI_MEMORY_XP | EFI_MEMORY_RO)
#define EFI_MEMORY_ATTRIBUTE_MASK (EFI_MEMORY_ACCESS_MASK | EFI_MEMORY_SP | EFI_MEMORY_CPU_CRYPTO)
#define EFI_VARIABLE_NON_VOLATILE                            0x00000001
#define EFI_VARIABLE_BOOTSERVICE_ACCESS                      0x00000002
#define EFI_VARIABLE_RUNTIME_ACCESS                          0x00000004
#define EFI_VARIABLE_HARDWARE_ERROR_RECORD                   0x00000008
#define EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS   0x00000020
#define EFI_VARIABLE_APPEND_WRITE                            0x00000040
#define EFI_VARIABLE_AUTHENTICATED_WRITE_ACCESS              0x00000010
#define EFI_VARIABLE_ATTRIBUTE_NV_BS (EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS)
#define EFI_VARIABLE_ATTRIBUTE_BS_RT (EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS)
#define EFI_VARIABLE_ATTRIBUTE_BS_RT_AT (EFI_VARIABLE_ATTRIBUTE_BS_RT | EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS)
#define EFI_VARIABLE_ATTRIBUTE_NV_BS_RT (EFI_VARIABLE_ATTRIBUTE_BS_RT | EFI_VARIABLE_NON_VOLATILE)
#define EFI_VARIABLE_ATTRIBUTE_NV_BS_RT_HR (EFI_VARIABLE_ATTRIBUTE_NV_BS_RT | EFI_VARIABLE_HARDWARE_ERROR_RECORD)
#define EFI_VARIABLE_ATTRIBUTE_NV_BS_RT_AT (EFI_VARIABLE_ATTRIBUTE_NV_BS_RT | EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS)
#define EFI_VARIABLE_ATTRIBUTE_AT EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS
#define EFI_VARIABLE_ATTRIBUTE_NV_BS_RT_HR_AT (EFI_VARIABLE_ATTRIBUTE_NV_BS_RT_HR | EFI_VARIABLE_ATTRIBUTE_AT)
#define EFI_VARIABLE_ATTRIBUTE_AT_AW (EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS | EFI_VARIABLE_AUTHENTICATED_WRITE_ACCESS)
#define EFI_VARIABLE_ATTRIBUTE_NV_BS_RT_AW (EFI_VARIABLE_ATTRIBUTE_NV_BS_RT | EFI_VARIABLE_AUTHENTICATED_WRITE_ACCESS)
#define EFI_VARIABLE_ATTRIBUTE_NV_BS_RT_HR_AT_AW (EFI_VARIABLE_ATTRIBUTE_NV_BS_RT_HR | EFI_VARIABLE_ATTRIBUTE_AT_AW)
#define EFI_VARIABLE_ATTRIBUTES_MASK (\
	EFI_VARIABLE_NON_VOLATILE|\
	EFI_VARIABLE_BOOTSERVICE_ACCESS|\
	EFI_VARIABLE_RUNTIME_ACCESS|\
	EFI_VARIABLE_HARDWARE_ERROR_RECORD|\
	EFI_VARIABLE_AUTHENTICATED_WRITE_ACCESS|\
	EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS|\
	EFI_VARIABLE_APPEND_WRITE\
)
#define EFI_UNSPECIFIED_TIMEZONE 0x07FF
#define EFI_TIME_ADJUST_DAYLIGHT 0x01
#define EFI_TIME_IN_DAYLIGHT 0x02
typedef char char8;
typedef wchar_t char16;
typedef uint16_t uchar16;
typedef uintn_t efi_tpl;
typedef uint64_t efi_lba;
typedef struct efi_event*efi_event;
typedef struct efi_handle*efi_handle;
#define EFI_ABI_ASSERT(type, size32, size64) \
	_Static_assert(sizeof(type) == (__SIZEOF_POINTER__ == 8 ? size64 : size32), \
		"EFI protocol ABI")
static_assert(sizeof(char8)==1,"char8 not 8-bits");
static_assert(sizeof(char16)==2,"char16 not 16-bits");
typedef struct guid{
	uint32_t data1;
	uint16_t data2;
	uint16_t data3;
	uint8_t  data4[8];
}guid;
static_assert(sizeof(guid)==16,"efi guid size mismatch");
#define HAVE_guid
typedef struct efi_time{
	uint16_t year;
	uint8_t  month;
	uint8_t  day;
	uint8_t  hour;
	uint8_t  minute;
	uint8_t  second;
	uint8_t  pad1;
	uint32_t nanosecond;
	int16_t  timezone;
	uint8_t  daylight;
	uint8_t  pad2;
}efi_time;
static_assert(sizeof(efi_time)==16,"efi time size mismatch");
#define HAVE_efi_time
typedef struct efi_table_header{
	uint64_t sign;
	union{
		struct{
			uint16_t rev_major;
			uint16_t rev_minor;
		};
		uint32_t revision;
	};
	uint32_t header_size;
	uint32_t crc32;
	uint32_t reserved;
}efi_table_header;
static_assert(sizeof(efi_table_header)==24,"efi table header size mismatch");
#define HAVE_efi_table_header
typedef enum efi_memory_type{
	efi_reserved_memory_type,
	efi_loader_code,
	efi_loader_data,
	efi_bs_code,
	efi_bs_data,
	efi_rs_code,
	efi_rs_data,
	efi_conventional_memory,
	efi_unusable_memory,
	efi_acpi_reclaim_memory,
	efi_acpi_memory_nvs,
	efi_mmio,
	efi_mmio_port_space,
	efi_pal_code,
	efi_persistent_memory,
	efi_max_memory_type,
	efi_memory_type_max = UINT32_MAX,
}efi_memory_type;
#define HAVE_efi_memory_type
typedef enum efi_allocate_type{
	allocate_any_pages,
	allocate_max_address,
	allocate_address,
	allocate_max
}efi_allocate_type;
#define HAVE_efi_allocate_type
typedef union efi_address{
	uintn_t   uintn;
	uintptr_t uintptr;
	intptr_t  intptr;
	void      *ptr;
}efi_address;
static_assert(sizeof(efi_address)==WORD_SIZE,"efi address size mismatch");
#define HAVE_efi_address
typedef struct efi_memory_descriptor{
	efi_memory_type type:32;
	efi_address     physical_start;
	efi_address     virtual_start;
	uint64_t        pages;
	uint64_t        attribute;
}efi_memory_descriptor;
#if WORD_SIZE == 8
static_assert(sizeof(efi_memory_descriptor)==40,"efi memory descriptor size mismatch");
#elif WORD_SIZE == 4
static_assert(sizeof(efi_memory_descriptor)==32,"efi memory descriptor size mismatch");
#else
#error unknown word size
#endif
#define HAVE_efi_memory_descriptor
typedef struct efi_mac_address{
	uint8_t Addr[32];
}efi_mac_address;
#define HAVE_efi_mac_address
typedef struct efi_ipv4_address{
	uint8_t Addr[4];
}efi_ipv4_address;
#define HAVE_efi_ipv4_address
typedef struct efi_ipv6_address{
	uint8_t Addr[16];
}efi_ipv6_address;
#define HAVE_efi_ipv6_address
typedef union efi_ip_address{
	uint32_t          Addr[4];
	efi_ipv4_address  v4;
	efi_ipv6_address  v6;
}efi_ip_address;
#define HAVE_efi_ip_address
typedef guid efi_guid;
#define HAVE_efi_guid
typedef struct efi_guid_name{
	const char*name;
	const efi_guid*guid;
}efi_guid_name;
#define HAVE_efi_guid_name
typedef struct efi_variable_item{
	efi_guid guid;
	char16*name;
	uint64_t attrs;
	void*data;
	size_t len;
}efi_variable_item;
#define HAVE_efi_variable_item
extern const efi_guid_name efi_guid_table[];
#endif //EFI_WRAPPER_EFI_TYPES_H
