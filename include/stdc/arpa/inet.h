/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _ARPA_INET_H
#define _ARPA_INET_H
#include<netinet/in.h>

#ifdef USER
extern int inet_pton(int family,const char*text,void*address);
extern const char*inet_ntop(
	int family,const void*address,char*text,socklen_t length
);
extern int inet_aton(const char*text,struct in_addr*address);
extern in_addr_t inet_addr(const char*text);
extern char*inet_ntoa(struct in_addr address);
#endif
#endif
