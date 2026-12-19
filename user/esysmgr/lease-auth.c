/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<ipcbus.h>
#include<sys/prctl.h>

bool service_lease_role_default_allowed(const ipcbus_message*msg){
	return msg&&(!msg->uid||msg->role==AUX_ROLE_SERVICE);
}

bool service_lease_quota_reached(size_t total,size_t owned,size_t unprivileged,uid_t uid){
	return total>=256||owned>=32||(uid&&unprivileged>=224);
}
