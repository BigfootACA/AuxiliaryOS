#ifndef _KERNEL_INITDATA_H
#define _KERNEL_INITDATA_H

#include<defines.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/core/sections.h>

#ifdef __cplusplus
extern "C"{
#endif
typedef enum initdata_type initdata_type;
typedef struct initdata_item initdata_item;
typedef void(*constructor)(void);
#if defined(UINTN_MAX)
enum initdata_type{
	INITDATA_FUNC_CONSTRUCTOR  = 0x10000001,
	INITDATA_DRIVER            = 0x10000002,
	INITDATA_CMDLINE           = 0x10000003,
	INITDATA_EARLY_CMDLINE     = 0x10000004,
	INITDATA_CPU_FEATURE       = 0x10000005,
	INITDATA_CPU_FEATURE_CHECK = 0x10000006,
	INITDATA_CPU_OPS           = 0x10000007,
	INITDATA_COLOR_CONVERTOR   = 0x10000008,
	INITDATA_FONT_DESC         = 0x10000009,
	INITDATA_FILESYSTEM        = 0x1000000A,
	INITDATA_EXEC_HANDLER      = 0x1000000B,
	INITDATA_SYSCALL           = 0x1000000C,
	INITDATA_TASK_INIT         = 0x1000000D,
	INITDATA_SELFTEST          = 0x1000000E,
	INITDATA_USB_FUNCTION      = 0x1000000F,
	INITDATA_EFI_PROVIDER      = 0x10000010,
	INITDATA_FS_MOUNT_OBSERVER = 0x10000011,
	INITDATA_BLOCK_OBSERVER    = 0x10000012,
	INITDATA_TTY_OBSERVER      = 0x10000013,
	INITDATA_MM_MAP_RESERVER   = 0x10000014,
	INITDATA_INPUT_OBSERVER    = 0x10000015,
	INITDATA_DISPLAY_OBSERVER  = 0x10000016,
	INITDATA_EFI_PROTOCOL_OBSERVER=0x10000017,
	INITDATA_ACPI_DESCRIPTION   = 0x10000018,
	INITDATA_MM_INVENTORY_LOCK  = 0x10000019,
	INITDATA_VIRT_ENGINE        = 0x1000001A,
	INITDATA_HWRNG_OBSERVER     = 0x1000001B,
	INITDATA_DEFERRED_RETRY     = 0x1000001C,
	INITDATA_SMBIOS_SOURCE      = 0x1000001D,
	INITDATA_FIRMWARE_DISPLAY   = 0x1000001E,
	INITDATA_I2C_DRIVER         = 0x1000001F,
	INITDATA_SPI_DRIVER         = 0x10000020,
	INITDATA_PROBE_INIT         = 0x10000021,
	INITDATA_IPCBUS_NAMESPACE   = 0x10000022,
	INITDATA_MODULE_EXPORT      = 0x10000023,
	INITDATA_BOOT_SERIAL_SOURCE = 0x10000024,
	INITDATA_COMPRESSOR         = 0x10000025,
	INITDATA_PARTITION_PARSER   = 0x10000026,
	INITDATA_QCOM_DWC3_POWER_EVENTS = 0x10000027,
	INITDATA_EFI_DXE_SERVICE    = 0x10000028,
	INITDATA_IMAGE_BACKEND      = 0x10000029,
	INITDATA_CPIO_VARIANT       = 0x1000002A,
	INITDATA_UEFI_GUID_NAMESPACE= 0x1000002B,
	INITDATA_PHY_DRIVER         = 0x1000002C,
	INITDATA_TSADC_VARIANT      = 0x1000002D,
	INITDATA_HDMI_VARIANT       = 0x1000002E,
	INITDATA_HDMI_PHY_DATA      = 0x1000002F,
	INITDATA_PHY_TUNING         = 0x10000030,
	INITDATA_VIRT_PLATFORM     = 0x10000031,
	INITDATA_VIRT_DEVICE       = 0x10000032,
	INITDATA_THERMAL_UNAVAILABLE= 0x10000033,
	INITDATA_SYSCALL_INTERNAL   = 0x10000034,
	INITDATA_NAMESPACE          = 0x10000035,
	INITDATA_CGROUP_CONTROLLER  = 0x10000036,
	INITDATA_CGROUP_FILE        = 0x10000037,
	INITDATA_PROC_ENTRY         = 0x10000038,
	INITDATA_NETNS_COMPONENT    = 0x10000039,
	INITDATA_ACPI_TABLE         = 0x1000003a,
	INITDATA_ACPI_SUBTABLE      = 0x1000003b,
	INITDATA_NUMA_SOURCE        = 0x1000003c,
	INITDATA_MEMPOLICY_MODE     = 0x1000003d,
	INITDATA_TYPE_MAX          = UINTN_MAX,
};
#define HAVE_initdata_type
#endif
#if defined(HAVE_initdata_type)
struct initdata_item{
	initdata_type type:BIT_LEN;
	void*value;
};
#define HAVE_initdata_item
#endif
#if defined(_KERNEL_SECTIONS_H)&&defined(HAVE_size_t)&&defined(HAVE_initdata_item)&&defined(NULL)
extern size_t initdata_get_count(void);
extern initdata_item*initdata_get_item(size_t index);
#define FOREACH_INITDATA(_type,_loop)for(\
	struct{\
		size_t i;\
		initdata_item*data;\
	}(_loop)={0,NULL};\
	((_loop).data=initdata_get_item((_loop).i));(_loop).i++\
)if((_loop).data->type==(_type))
#if defined(cdecl_attr)&&defined(HAVE_initdata_item)
#define INITDATA(_name,_type,_value) const cdecl_attr(section(".init.data"),used) \
	initdata_item _initdata_##_name={.type=_type,.value=(void*)(_value)}
#define KERNEL_CONSTRUCTOR(_func) INITDATA(_func,INITDATA_FUNC_CONSTRUCTOR,_func)
#define REGISTER_TASK_INIT(_func) INITDATA(_func,INITDATA_TASK_INIT,_func)
#define REGISTER_PROBE_INIT(_func) INITDATA(_func,INITDATA_PROBE_INIT,_func)
#endif
#endif
#ifdef __cplusplus
}
#endif
#endif
