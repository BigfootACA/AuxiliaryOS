/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"cpu-state-private.h"

int efi_arm64_cpu_begin_pair(efi_domain*domain,efi_arm64_cpu_state**lower,efi_arm64_cpu_state**upper){
	if(!domain||!lower||!upper||lower==upper)return EINVAL;
	*lower=NULL;
	*upper=NULL;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	efi_arm64_cpu_state*first=efi_arm64_cpu_find_level(domain,ARM64_STAGE1_EL1);
	efi_arm64_cpu_state*second=efi_arm64_cpu_find_level(domain,ARM64_STAGE1_EL2);
	if(!first||!second){
		mutex_unlock(&domain->lifecycle_lock);
		return ENODEV;
	}
	/* Hold lifecycle across both acquisitions. A register writer retains it
	 * while draining a lease, so no partially leased export can wait behind
	 * that writer for the other bank. Release leases needs none of these locks. */
	mutex_lock_uninterruptible(&first->lock);
	mutex_lock_uninterruptible(&second->lock);
	int error=efi_arm64_table_refresh(first);
	if(!error)error=efi_arm64_table_refresh(second);
	if(!error){
		mutex_lock_uninterruptible(&domain->lock);
		if(domain->state!=EFI_DOMAIN_LIVE){
			error=ECANCELED;
			mutex_unlock(&domain->lock);
		}
	}
	if(error){
		mutex_unlock(&second->lock);
		mutex_unlock(&first->lock);
		mutex_unlock(&domain->lifecycle_lock);
		return error;
	}
	*lower=first;
	*upper=second;
	return 0;
}

void efi_arm64_cpu_end_pair(efi_arm64_cpu_state*lower,efi_arm64_cpu_state*upper){
	mutex_unlock(&lower->domain->lock);
	mutex_unlock(&upper->lock);
	mutex_unlock(&lower->lock);
	mutex_unlock(&lower->domain->lifecycle_lock);
}
