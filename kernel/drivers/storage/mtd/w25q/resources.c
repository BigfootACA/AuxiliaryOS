#define TAG "spi-nor"
#include"spi-nor.h"

int snor_get_optional_resources(w25q_data*data){
	int r;
	errno=0;
	data->vcc=regulator_get_optional(&data->dev,"vcc");
	if(!data->vcc&&errno!=ENODEV&&errno!=ENOENT)RET(errno?:EIO);
	if(data->vcc&&(r=regulator_enable(data->vcc))!=0)return r;
	data->vcc_enabled=!!data->vcc;
	errno=0;
	data->reset_gpio=gpiod_get_optional(&data->dev,"reset",0);
	if(!data->reset_gpio){
		if(errno!=ENODEV&&errno!=ENOENT)RET(errno?:EIO);
	}else{
		CHKRET(gpiod_request(data->reset_gpio,"spi-nor-reset"));
		data->reset_requested=true;
		CHKRET(gpiod_direction_output(data->reset_gpio,true));
		usleep(1);
		CHKRET(gpiod_set_value(data->reset_gpio,false));
		usleep(30);
	}
	if(!snor_has_property(data,"no-wp")){
		errno=0;
		data->wp_gpio=gpiod_get_optional(&data->dev,"wp",0);
		if(!data->wp_gpio){
			if(errno!=ENODEV&&errno!=ENOENT)RET(errno?:EIO);
		}else{
			CHKRET(gpiod_request(data->wp_gpio,"spi-nor-wp"));
			data->wp_requested=true;
			CHKRET(gpiod_direction_output(data->wp_gpio,data->read_only));
		}
	}
	return 0;
}

void snor_release_resources(w25q_data*data){
	if(data->wp_gpio){
		if(data->wp_requested)gpiod_free(data->wp_gpio);
		gpiod_put(data->wp_gpio);
		data->wp_gpio=NULL;
		data->wp_requested=false;
	}
	if(data->reset_gpio){
		if(data->reset_requested)gpiod_free(data->reset_gpio);
		gpiod_put(data->reset_gpio);
		data->reset_gpio=NULL;
		data->reset_requested=false;
	}
	if(data->vcc_enabled)(void)regulator_disable(data->vcc);
	data->vcc_enabled=false;
	regulator_put(data->vcc);
	data->vcc=NULL;
}

void snor_restore_hardware(w25q_data*data){
	int r;
	if(data->qe_changed&&(r=snor_restore_quad_enable(data))!=0)
		log_warn("%s: failed to restore quad-enable state: %s",data->name,strerror(r));
	data->qe_changed=false;
	if(data->entered_4b&&(r=snor_set_4byte_mode(data,false))!=0)
		log_warn("%s: failed to exit 4-byte address mode: %s",data->name,strerror(r));
	data->entered_4b=false;
	(void)snor_write_disable(data);
}
