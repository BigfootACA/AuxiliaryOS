/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef NETTOOLS_H
#define NETTOOLS_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdarg.h>
#include<limits.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdarg.h>
#include<stdlib.h>
#include<string.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<getopt.h>
#include<unistd.h>
#include<sys/ioctl.h>
#include<sys/socket.h>
#include<net/if.h>
#include<net/if_arp.h>
#include<net/route.h>
#include<netinet/in.h>
#include<arpa/inet.h>
#include<initdata.h>
#include<netinet/ip.h>
#include<netinet/ip_icmp.h>
#include<arpa/inet.h>

#define NET_ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))

extern const char *net_program;
const char *net_basename(const char *path);
void net_error(const char *fmt,...);
void net_perror(const char *path);
int net_open_admin(void);
int net_parse_ipv4(const char *text,uint32_t *address);
int net_parse_prefix(const char *text,uint32_t *mask,unsigned *prefix);
const char *net_ipv4(uint32_t address,char *text,size_t length);
void net_mac(const uint8_t *address,size_t length,char *text,size_t size);
int net_read_file(const char *path,char *buffer,size_t capacity,size_t *length);
int net_get_names(struct if_nameindex **names);
void net_free_names(struct if_nameindex *names);
int net_get_flags(int fd,const char *name,short *flags);
int net_set_flags(int fd,const char *name,short flags);
int net_get_addr(int fd,unsigned long action,const char *name,uint32_t *address);
int net_set_addr(int fd,unsigned long action,const char *name,uint32_t address);
int net_get_ifreq(int fd,unsigned long action,const char *name,struct ifreq *request);
int net_parse_mac(const char *text,uint8_t *address);
int net_parse_u32(const char *text,uint32_t *value,int base);
void net_reset_getopt(void);

typedef int(*net_command)(int,char**);
typedef struct net_applet{
	const char *name;
	net_command fn;
}net_applet;

#define NETTOOLS_APPLET_NAMED(_id,_name,_fn) \
	const net_applet _net_applet_##_id={\
		.name=(_name),.fn=(_fn)\
	};USER_INITDATA(net_applet_##_id,USER_INITDATA_NET_APPLET,&_net_applet_##_id)

#define NETTOOLS_APPLET(_name,_fn) NETTOOLS_APPLET_NAMED(_name,#_name,_fn)

int ip_main(int argc,char **argv);
int ifconfig_main(int argc,char **argv);
int ping_main(int argc,char **argv);
int route_main(int argc,char **argv);
int arp_main(int argc,char **argv);
int arping_main(int argc,char **argv);
int ftpget_main(int argc,char **argv);
int ftpput_main(int argc,char **argv);
int netstat_main(int argc,char **argv);
int nc_main(int argc,char **argv);
int nslookup_main(int argc,char **argv);
int ntpd_main(int argc,char **argv);
int pscan_main(int argc,char **argv);
int telnet_main(int argc,char **argv);
int telnetd_main(int argc,char **argv);
int tftp_main(int argc,char **argv);
int wget_main(int argc,char **argv);
int whois_main(int argc,char **argv);
int iw_main(int argc,char **argv);
int sshd_main(int argc,char **argv);
int bluetoothd_main(int argc,char **argv);
int iperf3_main(int argc,char **argv);
int rfkill_main(int argc,char **argv);
int bluetoothctl_main(int argc,char **argv);
int netd_main(int argc,char **argv);
int dhcpd_main(int argc,char **argv);
int dnsd_main(int argc,char **argv);
int modemd_main(int argc,char **argv);
int netctl_main(int argc,char **argv);
int wifi_test_main(int argc,char **argv);
int tcp_mass_stress_main(int argc,char **argv);
int httpd_main(int argc,char **argv);
int httpd_script_worker_main(int fd);

#endif
