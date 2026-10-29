/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef NETTOOLS_HTTPD_SCRIPT_PRIVATE_H
#define NETTOOLS_HTTPD_SCRIPT_PRIVATE_H

#include"httpd.h"
#include"../script/script.h"

typedef struct httpd_script_context{
	ipcbus_value*request;
	ipcbus_value*response;
	const httpd_route*route;
	uint64_t deadline;
}httpd_script_context;

bool httpd_script_text(const ipcbus_value*value,const char**text,size_t*length);
bool httpd_script_permission(const httpd_route*route,const char*path);

#endif
