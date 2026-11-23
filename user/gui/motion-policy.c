/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<gui/motion.h>
#include<ipcbus-value.h>
#include<string.h>

enum gui_motion_mode gui_motion_policy(const ipcbus_value*config){
	const ipcbus_value*p=ipcbus_value_get(config,"presentation");
	const ipcbus_value*a=ipcbus_value_get(config,"appearance");
	size_t len=0;
	const char*type=ipcbus_value_as_string(ipcbus_value_get(config,"desktopType"),&len);
	bool pending,enabled,allowed,reduced,locked;
	if((type&&len==5&&memcmp(type,"E-ink",5)==0)||
	   !ipcbus_value_as_bool(ipcbus_value_get(config,"pending"),&pending)||pending||
	   !ipcbus_value_as_bool(ipcbus_value_get(config,"locked"),&locked)||locked||
	   !ipcbus_value_as_bool(ipcbus_value_get(p,"enabled"),&enabled)||!enabled||
	   !ipcbus_value_as_bool(ipcbus_value_get(p,"animationAllowed"),&allowed)||!allowed||
	   !ipcbus_value_as_bool(ipcbus_value_get(a,"reducedMotion"),&reduced))return GUI_MOTION_OFF;
	return reduced?GUI_MOTION_REDUCED:GUI_MOTION_FULL;
}
