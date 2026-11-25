/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stddef.h>
#include<kernel/net/net_namespace.h>

static net initial_net={
	.user_ns=NULL,
	.unprivileged_port_start=1024,
};

net*net_initial(void){
	return &initial_net;
}

net*net_current(void){
	/* CLONE_NEWNET is rejected until the network namespace type exists. */
	return net_initial();
}

bool net_port_requires_bind_service(const net*ns,uint16_t port){
	uint16_t start=ns?ns->unprivileged_port_start:1024;
	return port&&port<start;
}
