#include "../bootmenu/boot-item.h"
#include "../boot-linux/boot-linux.h"
#include <errno.h>

int bootmgrd_item_linux_config(const boot_item*item,linux_boot_config*config){
	const boot_config_linux_data*data;
	linux_boot_config parsed;
	const char*initrd;
	if(!item||!config||item->mode!=BOOT_ITEM_LINUX||boot_item_validate(item)<0)
		return -(errno=EINVAL);
	data=&item->extra.linux_data;
	if(data->abootimg[0]||!data->kernel[0]||data->dtb[0]||
	   (!data->skip_dtbo&&data->dtbo_count)||data->framebuffer.size||data->memory.size||
	   data->use_efi||data->skip_dtb||data->skip_efi_memory_map||
	   data->skip_kernel_fdt_memory||data->skip_kernel_fdt_cmdline||
	   data->match_kernel_fdt_model||data->ignore_dtbo_error||data->update_framebuffer||
	   data->load_custom_addresses||(!data->skip_initrd&&data->initrd_count>1))
		return -(errno=EOPNOTSUPP);
	linux_boot_config_init(&parsed);
	parsed.use_initrd=!data->skip_initrd&&data->initrd_count;
	initrd=parsed.use_initrd?data->initrd[0]:"";
	if(linux_boot_set_paths(&parsed,data->kernel,initrd,NULL,0)<0||
	   linux_boot_set_commandline(&parsed,data->cmdline,NULL,0)<0||
	   linux_boot_validate(&parsed,NULL,0)<0)return -errno;
	*config=parsed;
	return 0;
}
