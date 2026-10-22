/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/bus.h>
#include<ipcbus.h>
#include<pthread.h>
#include<stdbool.h>

static int gui_bus_handle=-1;
static bool gui_bus_watching_fork;

/* A fork keeps the descriptor but not the bus: to the child it is not one, and it makes its own. */
static void gui_bus_forked(void){
	gui_bus_handle=-1;
}

int gui_bus_current(void){
	return gui_bus_handle;
}

int gui_bus(void){
	int bus=gui_bus_current();
	if(bus>=0)return bus;
	if(!gui_bus_watching_fork&&pthread_atfork(NULL,NULL,gui_bus_forked)==0)gui_bus_watching_fork=true;
	if((bus=ipcbus_create())<0)return -1;
	gui_bus_handle=bus;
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
