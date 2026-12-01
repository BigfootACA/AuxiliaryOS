/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PMIC GLINK UCSI transport and connector state handling. */

#define TAG "qcom-pmic-glink-ucsi"
#include"pmic-glink-ucsi.h"

static_assert(
	sizeof(qcom_pmic_glink_header)==12,
	"PMIC GLINK header wire size mismatch"
);
static_assert(
	sizeof(ucsi_read_request)==12,
	"PMIC GLINK UCSI read request size mismatch"
);
static_assert(
	sizeof(ucsi_write_response)==16,
	"PMIC GLINK UCSI write response size mismatch"
);
static_assert(
	sizeof(ucsi_write_request)==544,
	"PMIC GLINK UCSI v2 write request size mismatch"
);
static_assert(
	sizeof(ucsi_notify_indication)==24,
	"PMIC GLINK UCSI notification size mismatch"
);

static uint16_t ucsi_get_le16(const void*pointer){
	const uint8_t*p=pointer;
	return (uint16_t)p[0]|((uint16_t)p[1]<<8);
}

static uint32_t ucsi_get_le32(const void*pointer){
	const uint8_t*p=pointer;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

static void ucsi_put_le64(void*pointer,uint64_t value){
	uint8_t*p=pointer;
	for(unsigned i=0;i<8U;i++)p[i]=(uint8_t)(value>>(i*8U));
}

static size_t pmic_ucsi_buffer_size(const qcom_pmic_glink_ucsi*ucsi){
	return ucsi->version>=UCSI_VERSION_2_0?UCSI_BUFFER_V2_SIZE:UCSI_BUFFER_V1_SIZE;
}

static bool pmic_ucsi_state(qcom_pmic_glink_ucsi*ucsi,uint64_t*generation){
	bool online;
	uintn_t flags=spinlock_lock_irqsave(&ucsi->state_lock);
	online=ucsi->online&&!ucsi->stopping;
	if(generation)*generation=ucsi->generation;
	spinlock_unlock_irqrestore(&ucsi->state_lock,flags);
	return online;
}

static int pmic_ucsi_wait(qcom_pmic_glink_ucsi*ucsi,completion*event,uint64_t generation){
	int r;
	do{
		r=wait_for_completion_timeout(event,PMIC_GLINK_UCSI_TIMEOUT_MS);
	}while(r==EINTR);
	if(r)return r;
	uint64_t current;
	if(!pmic_ucsi_state(ucsi,&current)||current!=generation)return ECANCELED;
	return 0;
}

static int pmic_ucsi_read(qcom_pmic_glink_ucsi*ucsi){
	ucsi_read_request request={0};
	uint64_t generation;
	int r;
	if(!pmic_ucsi_state(ucsi,&generation))return ENOTCONN;
	request.header.owner=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_OWNER_USBC);
	request.header.type=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_REQ_RESP);
	request.header.opcode=qcom_pmic_glink_cpu_to_le32(UC_UCSI_READ_BUF_REQ);
	completion_reinit(&ucsi->read_ack);
	ucsi->read_length=0;
	ucsi->read_result=ETIMEDOUT;
	if((r=qcom_pmic_glink_send(ucsi->client,&request,sizeof(request)))!=0)return r;
	if((r=pmic_ucsi_wait(ucsi,&ucsi->read_ack,generation))!=0)return r;
	return ucsi->read_result;
}

static int pmic_ucsi_write_control(qcom_pmic_glink_ucsi*ucsi,uint64_t control){
	ucsi_write_request request={0};
	uint64_t generation;
	size_t buffer_size;
	size_t request_size;
	int r;
	if(!ucsi->version||!pmic_ucsi_state(ucsi,&generation))return ENOTCONN;
	buffer_size=pmic_ucsi_buffer_size(ucsi);
	request_size=sizeof(request.header)+buffer_size+sizeof(request.reserved);
	request.header.owner=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_OWNER_USBC);
	request.header.type=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_REQ_RESP);
	request.header.opcode=qcom_pmic_glink_cpu_to_le32(UC_UCSI_WRITE_BUF_REQ);
	ucsi_put_le64(request.buffer+UCSI_CONTROL_OFFSET,control);
	completion_reinit(&ucsi->write_ack);
	ucsi->write_result=ETIMEDOUT;
	if((r=qcom_pmic_glink_send(ucsi->client,&request,request_size))!=0)return r;
	if((r=pmic_ucsi_wait(ucsi,&ucsi->write_ack,generation))!=0)return r;
	return ucsi->write_result;
}

