// SPDX-License-Identifier: LGPL-3.0-or-later
/* LEDs on ipcbus. */

#include<defines.h>
#include<kernel/interaction/led.h>

void led_ipcbus_register(led_device*led){
	(void)led;
}

void led_ipcbus_unregister(led_device*led){
	(void)led;
}

void led_ipcbus_changed(led_device*led,const led_snapshot*snapshot){
	(void)led;(void)snapshot;
}
