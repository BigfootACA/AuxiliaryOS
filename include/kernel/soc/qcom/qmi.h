/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_QCOM_QMI_H
#define _KERNEL_QCOM_QMI_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/net/qrtr.h>

#define QMI_REQUEST 0
#define QMI_RESPONSE 2
#define QMI_INDICATION 4
#define QMI_COMMON_TLV_TYPE 0
#define QMI_SERVICE_ID_RMTFS 14U
#define QMI_SERVICE_ID_SERVREG_LOC 0x40U
#define QMI_SERVICE_ID_SERVREG_NOTIF 0x42U
#define QMI_SERVICE_ID_WLFW 0x45
#define QMI_RESULT_SUCCESS_V01 0
#define QMI_RESULT_FAILURE_V01 1
#define QMI_ERR_NONE_V01 0
#define QMI_ERR_NOT_SUPPORTED_V01 94
#define QMI_SERVICE_VERSION_MAJOR(version) ((uint32_t)(version) & 0xffU)

typedef struct qmi_header{
	uint8_t type;
	uint16_t txn_id;
	uint16_t msg_id;
	uint16_t msg_len;
}__attribute__((packed)) qmi_header;

typedef enum qmi_elem_type{
	QMI_EOTI,
	QMI_OPT_FLAG,
	QMI_DATA_LEN,
	QMI_UNSIGNED_1_BYTE,
	QMI_UNSIGNED_2_BYTE,
	QMI_UNSIGNED_4_BYTE,
	QMI_UNSIGNED_8_BYTE,
	QMI_SIGNED_2_BYTE_ENUM,
	QMI_SIGNED_4_BYTE_ENUM,
	QMI_STRUCT,
	QMI_STRING,
}qmi_elem_type;

typedef enum qmi_array_type{
	NO_ARRAY,
	STATIC_ARRAY,
	VAR_LEN_ARRAY,
}qmi_array_type;

typedef struct qmi_elem_info{
	qmi_elem_type data_type;
	uint32_t elem_len;
	uint32_t elem_size;
	qmi_array_type array_type;
	uint8_t tlv_type;
	uint32_t offset;
	const struct qmi_elem_info*ei_array;
}qmi_elem_info;

typedef struct qmi_response_type_v01{
	uint16_t result;
	uint16_t error;
}qmi_response_type_v01;

extern const qmi_elem_info qmi_response_type_v01_ei[];
/* len is payload capacity on entry and complete message size on success. */
extern int qmi_encode_message(
	void**out,int type,unsigned msg_id,size_t*len,unsigned txn_id,
	const qmi_elem_info*ei,const void*c_struct
);
/* Descriptors are trusted; callers size/zero the object and discard it on error. */
extern int qmi_decode_message(
	const void*buf,size_t len,const qmi_elem_info*ei,void*c_struct
);

typedef struct qmi_handle qmi_handle;
typedef struct qmi_txn{
	qmi_handle*handle;
	struct qmi_txn*next;
	const qmi_elem_info*ei;
	void*response;
	void*request;
	size_t request_len;
	uint64_t deadline;
	uint16_t id,msg_id;
	int result;
	bool sent,complete;
}qmi_txn;

typedef void(*qmi_indication_fn)(void*priv,unsigned msg_id,const void*data,size_t len);
typedef qrtr_node_down_fn qmi_peer_down_fn;
typedef void(*qmi_request_fn)(
	qmi_handle*qmi,const qrtr_address*source,uint16_t txn_id,
	unsigned msg_id,const void*data,size_t len,void*priv
);

/* One caller serializes lifecycle, transactions and poll; QRTR RX only queues.
 * Indication data is borrowed and valid only during its callback. Response
 * storage and transactions live until completion or cancellation. */
extern int qmi_handle_init(qmi_handle**out,size_t max_msg_len,qmi_indication_fn indication,void*priv);
extern void qmi_handle_release(qmi_handle*qmi);
extern int qmi_handle_set_peer_down(qmi_handle*qmi,qmi_peer_down_fn callback,void*priv);
/* Zero version/instance are wildcards; a selection must be unique.
 * node == QRTR_NODE_BCAST accepts a unique service on any node. */
extern int qmi_connect_service(qmi_handle*qmi,uint32_t service,uint32_t version,uint32_t instance,uint32_t node);
/* Retain one lookup and discover/reconnect from poll, including late arrivals. */
extern int qmi_add_lookup(qmi_handle*qmi,uint32_t service,uint32_t version,uint32_t instance,uint32_t node);
extern int qmi_get_service(qmi_handle*qmi,qrtr_service*out);
extern int qmi_txn_init(qmi_handle*qmi,qmi_txn*txn,const qmi_elem_info*ei,void*response);
/* QRTR backpressure queues the request for poll, bounded by timeout_ms. */
extern int qmi_send_request(qmi_handle*qmi,qmi_txn*txn,unsigned msg_id,size_t max_len,
	const qmi_elem_info*ei,const void*request,unsigned timeout_ms);
extern void qmi_txn_cancel(qmi_txn*txn);
extern int qmi_txn_result(const qmi_txn*txn);
/* Delivers indications and completes responses/timeouts; does not block. */
extern int qmi_handle_poll(qmi_handle*qmi,uint64_t now);
extern int qmi_handle_set_request_handler(qmi_handle*qmi,qmi_request_fn handler,void*priv);
extern int qmi_add_server(qmi_handle*qmi,uint32_t service,uint32_t version,uint32_t instance);
extern int qmi_send_response(
	qmi_handle*qmi,const qrtr_address*dest,uint16_t txn_id,unsigned msg_id,
	size_t max_len,const qmi_elem_info*ei,const void*response
);

#endif
