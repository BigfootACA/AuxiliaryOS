/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/bluetooth/hci_core.h>

int hci_set_connectable(struct hci_dev*hdev,bool enabled){
	if(!hdev)return EINVAL;
	int r=mutex_lock(&hdev->req_lock);
	if(r)return r;
	if(!hdev->powered||hdev->closing){r=ENETDOWN;goto done;}
	if(hdev->connectable==enabled&&(!enabled||!hdev->le_capable||hdev->advertising))goto done;
	uint8_t scan=enabled?3:0,adv=enabled;
	if(hdev->le_capable){
		if(enabled){
			uint8_t params[15]={0xa0,0,0xa0,0,0,0,0,0,0,0,0,0,0,7,0};
			uint8_t data[32]={3,2,1,6};
			data[3]=hdev->br_capable?2:6;
			if((r=hci_cmd_sync(hdev,0x2006,sizeof(params),params,HCI_INIT_TIMEOUT,NULL)))goto done;
			if((r=hci_cmd_sync(hdev,0x2008,sizeof(data),data,HCI_INIT_TIMEOUT,NULL)))goto done;
		}
		if((r=hci_cmd_sync(hdev,0x200a,1,&adv,HCI_INIT_TIMEOUT,NULL)))goto done;
		hdev->advertising=enabled;
	}
	if(hdev->br_capable&&(r=hci_cmd_sync(hdev,0x0c1a,1,&scan,HCI_INIT_TIMEOUT,NULL))){
		if(enabled&&hdev->advertising){adv=0;hci_cmd_sync(hdev,0x200a,1,&adv,HCI_INIT_TIMEOUT,NULL);hdev->advertising=false;}
		goto done;
	}
	hdev->connectable=enabled;
	hci_bus_update(hdev);
done:
	mutex_unlock(&hdev->req_lock);return r;
}