static int pmic_ucsi_read_cci(qcom_pmic_glink_ucsi*ucsi,uint32_t*cci){
	int r;
	if(unlikely(!cci))return EINVAL;
	if((r=pmic_ucsi_read(ucsi))!=0)return r;
	if(ucsi->read_length<UCSI_MESSAGE_IN_OFFSET)return EPROTO;
	*cci=ucsi_get_le32(ucsi->read_buffer+UCSI_CCI_OFFSET);
	return 0;
}

static int pmic_ucsi_poll_cci(qcom_pmic_glink_ucsi*ucsi,uint32_t mask,uint32_t*cci,void*response,size_t response_size){
	uint64_t deadline=0;
	unsigned attempts=PMIC_GLINK_UCSI_TIMEOUT_MS/PMIC_GLINK_UCSI_POLL_MS;
	int r;
	if(timer_is_initialized())deadline=timer_read_milliseconds()+PMIC_GLINK_UCSI_TIMEOUT_MS;
	for(;;){
		uint32_t value;
		if((r=pmic_ucsi_read_cci(ucsi,&value))!=0)return r;
		if(cci)*cci=value;
		if(!(value&UCSI_CCI_BUSY)&&(value&mask)){
			if((mask&UCSI_CCI_COMMAND_COMPLETE)&&(value&UCSI_CCI_ERROR))return EIO;
			if((mask&UCSI_CCI_COMMAND_COMPLETE)&&(value&UCSI_CCI_NOT_SUPPORTED))return ENOTSUP;
			size_t length=UCSI_CCI_LENGTH(value);
			if(UCSI_MESSAGE_IN_OFFSET+length>ucsi->read_length)return EPROTO;
			if(response&&response_size){
				length=MIN(length,response_size);
				memcpy(response,ucsi->read_buffer+UCSI_MESSAGE_IN_OFFSET,length);
			}
			return 0;
		}
		if(deadline&&timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		if(!deadline){
			if(!attempts)return ETIMEDOUT;
			attempts--;
		}
		task_msleep(PMIC_GLINK_UCSI_POLL_MS);
	}
}

static int pmic_ucsi_ack(qcom_pmic_glink_ucsi*ucsi,uint64_t flags){
	int r=pmic_ucsi_write_control(ucsi,UCSI_ACK_CC_CI|flags);
	if(r)return r;
	return pmic_ucsi_poll_cci(ucsi,UCSI_CCI_ACK_COMPLETE,NULL,NULL,0);
}

static int pmic_ucsi_command(
	qcom_pmic_glink_ucsi*ucsi,uint64_t command,void*response,size_t response_size,bool connector_ack
){
	uint64_t ack_flags=UCSI_ACK_COMMAND_COMPLETE;
	uint32_t cci=0;
	int ack=0;
	int r=pmic_ucsi_write_control(ucsi,command);
	if(!r)r=pmic_ucsi_poll_cci(ucsi,UCSI_CCI_COMMAND_COMPLETE,&cci,response,response_size);
	if(cci&UCSI_CCI_COMMAND_COMPLETE){
		if(!r&&connector_ack)ack_flags|=UCSI_ACK_CONNECTOR_CHANGE;
		ack=pmic_ucsi_ack(ucsi,ack_flags);
	}
	return r?:ack;
}

static int pmic_ucsi_reset(qcom_pmic_glink_ucsi*ucsi){
	uint32_t cci;
	int r;
	if((r=pmic_ucsi_read_cci(ucsi,&cci))!=0)return r;
	if(cci&UCSI_CCI_RESET_COMPLETE){
		r=pmic_ucsi_command(ucsi,UCSI_SET_NOTIFICATION_ENABLE,NULL,0,false);
		if(r&&r!=ETIMEDOUT)return r;
	}
	if((r=pmic_ucsi_write_control(ucsi,UCSI_PPM_RESET))!=0)return r;
	task_msleep(20U);
	return pmic_ucsi_poll_cci(ucsi,UCSI_CCI_RESET_COMPLETE,NULL,NULL,0);
}

static usb_role pmic_ucsi_role(const uint8_t*status){
	uint32_t value=ucsi_get_le32(status);
	unsigned partner=(value>>UCSI_STATUS_PARTNER_SHIFT)&UCSI_STATUS_PARTNER_MASK;
	if(!(value&UCSI_STATUS_CONNECTED)||!(value&UCSI_STATUS_PARTNER_USB))return USB_ROLE_NONE;
	if(partner==UCSI_PARTNER_DFP)return USB_ROLE_DEVICE;
	if(partner==UCSI_PARTNER_UFP||partner==UCSI_PARTNER_CABLE_UFP)return USB_ROLE_HOST;
	return USB_ROLE_NONE;
}

static int pmic_ucsi_get_orientation(
	qcom_pmic_glink_ucsi*ucsi,pmic_glink_ucsi_port*port,const uint8_t*status,typec_orientation*orientation
){
	int value;
	if(!status||!(ucsi_get_le32(status)&UCSI_STATUS_CONNECTED)){
		*orientation=TYPEC_ORIENTATION_NONE;
		return 0;
	}
	if(port->orientation_gpio){
		value=gpiod_get_value(port->orientation_gpio);
		if(value!=0&&value!=1)return value;
		*orientation=value?TYPEC_ORIENTATION_REVERSE:TYPEC_ORIENTATION_NORMAL;
		return 0;
	}
	if(ucsi->version>=UCSI_VERSION_2_0){
		*orientation=status[10]&BIT(6)?TYPEC_ORIENTATION_REVERSE:TYPEC_ORIENTATION_NORMAL;
		return 0;
	}
	return ENOTSUP;
}

static int pmic_ucsi_set_orientation(
	qcom_pmic_glink_ucsi*ucsi,pmic_glink_ucsi_port*port,const uint8_t*status
){
	typec_orientation orientation;
	int r;
	if(!port->active||!port->orientation_switch)return 0;
	if((r=pmic_ucsi_get_orientation(ucsi,port,status,&orientation))!=0)return r==ENOTSUP?0:r;
	if(port->orientation==orientation)return 0;
	if((r=typec_switch_set(port->orientation_switch,orientation))!=0)return r;
	port->orientation=orientation;
	return 0;
}

static int pmic_ucsi_set_role(qcom_pmic_glink_ucsi*ucsi,pmic_glink_ucsi_port*port,usb_role role){
	int r;
	if(!port->active||!port->role_switch)return 0;
	if(port->role==role)return 0;
	if((r=usb_role_switch_set_role(port->role_switch,role))!=0)return r;
	dev_debug(ucsi->dev,"UCSI connector %u role %s",port->index+1U,usb_role_string(role));
	port->role=role;
	return 0;
}

static int pmic_ucsi_set_path(
	qcom_pmic_glink_ucsi*ucsi,pmic_glink_ucsi_port*port,const uint8_t*status,usb_role role
){
	int first=pmic_ucsi_set_orientation(ucsi,port,status);
	int r=pmic_ucsi_set_role(ucsi,port,role);
	return first?:r;
}

void pmic_ucsi_disconnect_all(qcom_pmic_glink_ucsi*ucsi){
	for(unsigned i=0;i<ARRAY_SIZE(ucsi->ports);i++){
		pmic_glink_ucsi_port*port=&ucsi->ports[i];
		int r=pmic_ucsi_set_path(ucsi,port,NULL,USB_ROLE_NONE);
		if(r)
			dev_warn(ucsi->dev,"failed to disconnect UCSI connector %u: %s",port->index,strerror(r));
	}
}

static int pmic_ucsi_query_port(qcom_pmic_glink_ucsi*ucsi,pmic_glink_ucsi_port*port,bool connector_ack){
	uint8_t status[19]={0};
	usb_role role;
	int r;
	if(!port->active){
		if(connector_ack)return pmic_ucsi_ack(ucsi,UCSI_ACK_CONNECTOR_CHANGE);
		return 0;
	}
	r=pmic_ucsi_command(
		ucsi,
		UCSI_GET_CONNECTOR_STATUS|UCSI_CONNECTOR_NUMBER(port->index+1U),
		status,
		sizeof(status),
		connector_ack
	);
	if(r)return r;
	role=pmic_ucsi_role(status);
	return pmic_ucsi_set_path(ucsi,port,status,role);
}

static int pmic_ucsi_refresh(qcom_pmic_glink_ucsi*ucsi,unsigned connector,bool connector_ack){
	int first=0;
	if(connector){
		if(connector>ARRAY_SIZE(ucsi->ports))return EPROTO;
		return pmic_ucsi_query_port(ucsi,&ucsi->ports[connector-1U],connector_ack);
	}
	for(unsigned i=0;i<ARRAY_SIZE(ucsi->ports);i++){
		int r=pmic_ucsi_query_port(ucsi,&ucsi->ports[i],false);
		if(r&&!first)first=r;
	}
	return first;
}

static int pmic_ucsi_initialize(qcom_pmic_glink_ucsi*ucsi,uint64_t generation){
	uint64_t notifications=UCSI_SET_NOTIFICATION_ENABLE|UCSI_ENABLE_NTFY_CMD_COMPLETE|UCSI_ENABLE_NTFY_PARTNER_CHANGE|
		UCSI_ENABLE_NTFY_PWR_DIR_CHANGE|UCSI_ENABLE_NTFY_CONNECTOR_CHANGE|UCSI_ENABLE_NTFY_ERROR;
	int r;
	ucsi->version=0;
	if((r=pmic_ucsi_read(ucsi))!=0)return r;
	if(ucsi->read_length<sizeof(uint16_t))return EPROTO;
	ucsi->version=ucsi_get_le16(ucsi->read_buffer+UCSI_VERSION_OFFSET);
	/* UCSI 2.x and 3.x use the same enlarged GLINK transport buffer. */
	if(ucsi->version<UCSI_VERSION_1_0)return ENOTSUP;
	if((r=pmic_ucsi_reset(ucsi))!=0)return r;
	if((r=pmic_ucsi_command(ucsi,notifications,NULL,0,false))!=0)return r;
	if((r=pmic_ucsi_refresh(ucsi,0,false))!=0)return r;
	ucsi->initialized_generation=generation;
	dev_info(ucsi->dev,"PMIC GLINK UCSI %x.%02x initialized",ucsi->version>>8,ucsi->version&0xffU);
	return 0;
}

static int pmic_ucsi_process_notification(qcom_pmic_glink_ucsi*ucsi){
	uint32_t cci;
	unsigned connector;
	int r;
	if((r=pmic_ucsi_read_cci(ucsi,&cci))!=0)return r;
	if(cci&UCSI_CCI_BUSY)return 0;
	if(!(connector=UCSI_CCI_CONNECTOR(cci)))return 0;
	if(connector>ARRAY_SIZE(ucsi->ports)){
		r=pmic_ucsi_ack(ucsi,UCSI_ACK_CONNECTOR_CHANGE);
		return r?:EPROTO;
	}
	return pmic_ucsi_refresh(ucsi,connector,true);
}

int pmic_ucsi_worker(void*argument){
	qcom_pmic_glink_ucsi*ucsi=argument;
	for(;;){
		uint64_t generation;
		bool notify;
		int r;
		do{
			r=wait_for_completion_handoff(&ucsi->event);
		}while(r==EINTR);
		if(r&&r!=ENOTSUP)return r;
		if(__atomic_load_n(&ucsi->stopping,__ATOMIC_ACQUIRE))break;
		if(!pmic_ucsi_state(ucsi,&generation)){
			ucsi->version=0;
			ucsi->initialized_generation=0;
			pmic_ucsi_disconnect_all(ucsi);
			continue;
		}
		if(ucsi->initialized_generation!=generation){
			r=pmic_ucsi_initialize(ucsi,generation);
			if(r){
				dev_warn(ucsi->dev,"failed to initialize PMIC GLINK UCSI: %s",strerror(r));
				pmic_ucsi_disconnect_all(ucsi);
			}
			continue;
		}
		uintn_t flags=spinlock_lock_irqsave(&ucsi->state_lock);
		notify=ucsi->notify_pending;
		ucsi->notify_pending=false;
		spinlock_unlock_irqrestore(&ucsi->state_lock,flags);
		if(notify&&(r=pmic_ucsi_process_notification(ucsi))!=0)
			dev_warn(ucsi->dev,"failed to process UCSI notification: %s",strerror(r));
	}
	pmic_ucsi_disconnect_all(ucsi);
	return 0;
}

static void pmic_ucsi_read_response(qcom_pmic_glink_ucsi*ucsi,const void*data,size_t length){
	const uint8_t*bytes=data;
	size_t maximum;
	size_t payload;
	if(length<sizeof(qcom_pmic_glink_header)+sizeof(uint32_t))return;
	payload=length-sizeof(qcom_pmic_glink_header)-sizeof(uint32_t);
	maximum=UCSI_BUFFER_V2_SIZE;
	if(ucsi->version)maximum=pmic_ucsi_buffer_size(ucsi);
	if(payload>maximum)return;
	ucsi->read_result=ucsi_get_le32(bytes+length-sizeof(uint32_t))?EIO:0;
	if(!ucsi->read_result){
		memzero(ucsi->read_buffer,sizeof(ucsi->read_buffer));
		memcpy(ucsi->read_buffer,bytes+sizeof(qcom_pmic_glink_header),payload);
		ucsi->read_length=payload;
	}
	complete(&ucsi->read_ack);
}

static void pmic_ucsi_write_response(qcom_pmic_glink_ucsi*ucsi,const void*data,size_t length){
	const ucsi_write_response*response=data;
	if(length!=sizeof(*response))return;
	ucsi->write_result=ucsi_get_le32(&response->return_code)?EIO:0;
	complete(&ucsi->write_ack);
}

void pmic_ucsi_receive(const void*data,size_t length,void*private){
	qcom_pmic_glink_ucsi*ucsi=private;
	const qcom_pmic_glink_header*header=data;
	uint32_t opcode;
	if(!ucsi||length<sizeof(*header))return;
	if(qcom_pmic_glink_le32_to_cpu(header->owner)!=PMIC_GLINK_OWNER_USBC)return;
	opcode=qcom_pmic_glink_le32_to_cpu(header->opcode);
	switch(opcode){
		case UC_UCSI_READ_BUF_REQ:
			pmic_ucsi_read_response(ucsi,data,length);
			break;
		case UC_UCSI_WRITE_BUF_REQ:
			pmic_ucsi_write_response(ucsi,data,length);
			break;
		case UC_UCSI_USBC_NOTIFY_IND:{
			const ucsi_notify_indication*indication=data;
			uintn_t flags;
			if(length<sizeof(*indication)||ucsi_get_le32(&indication->receiver)!=UC_NOTIFY_RECEIVER_UCSI)break;
			flags=spinlock_lock_irqsave(&ucsi->state_lock);
			if(ucsi->online&&!ucsi->stopping)ucsi->notify_pending=true;
			spinlock_unlock_irqrestore(&ucsi->state_lock,flags);
			complete(&ucsi->event);
			break;
		}
		default:
			break;
	}
}

void pmic_ucsi_state_change(bool online,void*private){
	qcom_pmic_glink_ucsi*ucsi=private;
	uintn_t flags;
	if(!ucsi)return;
	flags=spinlock_lock_irqsave(&ucsi->state_lock);
	if(!ucsi->stopping){
		ucsi->online=online;
		ucsi->notify_pending=false;
		ucsi->generation++;
	}
	spinlock_unlock_irqrestore(&ucsi->state_lock,flags);
	if(!online){
		complete_all(&ucsi->read_ack);
		complete_all(&ucsi->write_ack);
	}
	complete(&ucsi->event);
}

void pmic_ucsi_put_ports(qcom_pmic_glink_ucsi*ucsi){
	for(unsigned i=0;i<ARRAY_SIZE(ucsi->ports);i++){
		pmic_glink_ucsi_port*port=&ucsi->ports[i];
		if(port->role_switch)usb_role_switch_put(port->role_switch);
		if(port->orientation_switch)typec_switch_put(port->orientation_switch);
		if(port->orientation_gpio)gpiod_put(port->orientation_gpio);
		port->role_switch=NULL;
		port->orientation_switch=NULL;
		port->orientation_gpio=NULL;
		port->active=false;
		port->role=USB_ROLE_NONE;
		port->orientation=TYPEC_ORIENTATION_NONE;
	}
}

bool pmic_ucsi_node_seen(const of_node*nodes,unsigned count,const of_node*node){
	for(unsigned i=0;i<count;i++)
		if(nodes[i].fdt==node->fdt&&nodes[i].node==node->node)return true;
	return false;
}
