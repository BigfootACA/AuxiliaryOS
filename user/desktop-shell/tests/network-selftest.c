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
	property=ipcbus_create_property(bus,path,"State",0,state,NULL,NULL);
	ipcbus_value_free(state);
	return property;
}

static int mock_radio(void){
	int bus=ipcbus_create();
	int property;
	if(bus<0||(property=radio(bus,DESKTOP_SHELL_WIFI_ROOT "/idle-test",true))<0||
		ipcbus_chmod(property,0444)<0){
		perror("desktop-shell mock radio");
		return 1;
	}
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
