// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm Protection Domain mapper, derived from Linux qcom_pd_mapper.c
 * and qcom_pdr_msg.c.
 */

#define TAG "qcom-pd-mapper"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/soc/qcom/qmi.h>

#define SERVREG_QMI_VERSION 0x101U
#define SERVREG_QMI_INSTANCE 0U
#define SERVREG_GET_DOMAIN_LIST_REQ 0x21U
#define SERVREG_LOC_PFR_REQ 0x24U
#define SERVREG_NAME_LENGTH 64U
#define SERVREG_PFR_LENGTH 256U
#define SERVREG_DOMAIN_LIST_LENGTH 32U
#define SERVREG_GET_DOMAIN_LIST_REQ_MAX_LEN 74U
#define SERVREG_GET_DOMAIN_LIST_RESP_MAX_LEN 2389U
#define SERVREG_LOC_PFR_RESP_MAX_LEN 10U
#define TMS_SERVREG_SERVICE "tms/servreg"

struct servreg_location_entry{
	char name[SERVREG_NAME_LENGTH+1];
	uint8_t service_data_valid;
	uint32_t service_data;
	uint32_t instance;
};

struct servreg_get_domain_list_req{
	char service_name[SERVREG_NAME_LENGTH+1];
	uint8_t domain_offset_valid;
	uint32_t domain_offset;
};

struct servreg_get_domain_list_resp{
	qmi_response_type_v01 resp;
	uint8_t total_domains_valid;
	uint16_t total_domains;
	uint8_t db_rev_count_valid;
	uint16_t db_rev_count;
	uint8_t domain_list_valid;
	uint32_t domain_list_len;
	struct servreg_location_entry domain_list[SERVREG_DOMAIN_LIST_LENGTH];
};

struct servreg_loc_pfr_req{
	char service[SERVREG_NAME_LENGTH+1];
	char reason[SERVREG_PFR_LENGTH+1];
};

struct servreg_loc_pfr_resp{
	qmi_response_type_v01 rsp;
};

