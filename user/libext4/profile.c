/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<stddef.h>
#include<kernel/fs/ext4-profile.h>

static const ext4_write_profile install_profile={
	.name="autoinstall",
	.compat=EXT4_PROFILE_INSTALL_COMPAT,
	.incompat=EXT4_PROFILE_INSTALL_INCOMPAT,
	.ro_compat=EXT4_PROFILE_INSTALL_RO_COMPAT,
	.mount_options="rw,data=ordered",
};

static const ext4_write_profile android_stock_profile={
	.name="android-stock",
	.compat=EXT4_PROFILE_ANDROID_COMPAT,
	.incompat=EXT4_PROFILE_ANDROID_INCOMPAT,
	.ro_compat=EXT4_PROFILE_ANDROID_RO_COMPAT,
	.mount_options="rw,data=ordered",
};

static const ext4_write_profile android_metadata_csum_profile={
	.name="android-metadata-csum",
	.compat=EXT4_PROFILE_ANDROID_COMPAT,
	.incompat=EXT4_PROFILE_ANDROID_INCOMPAT|EXT4_PROFILE_INCOMPAT_64BIT,
	.ro_compat=(EXT4_PROFILE_ANDROID_RO_COMPAT&~EXT4_PROFILE_RO_GDT_CSUM)|
		EXT4_PROFILE_RO_METADATA_CSUM,
	.mount_options="rw,data=ordered",
};

const ext4_write_profile*ext4_install_profile(void){
	return &install_profile;
}

const ext4_write_profile*ext4_android_profile(ext4_android_profile_kind kind){
	if(kind==EXT4_ANDROID_METADATA_CSUM)return &android_metadata_csum_profile;
	if(kind==EXT4_ANDROID_STOCK)return &android_stock_profile;
	return NULL;
}

bool ext4_write_profile_matches(const ext4_write_profile*profile,
uint32_t compat,uint32_t incompat,uint32_t ro_compat){
	if(!profile)return false;
	return profile->compat==compat&&profile->incompat==incompat&&
		profile->ro_compat==ro_compat;
}
