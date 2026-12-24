/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmgrd.h"
#include<aux-log.h>
#include<bcdedit.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define BOOTMGRD_BCD_BOOTDEBUG 0x16000010U
#define BOOTMGRD_BCD_KERNEL_DEBUG 0x260000A0U
#define BOOTMGRD_BCD_BOOT_SEQUENCE 0x24000002U
#define BOOTMGRD_BCD_INHERITED_OBJECTS 0x14000006U
#define BOOTMGRD_BCD_DEBUGTYPE 0x15000011U
#define BOOTMGRD_BCD_DEBUGTYPE_1394 1U
#define BOOTMGRD_BCD_DEBUGTYPE_USB 2U
#define BOOTMGRD_BCD_DEBUGTYPE_NET 3U
#define BOOTMGRD_BCD_DEBUGTYPE_LOCAL 4U
#define BOOTMGRD_BCD_DBGSETTINGS "{4636856e-540f-4170-a130-a84776f4c654}"

static int bootmgrd_bcd_boolean(
	bcd_object*object,uint32_t type,bool*present,bool*value
){
	bcd_element*element;
	if(!object||!present||!value)return -EINVAL;
	if(!(element=bcd_object_element_by_type(object,type))){
		if(errno==ENOENT){
			*present=false;
			return 0;
		}
		return -errno;
	}
	if(bcd_element_format(element)!=BCD_FORMAT_BOOLEAN)return -EINVAL;
	*present=true;
	{
		uint64_t number=bcd_element_number(element,UINT64_MAX);
		if(number>1U)return -EINVAL;
		*value=number!=0;
	}
	return 0;
}

/* Whether a debugger switch is on for an object: its own setting, or else what it inherits. */
static int bootmgrd_bcd_debug_enabled(
	bcd_store*store,bcd_object*object,uint32_t type,bcd_guid*seen,size_t depth
){
	bcd_element*inherited;
	char**identifiers;
	bool present=false,enabled=false;
	int result;
	if(!store||!object||!seen||depth>=64U)return -EINVAL;
	for(size_t i=0;i<depth;i++)
		if(bcd_guid_equal(&seen[i],bcd_object_guid(object)))return 0;
	seen[depth]=*bcd_object_guid(object);
	if((result=bootmgrd_bcd_boolean(
		object,type,&present,&enabled
	))<0)return result;
	if(present)return enabled?1:0;
	if(!(inherited=bcd_object_element_by_type(object,BOOTMGRD_BCD_INHERITED_OBJECTS))){
		if(errno==ENOENT)return 0;
		return -errno;
	}
	if(bcd_element_format(inherited)!=BCD_FORMAT_OBJECT_LIST||
		!(identifiers=bcd_element_strings(inherited)))return -EINVAL;
	result=0;
	for(size_t i=0;identifiers[i];i++){
		bcd_object*parent;
		bcd_guid guid;
		if(!bcd_guid_parse(identifiers[i],&guid)||
			!(parent=bcd_store_object(store,identifiers[i]))){
			result=-EINVAL;
			break;
		}
		result=bootmgrd_bcd_debug_enabled(store,parent,type,seen,depth+1U);
		if(result)break;
	}
	for(size_t i=0;identifiers[i];i++)free(identifiers[i]);
	free(identifiers);
	return result;
}

static int bootmgrd_bcd_selected_loader(
	bcd_store*store,bcd_object*manager,bcd_object**loader
){
	bcd_element*sequence;
	char**identifiers;
	if(!store||!manager||!loader)return -EINVAL;
	*loader=NULL;
	sequence=bcd_object_element_by_type(manager,BOOTMGRD_BCD_BOOT_SEQUENCE);
	if(sequence){
		if(bcd_element_format(sequence)!=BCD_FORMAT_OBJECT_LIST||
			!(identifiers=bcd_element_strings(sequence)))return -EINVAL;
		if(identifiers[0]){
			bcd_guid guid;
			if(!bcd_guid_parse(identifiers[0],&guid)||
				!(*loader=bcd_store_object(store,identifiers[0]))){
				for(size_t i=0;identifiers[i];i++)free(identifiers[i]);
				free(identifiers);
				return -EINVAL;
			}
		}
		for(size_t i=0;identifiers[i];i++)free(identifiers[i]);
		free(identifiers);
		if(*loader)return 0;
	}else if(errno!=ENOENT)return -errno;
	*loader=bcd_store_default_object(store);
	return *loader?0:-errno;
}

/*
 * Whether the boot configuration starts a debugger over USB. That needs
 * bootdebug on the boot manager, or bootdebug or debug on the loader it starts
 * (or on a settings object they inherit), and the USB or network transport:
 * the KDNET USB driver reaches the controller through the DBG2 table, which
 * AuxOS's own gadget is already using. The kernel's debugger needs the port
 * yielded as much as the loader's: a handoff stops a controller AuxOS still
 * uses and leaves it no DMA.
 */
