/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "../network.h"
#include <ipcbus.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define ROOT "/test/desktop-shell-network"

static unsigned failures;

static void check(bool condition,const char *message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

/* One radio's State as the network service publishes it. */
static int radio(int bus,const char *path,bool authorized){
	ipcbus_value *state=ipcbus_value_map();
	int property;
	ipcbus_value_set(state,"authorized",ipcbus_value_bool(authorized));
	ipcbus_value_set(state,"blocked_soft",ipcbus_value_bool(false));
	ipcbus_value_set(state,"blocked_hard",ipcbus_value_bool(false));
	property=ipcbus_create_property(bus,path,"State",0,state,NULL,NULL);
	ipcbus_value_free(state);
	return property;
}

static int mock_radio(void){
	int bus=ipcbus_create();
	ipcbus_value *items=ipcbus_value_array(),*entry=ipcbus_value_map();
	ipcbus_value *wifi=ipcbus_value_map(),*link=ipcbus_value_map();
	int items_property,radio_property,link_property;
	if(bus<0||!items||!entry||!wifi||!link||
		ipcbus_value_set(entry,"id",ipcbus_value_string("idle-test"))<0||
		ipcbus_value_set(entry,"link",ipcbus_value_string("idle-link"))<0||
		ipcbus_value_append(items,entry)<0||
		ipcbus_value_set(wifi,"Items",items)<0||
		(items_property=ipcbus_create_property(bus,DESKTOP_SHELL_WIFI_ROOT,
			"Items",IPCBUS_PROP_READONLY,wifi,NULL,NULL))<0||
		(radio_property=radio(bus,DESKTOP_SHELL_WIFI_ROOT "/idle-test",true))<0||
		ipcbus_value_set(link,"admin_up",ipcbus_value_bool(true))<0||
		(link_property=ipcbus_create_property(bus,"/system/network/Links/idle-link",
			"State",IPCBUS_PROP_READONLY,link,NULL,NULL))<0||
		ipcbus_chmod(items_property,0444)<0||
		ipcbus_chmod(radio_property,0444)<0||
		ipcbus_chmod(link_property,0444)<0){
		perror("desktop-shell mock radio");
		return 1;
	}
	ipcbus_value_free(wifi);
	ipcbus_value_free(link);
	puts("desktop-shell mock radio: ready");
	fflush(stdout);
	return ipcbus_poll(bus,-1)<0;
}

int main(int argc,char **argv){
	if(argc==2&&!strcmp(argv[1],"mock-radio"))return mock_radio();
	desktop_shell_network network;
	int bus=ipcbus_create(),idle=-1,joined=-1;
	check(bus>=0,"open a bus");
	if(bus<0)return 1;
	check(desktop_shell_network_read(bus,ROOT,&network)==0&&
		!network.wifi_present&&!network.wifi_connected,
		"no radio reads as no wifi");
	idle=radio(bus,ROOT "/wphy0",false);
	check(idle>=0&&desktop_shell_network_read(bus,ROOT,&network)==0&&
		network.wifi_present&&!network.wifi_connected,
		"an idle radio shows wifi without a link");
	joined=radio(bus,ROOT "/wphy1",true);
	check(joined>=0&&desktop_shell_network_read(bus,ROOT,&network)==0&&
		network.wifi_present&&network.wifi_connected,
		"an authorized radio shows the wifi link");
	if(joined>=0)(void)close(joined);
	if(idle>=0)(void)close(idle);
	check(desktop_shell_network_read(-1,ROOT,&network)<0,"a closed bus fails");
	ipcbus_destroy(bus);
	if(failures){
		printf("desktop-shell network selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("desktop-shell network selftest: all checks passed\n");
	return 0;
}