static const qmi_elem_info servreg_location_entry_ei[]={
	{
		.data_type=QMI_STRING,
		.elem_len=SERVREG_NAME_LENGTH+1,
		.elem_size=sizeof(char),
		.array_type=NO_ARRAY,
		.tlv_type=0,
		.offset=offsetof(struct servreg_location_entry,name),
	},
	{
		.data_type=QMI_UNSIGNED_4_BYTE,
		.elem_len=1,
		.elem_size=sizeof(uint32_t),
		.array_type=NO_ARRAY,
		.tlv_type=0,
		.offset=offsetof(struct servreg_location_entry,instance),
	},
	{
		.data_type=QMI_UNSIGNED_1_BYTE,
		.elem_len=1,
		.elem_size=sizeof(uint8_t),
		.array_type=NO_ARRAY,
		.tlv_type=0,
		.offset=offsetof(struct servreg_location_entry,service_data_valid),
	},
	{
		.data_type=QMI_UNSIGNED_4_BYTE,
		.elem_len=1,
		.elem_size=sizeof(uint32_t),
		.array_type=NO_ARRAY,
		.tlv_type=0,
		.offset=offsetof(struct servreg_location_entry,service_data),
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info servreg_get_domain_list_req_ei[]={
	{
		.data_type=QMI_STRING,
		.elem_len=SERVREG_NAME_LENGTH+1,
		.elem_size=sizeof(char),
		.array_type=NO_ARRAY,
		.tlv_type=0x01,
		.offset=offsetof(struct servreg_get_domain_list_req,service_name),
	},
	{
		.data_type=QMI_OPT_FLAG,
		.elem_len=1,
		.elem_size=sizeof(uint8_t),
		.array_type=NO_ARRAY,
		.tlv_type=0x10,
		.offset=offsetof(struct servreg_get_domain_list_req,domain_offset_valid),
	},
	{
		.data_type=QMI_UNSIGNED_4_BYTE,
		.elem_len=1,
		.elem_size=sizeof(uint32_t),
		.array_type=NO_ARRAY,
		.tlv_type=0x10,
		.offset=offsetof(struct servreg_get_domain_list_req,domain_offset),
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info servreg_get_domain_list_resp_ei[]={
	{
		.data_type=QMI_STRUCT,
		.elem_len=1,
		.elem_size=sizeof(qmi_response_type_v01),
		.array_type=NO_ARRAY,
		.tlv_type=0x02,
		.offset=offsetof(struct servreg_get_domain_list_resp,resp),
		.ei_array=qmi_response_type_v01_ei,
	},
	{
		.data_type=QMI_OPT_FLAG,
		.elem_len=1,
		.elem_size=sizeof(uint8_t),
		.array_type=NO_ARRAY,
		.tlv_type=0x10,
		.offset=offsetof(struct servreg_get_domain_list_resp,total_domains_valid),
	},
	{
		.data_type=QMI_UNSIGNED_2_BYTE,
		.elem_len=1,
		.elem_size=sizeof(uint16_t),
		.array_type=NO_ARRAY,
		.tlv_type=0x10,
		.offset=offsetof(struct servreg_get_domain_list_resp,total_domains),
	},
	{
		.data_type=QMI_OPT_FLAG,
		.elem_len=1,
		.elem_size=sizeof(uint8_t),
		.array_type=NO_ARRAY,
		.tlv_type=0x11,
		.offset=offsetof(struct servreg_get_domain_list_resp,db_rev_count_valid),
	},
	{
		.data_type=QMI_UNSIGNED_2_BYTE,
		.elem_len=1,
		.elem_size=sizeof(uint16_t),
		.array_type=NO_ARRAY,
		.tlv_type=0x11,
		.offset=offsetof(struct servreg_get_domain_list_resp,db_rev_count),
	},
	{
		.data_type=QMI_OPT_FLAG,
		.elem_len=1,
		.elem_size=sizeof(uint8_t),
		.array_type=NO_ARRAY,
		.tlv_type=0x12,
		.offset=offsetof(struct servreg_get_domain_list_resp,domain_list_valid),
	},
	{
		.data_type=QMI_DATA_LEN,
		.elem_len=1,
		.elem_size=sizeof(uint8_t),
		.array_type=NO_ARRAY,
		.tlv_type=0x12,
		.offset=offsetof(struct servreg_get_domain_list_resp,domain_list_len),
	},
	{
		.data_type=QMI_STRUCT,
		.elem_len=SERVREG_DOMAIN_LIST_LENGTH,
		.elem_size=sizeof(struct servreg_location_entry),
		.array_type=VAR_LEN_ARRAY,
		.tlv_type=0x12,
		.offset=offsetof(struct servreg_get_domain_list_resp,domain_list),
		.ei_array=servreg_location_entry_ei,
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info servreg_loc_pfr_req_ei[]={
	{
		.data_type=QMI_STRING,
		.elem_len=SERVREG_NAME_LENGTH+1,
		.elem_size=sizeof(char),
		.array_type=NO_ARRAY,
		.tlv_type=0x01,
		.offset=offsetof(struct servreg_loc_pfr_req,service),
	},
	{
		.data_type=QMI_STRING,
		.elem_len=SERVREG_PFR_LENGTH+1,
		.elem_size=sizeof(char),
		.array_type=NO_ARRAY,
		.tlv_type=0x02,
		.offset=offsetof(struct servreg_loc_pfr_req,reason),
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info servreg_loc_pfr_resp_ei[]={
	{
		.data_type=QMI_STRUCT,
		.elem_len=1,
		.elem_size=sizeof(qmi_response_type_v01),
		.array_type=NO_ARRAY,
		.tlv_type=0x02,
		.offset=offsetof(struct servreg_loc_pfr_resp,rsp),
		.ei_array=qmi_response_type_v01_ei,
	},
	{.data_type=QMI_EOTI},
};

struct qcom_pdm_domain_data{
	const char*domain;
	uint32_t instance_id;
	const char*services[4];
};

static const struct qcom_pdm_domain_data adsp_audio_pd={
	.domain="msm/adsp/audio_pd",.instance_id=74,.services={"avs/audio",NULL},
};
static const struct qcom_pdm_domain_data adsp_charger_pd={
	.domain="msm/adsp/charger_pd",.instance_id=74,.services={NULL},
};
static const struct qcom_pdm_domain_data adsp_root_pd={
	.domain="msm/adsp/root_pd",.instance_id=74,.services={NULL},
};
static const struct qcom_pdm_domain_data adsp_root_pd_pdr={
	.domain="msm/adsp/root_pd",.instance_id=74,.services={"tms/pdr_enabled",NULL},
};
static const struct qcom_pdm_domain_data adsp_sensor_pd={
	.domain="msm/adsp/sensor_pd",.instance_id=74,.services={NULL},
};
static const struct qcom_pdm_domain_data cdsp_root_pd={
	.domain="msm/cdsp/root_pd",.instance_id=76,.services={NULL},
};
static const struct qcom_pdm_domain_data slpi_root_pd={
	.domain="msm/slpi/root_pd",.instance_id=90,.services={NULL},
};
static const struct qcom_pdm_domain_data slpi_sensor_pd={
	.domain="msm/slpi/sensor_pd",.instance_id=90,.services={NULL},
};
static const struct qcom_pdm_domain_data mpss_root_pd={
	.domain="msm/modem/root_pd",.instance_id=180,.services={"tms/pdr_enabled",NULL},
};
static const struct qcom_pdm_domain_data mpss_root_pd_gps={
	.domain="msm/modem/root_pd",.instance_id=180,.services={"gps/gps_service",NULL},
};
static const struct qcom_pdm_domain_data mpss_root_pd_gps_pdr={
	.domain="msm/modem/root_pd",.instance_id=180,
	.services={"gps/gps_service","tms/pdr_enabled",NULL},
};
static const struct qcom_pdm_domain_data mpss_wlan_pd={
	.domain="msm/modem/wlan_pd",.instance_id=180,
	.services={"kernel/elf_loader","wlan/fw",NULL},
};

static const struct qcom_pdm_domain_data*const sdm845_domains[]={
	&adsp_audio_pd,&adsp_root_pd,&cdsp_root_pd,
	&mpss_root_pd,&mpss_wlan_pd,&slpi_root_pd,&slpi_sensor_pd,NULL,
};
static const struct qcom_pdm_domain_data*const sm8150_domains[]={
	&adsp_audio_pd,&adsp_root_pd,&cdsp_root_pd,
	&mpss_root_pd_gps,&mpss_wlan_pd,NULL,
};
static const struct qcom_pdm_domain_data*const sm8250_domains[]={
	&adsp_audio_pd,&adsp_root_pd,&cdsp_root_pd,
	&slpi_root_pd,&slpi_sensor_pd,NULL,
};
static const struct qcom_pdm_domain_data*const sm8350_domains[]={
	&adsp_audio_pd,&adsp_root_pd_pdr,&adsp_charger_pd,&cdsp_root_pd,
	&mpss_root_pd_gps,&slpi_root_pd,&slpi_sensor_pd,NULL,
};
static const struct qcom_pdm_domain_data*const sm8550_domains[]={
	&adsp_audio_pd,&adsp_root_pd,&adsp_charger_pd,&adsp_sensor_pd,
	&cdsp_root_pd,&mpss_root_pd_gps,NULL,
};
static const struct qcom_pdm_domain_data*const sc7280_domains[]={
	&adsp_audio_pd,&adsp_root_pd_pdr,&adsp_charger_pd,&adsp_sensor_pd,
	&cdsp_root_pd,&mpss_root_pd_gps_pdr,NULL,
};
static const struct qcom_pdm_domain_data*const x1e80100_domains[]={
	&adsp_audio_pd,&adsp_root_pd,&adsp_charger_pd,&adsp_sensor_pd,
	&cdsp_root_pd,NULL,
};

struct qcom_pdm_soc_match{
	const char*compatible;
	const struct qcom_pdm_domain_data*const*domains;
};

static const struct qcom_pdm_soc_match qcom_pdm_soc_table[]={
	{"qcom,sdm845",sdm845_domains},
	{"qcom,sm8150",sm8150_domains},
	{"qcom,sm8250",sm8250_domains},
	{"qcom,sm8350",sm8350_domains},
	{"qcom,sm8450",sm8350_domains},
	{"qcom,sm8550",sm8550_domains},
	{"qcom,sm8650",sm8550_domains},
	{"qcom,sm8750",sm8550_domains},
	{"qcom,qcs8750",sm8550_domains},
	{"qcom,sc7280",sc7280_domains},
	{"qcom,qcm6490",sc7280_domains},
	{"qcom,x1e80100",x1e80100_domains},
};

static qmi_handle*pdm_qmi;
static const struct qcom_pdm_domain_data*const*pdm_domains;

static bool domain_provides_service(const struct qcom_pdm_domain_data*d,const char*svc){
	if(!strcmp(svc,TMS_SERVREG_SERVICE))return true;
	for(size_t i=0;d->services[i];i++)
		if(!strcmp(d->services[i],svc))return true;
	return false;
}

static void pdm_handle_get_domain_list(
	qmi_handle*qmi,const qrtr_address*source,uint16_t txn_id,
	const void*data,size_t len
){
	struct servreg_get_domain_list_req*req;
	struct servreg_get_domain_list_resp*rsp;
	uint32_t offset=0;
	int r;
	req=zalloc(sizeof(*req));
	rsp=zalloc(sizeof(*rsp));
	if(!req||!rsp)goto out;
	if((r=qmi_decode_message(data,len,servreg_get_domain_list_req_ei,req))){
		log_warn("failed to decode get_domain_list req: %s",strerror(r));
		goto out;
	}
	if(req->domain_offset_valid)offset=req->domain_offset;
	rsp->resp.result=QMI_RESULT_SUCCESS_V01;
	rsp->resp.error=QMI_ERR_NONE_V01;
	rsp->db_rev_count_valid=1;
	rsp->db_rev_count=1;
	rsp->total_domains_valid=1;
	rsp->total_domains=0;
	for(size_t i=0;pdm_domains&&pdm_domains[i];i++){
		const struct qcom_pdm_domain_data*d=pdm_domains[i];
		if(!domain_provides_service(d,req->service_name))continue;
		uint32_t idx=rsp->total_domains++;
		if(idx>=offset&&rsp->domain_list_len<SERVREG_DOMAIN_LIST_LENGTH){
			struct servreg_location_entry*e=&rsp->domain_list[rsp->domain_list_len++];
			strlcpy(e->name,d->domain,sizeof(e->name));
			e->instance=d->instance_id;
			rsp->domain_list_valid=1;
		}
	}
	log_debug("service '%s' offset=%u -> %u/%u domains",
		req->service_name,offset,rsp->domain_list_len,rsp->total_domains);
	r=qmi_send_response(
		qmi,source,txn_id,SERVREG_GET_DOMAIN_LIST_REQ,
		SERVREG_GET_DOMAIN_LIST_RESP_MAX_LEN,
		servreg_get_domain_list_resp_ei,rsp
	);
	if(r)log_warn("send get_domain_list resp failed: %s",strerror(r));
out:
	free(req);
	free(rsp);
}

static void pdm_handle_pfr(
	qmi_handle*qmi,const qrtr_address*source,uint16_t txn_id,
	const void*data,size_t len
){
	struct servreg_loc_pfr_req*req=zalloc(sizeof(*req));
	struct servreg_loc_pfr_resp rsp={
		.rsp={.result=QMI_RESULT_SUCCESS_V01,.error=QMI_ERR_NONE_V01},
	};
	int r;
	if(!req)return;
	if(!qmi_decode_message(data,len,servreg_loc_pfr_req_ei,req))
		log_warn("PD failure report for '%s': '%s'",req->service,req->reason);
	r=qmi_send_response(
		qmi,source,txn_id,SERVREG_LOC_PFR_REQ,
		SERVREG_LOC_PFR_RESP_MAX_LEN,servreg_loc_pfr_resp_ei,&rsp
	);
	if(r)log_warn("send pfr resp failed: %s",strerror(r));
	free(req);
}

static void pdm_request(
	qmi_handle*qmi,const qrtr_address*source,uint16_t txn_id,
	unsigned msg_id,const void*data,size_t len,void*priv
){
	(void)priv;
	if(msg_id==SERVREG_GET_DOMAIN_LIST_REQ)
		pdm_handle_get_domain_list(qmi,source,txn_id,data,len);
	else if(msg_id==SERVREG_LOC_PFR_REQ)
		pdm_handle_pfr(qmi,source,txn_id,data,len);
	else
		log_debug("unhandled msg_id=%#x len=%zu from %u:%u",
			msg_id,len,source->node,source->port);
}

bool qcom_pdm_platform_supported(void){
	if(!fdt_virt_address||fdt_check_header(fdt_virt_address))return false;
	for(size_t i=0;i<ARRAY_SIZE(qcom_pdm_soc_table);i++)
		if(fdt_node_check_compatible(fdt_virt_address,0,qcom_pdm_soc_table[i].compatible)==0)
			return true;
	return false;
}

static void qcom_pd_mapper_init(void){
	int r;
	if(!fdt_virt_address||fdt_check_header(fdt_virt_address))return;
	for(size_t i=0;i<ARRAY_SIZE(qcom_pdm_soc_table);i++){
		if(fdt_node_check_compatible(fdt_virt_address,0,qcom_pdm_soc_table[i].compatible)==0){
			pdm_domains=qcom_pdm_soc_table[i].domains;
			break;
		}
	}
	if(!pdm_domains)return;
	if((r=qmi_handle_init(&pdm_qmi,SERVREG_GET_DOMAIN_LIST_RESP_MAX_LEN+sizeof(qmi_header),NULL,NULL))){
		log_warn("qmi_handle_init failed: %s",strerror(r));
		return;
	}
	if((r=qmi_handle_set_request_handler(pdm_qmi,pdm_request,NULL))){
		log_warn("set request handler failed: %s",strerror(r));
		goto fail;
	}
	if((r=qmi_add_server(pdm_qmi,QMI_SERVICE_ID_SERVREG_LOC,
		SERVREG_QMI_VERSION,SERVREG_QMI_INSTANCE))){
		log_warn("add server failed: %s",strerror(r));
		goto fail;
	}
	log_info("Qualcomm Protection Domain mapper registered");
	return;
fail:
	qmi_handle_release(pdm_qmi);
	pdm_qmi=NULL;
}

REGISTER_TASK_INIT(qcom_pd_mapper_init);