static int bootmgrd_bcd_usb_boot_debugger_result(bcd_store*store){
	bcd_object*settings,*manager,*loader;
	bcd_element*transport;
	bcd_guid seen[64];
	uint64_t type;
	int result;
	if(!store)return -EINVAL;
	errno=0;
	settings=bcd_store_object(store,BOOTMGRD_BCD_DBGSETTINGS);
	if(!settings){
		if(errno==ENOENT){errno=0;return 0;}
		return -errno;
	}
	transport=bcd_object_element_by_type(settings,BOOTMGRD_BCD_DEBUGTYPE);
	if(!transport){
		if(errno==ENOENT){errno=0;return 0;}
		return -errno;
	}
	if(bcd_element_format(transport)!=BCD_FORMAT_INTEGER)return -EINVAL;
	type=bcd_element_number(transport,UINT64_MAX);
	if(type>BOOTMGRD_BCD_DEBUGTYPE_LOCAL)return -EINVAL;
	if(type!=BOOTMGRD_BCD_DEBUGTYPE_USB&&type!=BOOTMGRD_BCD_DEBUGTYPE_NET)
		return 0;
	if(!(manager=bcd_store_boot_manager(store)))return -errno;
	result=bootmgrd_bcd_debug_enabled(store,manager,BOOTMGRD_BCD_BOOTDEBUG,seen,0);
	if(result<0)return result;
	if(result)return true;
	result=bootmgrd_bcd_selected_loader(store,manager,&loader);
	if(result<0||!loader)return result<0?result:-EINVAL;
	result=bootmgrd_bcd_debug_enabled(store,loader,BOOTMGRD_BCD_BOOTDEBUG,seen,0);
	if(result)return result;
	return bootmgrd_bcd_debug_enabled(store,loader,BOOTMGRD_BCD_KERNEL_DEBUG,seen,0);
}

bool bootmgrd_bcd_usb_boot_debugger(bcd_store*store){
	int result=bootmgrd_bcd_usb_boot_debugger_result(store);
	errno=result<0?-result:0;
	return result>0;
}

/*
 * The BCD of a Windows boot manager image: the firmware's fallback name or
 * bootmgfw.efi, under the EFI directory of its volume. Windows reads the BCD
 * at \EFI\Microsoft\Boot\BCD of the device it started from.
 */
bool bootmgrd_windows_bcd_path(const char*loader,char*path,size_t size){
	static const char tail[]="/EFI/Microsoft/Boot/BCD";
	static const char*const names[]={"bootmgfw.efi","bootaa64.efi"};
	const char*slash,*backslash,*efi=NULL,*scan;
	size_t length=loader?strlen(loader):0,prefix;
	if(!length)return false;
	slash=strrchr(loader,0x2f);
	backslash=strrchr(loader,0x5c);
	if(backslash&&(!slash||backslash>slash))slash=backslash;
	if(!slash)return false;
	slash++;
	for(size_t i=0;;i++){
		if(i==sizeof(names)/sizeof(*names))return false;
		if(!strcasecmp(slash,names[i]))break;
	}
	for(scan=loader;*scan;scan++)
		if((scan[1]&&scan[2]&&scan[3])&&
			(*scan==0x2f||*scan==0x5c)&&
			!strncasecmp(scan+1,"efi",3)&&
			scan[4]&&
			(scan[4]==0x2f||scan[4]==0x5c))efi=scan;
	if(!efi)return false;
	prefix=(size_t)(efi-loader);
	if(prefix+sizeof(tail)>size)return false;
	memcpy(path,loader,prefix);
	memcpy(path+prefix,tail,sizeof(tail));
	return true;
}

bool bootmgrd_windows_debug_yield(const char*loader){
	char path[AUX_EFI_PATH_MAX];
	bcd_store*store;
	bool wanted;
	int error;
	if(!bootmgrd_windows_bcd_path(loader,path,sizeof(path)))return false;
	if(!(store=bcd_store_open(path,false))){
		error=errno;
		aux_log(AUX_LOG_ERR,"bootmgrd","cannot read BCD %s: %s",path,strerror(error));
		return false;
	}
	error=bootmgrd_bcd_usb_boot_debugger_result(store);
	wanted=error>0;
	bcd_store_close(store);
	if(error<0){
		error=-error;
		aux_log(AUX_LOG_ERR,"bootmgrd","cannot parse BCD %s: %s",path,strerror(error));
		return false;
	}
	if(wanted)aux_log(AUX_LOG_INFO,"bootmgrd","%s starts a USB debugger: AuxOS gives up its USB port, adb disconnects",path);
	return wanted;
}
