/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"tty-private.h"
#include<kernel/tty/serial.h>
#include<errno.h>

int tty_endpoint_get_configuration(tty_endpoint*endpoint,serial_configuration*configuration){
	device*backend;
	int r;
	if(!endpoint||!configuration)return EINVAL;
	if((r=tty_backend_enter(endpoint->port,&backend)))return r;
	r=serial_call_get_configuration(backend,configuration);
	tty_backend_exit(endpoint->port);
	return r;
}

int tty_endpoint_set_configuration(tty_endpoint*endpoint,const serial_configuration*requested,serial_configuration*actual){
	device*backend;
	int r;
	if(!endpoint||!requested||!actual)return EINVAL;
	if((r=tty_backend_enter(endpoint->port,&backend)))return r;
	r=serial_call_set_configuration(backend,requested,actual);
	tty_backend_exit(endpoint->port);
	if(!r)tty_inventory_port_changed(endpoint->port);
	return r;
}

int tty_endpoint_get_control(tty_endpoint*endpoint,uint32_t*control){
	device*backend;
	int r;
	if(!endpoint||!control)return EINVAL;
	if((r=tty_backend_enter(endpoint->port,&backend)))return r;
	r=serial_call_get_control(backend,control);
	tty_backend_exit(endpoint->port);
	return r;
}

int tty_endpoint_set_control(tty_endpoint*endpoint,uint32_t control){
	device*backend;
	int r;
	if(!endpoint)return EINVAL;
	if((r=tty_backend_enter(endpoint->port,&backend)))return r;
	r=serial_call_set_control(backend,control);
	tty_backend_exit(endpoint->port);
	if(!r)tty_inventory_port_changed(endpoint->port);
	return r;
}
