/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef NETCTL_H
#define NETCTL_H

#include"../shared/network.h"

typedef struct netctl_options{
	bool json;
	bool wait;
	int timeout_ms;
}netctl_options;

extern int netctl_main(int argc,char**argv);
extern int netctl_parse(netctl_options*options,int argc,char *const argv[],
	int*command);
extern int netctl_commands(const netctl_options*options,int argc,char**argv);
extern void netctl_output(const netctl_options*options,const cJSON*value);
extern int netctl_fail(const netctl_options*options,int error,const char*message);
extern int netctl_wait(int bus,const netctl_options*options,const char*path);
extern int netctl_snapshot(int bus,cJSON**out);
extern int netctl_wifi(int bus,const netctl_options*options,int argc,char**argv);
extern int netctl_dhcp_server(int bus,const netctl_options*options,int argc,
	char**argv);
extern int netctl_dns(int bus,const netctl_options*options,int argc,char**argv);
extern int netctl_vpn(int bus,const netctl_options*options,int argc,char**argv);
extern int netctl_modem(int bus,const netctl_options*options,int argc,
	char**argv);
extern int netctl_read_secret(int fd,bool hex,uint8_t*out,size_t capacity,size_t*length);

#endif
