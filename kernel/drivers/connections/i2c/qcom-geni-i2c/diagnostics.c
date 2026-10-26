/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "geni-i2c-private.h"

void geni_i2c_probe_trace(const char*line){
	size_t length=strlen(line);
	(void)ramoops_write_atomic(line,length);
	log_print(!strncmp(line,"WARN: ",6)?LOG_WARNING:LOG_INFO,line);
}

weak_func bool geni_i2c_probe_fifo_requested(device*dev){
	(void)dev;
	return false;
}
