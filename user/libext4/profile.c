/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/fs/ext4-profile.h>

static const ext4_write_profile install_profile={
	.name="autoinstall",
	.compat=EXT4_PROFILE_INSTALL_COMPAT,
	.incompat=EXT4_PROFILE_INSTALL_INCOMPAT,
	.ro_compat=EXT4_PROFILE_INSTALL_RO_COMPAT,
	.mount_options="rw,data=ordered",
};

const ext4_write_profile*ext4_install_profile(void){
	return &install_profile;
}

bool ext4_write_profile_matches(const ext4_write_profile*profile,
uint32_t compat,uint32_t incompat,uint32_t ro_compat){
	if(!profile)return false;
	return profile->compat==compat&&profile->incompat==incompat&&
		profile->ro_compat==ro_compat;
}
