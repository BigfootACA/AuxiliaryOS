/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<kernel/tests/selftest.h>
#include"network-selftest-private.h"

static int network_selftest(void){
	int failed=0;
	if(network_selftest_checksum())
		failed++;
	if(network_selftest_gro())
		failed++;
	if(network_selftest_netdevice())failed++;
	if(network_selftest_socket())failed++;
	if(network_selftest_loopback())failed++;
	if(network_selftest_ipv4())failed++;
	if(network_selftest_tcp())failed++;
	if(network_selftest_tcp_bind())failed++;
	if(network_selftest_vsock())failed++;
	if(network_selftest_udp_options())failed++;
	if (network_selftest_review_b6())
		failed++;
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(network,"network","network framework self test",network_selftest,SELFTEST_DEFAULT);
