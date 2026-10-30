/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-rpmhpd-types.h"
#include<stdio.h>

static void write_vote(ipcbus_writer*w,unsigned requested,unsigned active,
	uint32_t requested_level,uint32_t active_level,bool synced){
	ipcbus_write_key(w,"RequestedCorner");ipcbus_write_int(w,requested);
	ipcbus_write_key(w,"RequestedLevel");ipcbus_write_int(w,requested_level);
	ipcbus_write_key(w,"ActiveCorner");ipcbus_write_int(w,active);
	ipcbus_write_key(w,"ActiveLevel");ipcbus_write_int(w,active_level);
	ipcbus_write_key(w,"StateSynced");ipcbus_write_bool(w,synced);
}

static int read_votes(ipcbus_writer*w,const ipcbus_kread*read,void*private){
	(void)read;
	rpmhpd_status status;
	qcom_rpmhpd_read_status(private,&status);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Name");ipcbus_write_string(w,status.name);
	ipcbus_write_key(w,"Resource");ipcbus_write_string(w,status.resource);
	ipcbus_write_key(w,"Enabled");ipcbus_write_bool(w,status.enabled);
	write_vote(w,status.requested_corner,status.active_corner,
		status.requested_level,status.active_level,status.synced);
	ipcbus_write_key(w,"History");ipcbus_write_array_begin(w);
	for(unsigned i=0;i<status.count;i++){
		rpmhpd_vote*vote=&status.history[i];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"TimeMs");ipcbus_write_int(w,vote->time_ms);
		write_vote(w,vote->requested_corner,vote->active_corner,
			vote->requested_level,vote->active_level,vote->synced);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	return 0;
}

int qcom_rpmhpd_bus_register(device*dev,struct rpmhpd*pd){
	char path[256];
	int used=snprintf(path,sizeof(path),"/kernel/power/rpmhpd/%s/%s",dev->id,pd->pd.name);
	if(used<0||(size_t)used>=sizeof(path))return ENAMETOOLONG;
	return ipcbus_kproperty_create_lazy(path,"Votes",IPCBUS_PROP_READONLY,
		0777U,NULL,read_votes,pd,&pd->bus_votes);
}

void qcom_rpmhpd_bus_unregister(struct rpmhpd*pd){
	if(pd->bus_votes)ipcbus_kproperty_destroy(pd->bus_votes);
	pd->bus_votes=NULL;
}
