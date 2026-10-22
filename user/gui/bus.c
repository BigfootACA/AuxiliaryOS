/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/bus.h>
#include<ipcbus.h>
#include<unistd.h>

static int gui_bus_handle=-1;
static pid_t gui_bus_owner;

int gui_bus_current(void){
	/* A fork keeps the descriptor but not the bus: to the child it is not one. */
	return gui_bus_handle>=0&&gui_bus_owner==getpid()?gui_bus_handle:-1;
}

int gui_bus(void){
	int bus=gui_bus_current();
	if(bus>=0)return bus;
	if((bus=ipcbus_create())<0)return -1;
	gui_bus_handle=bus,gui_bus_owner=getpid();
	return bus;
}

int gui_bus_dispatch(void){
	int bus=gui_bus_current();
	return bus<0?0:ipcbus_poll(bus,0);
}

int gui_bus_wait_limit(int timeout_ms){
	int bus=gui_bus_current(),due;
	if(bus<0||(due=ipcbus_timeout(bus))<0)return timeout_ms;
	return timeout_ms<0||due<timeout_ms?due:timeout_ms;
}
