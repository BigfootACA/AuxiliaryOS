/* SPDX-License-Identifier: GPL-2.0-only */
#include<errno.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/firmware/firmware.h>
#include<kernel/net/mac80211.h>
#include<kernel/usb/usb-common.h>
#include<kernel/usb/usb-host.h>
#include<kernel/usb/usb_ch9.h>

#define AIC8800_VENDOR 0xa69c
#define AIC8800_FW_DIR "vfat://[block:partlabel:vendor]/firmware/aic8800"
#define AIC8800_FW_NAME "aic8800.bin"
#define AIC8800_CHUNK 4096U

typedef struct aic8800{
	usb_interface*interface;
	usb_device*udev;
	struct ieee80211_hw*hw;
	const firmware*firmware;
	bool claimed,running;
}aic8800;

static const struct ieee80211_channel aic8800_channels[]={
	{.center_freq=2412,.max_power=20},{.center_freq=2437,.max_power=20},
	{.center_freq=2462,.max_power=20},{.center_freq=2484,.flags=IEEE80211_CHAN_NO_IR,.max_power=20},
};

static int aic8800_start(struct ieee80211_hw*hw){
	aic8800*dev=hw->priv;
	if(!dev->firmware)return ENODEV;
	dev->running=true;
	return 0;
}

static void aic8800_stop(struct ieee80211_hw*hw){hw->priv?((aic8800*)hw->priv)->running=false:0;}
static int aic8800_config(struct ieee80211_hw*hw,uint32_t freq){
	(void)hw;
	return freq>=2400&&freq<=2500?0:EINVAL;
}
static int aic8800_tx(struct ieee80211_hw*hw,struct ieee80211_vif*vif,struct sk_buff*skb){
	aic8800*dev=hw->priv;
	(void)vif;
	kfree_skb(skb);
	return dev->running?ENOTSUP:ENETDOWN;
}
static const struct ieee80211_ops aic8800_ops={
	.start=aic8800_start,.stop=aic8800_stop,.config=aic8800_config,.tx=aic8800_tx,
};

static int aic8800_download(aic8800*dev){
	const firmware*fw=NULL;
	size_t offset=0,actual;
	uint8_t*chunk;
	int r;
	if((r=request_firmware_in(&fw,AIC8800_FW_DIR,AIC8800_FW_NAME,NULL)))return r;
	if(!fw->size||fw->size>16U*1024U*1024U){release_firmware(fw);return EFBIG;}
	if(!(chunk=malloc(AIC8800_CHUNK))){release_firmware(fw);return ENOMEM;}
	while(offset<fw->size){
		size_t len=fw->size-offset;
		if(len>AIC8800_CHUNK)len=AIC8800_CHUNK;
		memcpy(chunk,fw->data+offset,len);
		r=usb_control_msg(dev->udev,USB_DIR_OUT|USB_TYPE_VENDOR|USB_RECIP_DEVICE,
			0x01,(uint16_t)(offset/AIC8800_CHUNK),0,chunk,len,&actual);
		if(r||actual!=len){r=r?:EIO;goto out;}
		offset+=len;
	}
	r=usb_control_msg(dev->udev,USB_DIR_OUT|USB_TYPE_VENDOR|USB_RECIP_DEVICE,
		0x02,0,0,NULL,0,&actual);
out:
	free(chunk);
	if(r){release_firmware(fw);return r;}
	dev->firmware=fw;
	return 0;
}

static int aic8800_probe(usb_interface*interface,const usb_device_id*id){
	aic8800*dev;
	int r;
	if(!interface||!interface->udev||!id)return EINVAL;
	if(!(dev=zalloc(sizeof(*dev))))return ENOMEM;
	dev->interface=interface;
	dev->udev=interface->udev;
	if((r=usb_claim_interface(interface,dev)))goto fail;
	dev->claimed=true;
	if((r=aic8800_download(dev)))goto fail;
	if(!(dev->hw=ieee80211_alloc_hw(sizeof(*dev),&aic8800_ops))){r=ENOMEM;goto fail;}
	memcpy(dev->hw->priv,dev,sizeof(*dev));
	dev->hw->wiphy->channels=aic8800_channels;
	dev->hw->wiphy->n_channels=ARRAY_SIZE(aic8800_channels);
	dev->hw->wiphy->mfp=true;
	dev->hw->wiphy->perm_addr[0]=0x02;
	dev->hw->wiphy->perm_addr[1]=0xa6;
	dev->hw->wiphy->perm_addr[2]=0x88;
	dev->hw->wiphy->perm_addr[3]=(uint8_t)dev->udev->address;
	dev->hw->wiphy->perm_addr[4]=interface->number;
	dev->hw->wiphy->perm_addr[5]=0x01;
	if((r=ieee80211_register_hw(dev->hw)))goto fail;
	usb_set_intfdata(interface,dev);
	log_info("%s: aic8800 full-MAC firmware loaded",dev->udev->name);
	return 0;
fail:
	if(dev->hw){ieee80211_free_hw(dev->hw);dev->hw=NULL;}
	if(dev->firmware)release_firmware(dev->firmware);
	if(dev->claimed)usb_release_interface_claim(interface,dev);
	free(dev);
	return r;
}

static void aic8800_disconnect(usb_interface*interface){
	aic8800*dev=usb_get_intfdata(interface);
	if(!dev)return;
	if(dev->hw){if(ieee80211_unregister_hw(dev->hw))return;ieee80211_free_hw(dev->hw);}
	usb_set_intfdata(interface,NULL);
	if(dev->firmware)release_firmware(dev->firmware);
	if(dev->claimed)usb_release_interface_claim(interface,dev);
	free(dev);
}

static const usb_device_id aic8800_ids[]={
	{.match_flags=USB_DEVICE_ID_MATCH_VENDOR|USB_DEVICE_ID_MATCH_PRODUCT,.idVendor=AIC8800_VENDOR,.idProduct=0x8800},
	{.match_flags=USB_DEVICE_ID_MATCH_VENDOR|USB_DEVICE_ID_MATCH_PRODUCT,.idVendor=AIC8800_VENDOR,.idProduct=0x8801},
	{},
};

static usb_driver aic8800_driver={
	.name="aic8800",.id_table=aic8800_ids,.probe=aic8800_probe,.disconnect=aic8800_disconnect,
};

static void aic8800_register(void){
	int r=usb_register_driver(&aic8800_driver);
	if(r&&r!=EEXIST)log_warn("aic8800 USB registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(aic8800_register);
