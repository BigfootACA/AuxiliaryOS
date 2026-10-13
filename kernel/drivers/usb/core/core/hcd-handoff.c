/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"core-registration.h"

int usb_hcd_handoff_close(usb_hcd*hcd){
	if(!hcd)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&usb_lock);
	int error=0;
	if(!hcd->bus.registered||!hcd->started||hcd->stopping)error=ENODEV;
	else if(hcd->handoff_closed)error=EBUSY;
	else __atomic_store_n(&hcd->handoff_closed,true,__ATOMIC_SEQ_CST);
	spinlock_unlock_irqrestore(&usb_lock,flags);
	return error;
}

void usb_hcd_handoff_resume(usb_hcd*hcd){
	if(!hcd)return;
	uintn_t flags=spinlock_lock_irqsave(&usb_lock);
	__atomic_store_n(&hcd->handoff_closed,false,__ATOMIC_SEQ_CST);
	spinlock_unlock_irqrestore(&usb_lock,flags);
	usb_hcd_notify_event(hcd,true);
}
