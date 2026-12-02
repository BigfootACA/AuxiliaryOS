/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/bluetooth/hci_core.h>
#include<string.h>

#define HCI_ADV_DATA_MAX 31U
#define HCI_AD_FLAGS 0x01
#define HCI_AD_NAME_SHORT 0x08
#define HCI_AD_NAME_COMPLETE 0x09

/* Flags, then the local name, shortened at a UTF-8 boundary when it does not fit. */
static void hci_adv_data(const struct hci_dev*hdev,uint8_t data[1+HCI_ADV_DATA_MAX]){
	size_t used=3,length=strnlen(hdev->local_name,sizeof(hdev->local_name)),room;
	uint8_t type=HCI_AD_NAME_COMPLETE;
	memset(data,0,1+HCI_ADV_DATA_MAX);
	data[1]=2;
	data[2]=HCI_AD_FLAGS;
	data[3]=hdev->br_capable?2:6;
	room=HCI_ADV_DATA_MAX-used-2;
	if(length>room){
		length=room;
		while(length&&((uint8_t)hdev->local_name[length]&0xc0)==0x80)length--;
		type=HCI_AD_NAME_SHORT;
	}
	if(length){
		data[1+used]=(uint8_t)(length+1);
		data[2+used]=type;
		memcpy(data+3+used,hdev->local_name,length);
		used+=2+length;
	}
	data[0]=(uint8_t)used;
}

int hci_adv_data_sync(struct hci_dev*hdev){
	uint8_t data[1+HCI_ADV_DATA_MAX];
	hci_adv_data(hdev,data);
	return hci_cmd_sync(hdev,0x2008,sizeof(data),data,HCI_INIT_TIMEOUT,NULL);
}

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
			if((r=hci_cmd_sync(hdev,0x2006,sizeof(params),params,HCI_INIT_TIMEOUT,NULL)))goto done;
			if((r=hci_adv_data_sync(hdev)))goto done;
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
