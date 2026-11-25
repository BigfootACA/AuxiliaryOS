/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_QCOM_QMI_LOC_H
#define _KERNEL_QCOM_QMI_LOC_H

#include <kernel/soc/qcom/qmi.h>

#define QMI_LOC_SERVICE_ID 0x10
#define QMI_LOC_IDL_MAJOR 0x02
#define QMI_LOC_IDL_MINOR 0x97
#define QMI_LOC_IDL_TOOL 0x06
/* QRTR advertises the IDL major in its eight-bit service version. */
#define QMI_LOC_SERVICE_VERSION_MAJOR QMI_LOC_IDL_MAJOR
#define QMI_LOC_SERVICE_VERSION_MINOR QMI_LOC_IDL_MINOR
#define QMI_LOC_QRTR_VERSION QMI_LOC_SERVICE_VERSION_MAJOR
/* QMI callers retain both IDL components in the version value. */
#define QMI_LOC_SERVICE_VERSION \
	((uint32_t)QMI_LOC_SERVICE_VERSION_MAJOR | \
	 ((uint32_t)QMI_LOC_SERVICE_VERSION_MINOR << 8))
#define QMI_LOC_IDL_VERSION QMI_LOC_SERVICE_VERSION

#define QMI_LOC_MAX_MSG_LEN 10015
#define QMI_LOC_INFORM_CLIENT_REVISION 0x20
#define QMI_LOC_REGISTER 0x21
#define QMI_LOC_START 0x22
#define QMI_LOC_STOP 0x23
#define QMI_LOC_POSITION 0x24
#define QMI_LOC_SV_INFO 0x25
#define QMI_LOC_NMEA 0x26
#define QMI_LOC_ENGINE 0x2b
#define QMI_LOC_FIX_SESSION 0x2c
#define QMI_LOC_EVENTS 0x187ULL
#define QMI_LOC_MAX_SVS 80
#define QMI_LOC_EXPANDED_MAX_SVS 176
#define QMI_LOC_MAX_CLIENT_ID_STRING_LENGTH 4
#define QMI_LOC_MAX_GNSS_SIGNAL_TYPES 19
#define QMI_LOC_MAX_SV_USED 80
#define QMI_LOC_MAX_ENU 3
#define QMI_LOC_MAX_DGNSS_STATION_IDS 3
#define QMI_LOC_NMEA_MAX 200
#define QMI_LOC_EXPANDED_NMEA_MAX 4095
#define QMI_LOC_POSITION_PAYLOAD_MAX 4096
/* Largest v02.97 message bound supplied by the public service object. */
#define QMI_LOC_RX_SIZE (sizeof(qmi_header) + QMI_LOC_MAX_MSG_LEN)

struct qmi_loc_register_req {
	u64 event_mask;
	u8 client_string_valid;
	char client_string[QMI_LOC_MAX_CLIENT_ID_STRING_LENGTH + 1];
	u8 client_type_valid;
	int32_t client_type;
	u8 enable_position_notification_valid;
	u8 enable_position_notification;
};

struct qmi_loc_revision_req {
	u32 revision;
};

struct qmi_loc_application_id {
	char provider[25];
	char name[33];
	u8 version_valid;
	char version[9];
};

struct qmi_loc_power_mode {
	int32_t mode;
	u32 time_between_measurement;
};

struct qmi_loc_start_req {
	u8 session_id;
	u8 recurrence_valid;
	int32_t recurrence;
	u8 accuracy_valid;
	int32_t accuracy;
	u8 intermediate_report_state_valid;
	int32_t intermediate_report_state;
	u8 interval_ms_valid;
	u32 interval_ms;
	u8 application_id_valid;
	struct qmi_loc_application_id application_id;
	u8 altitude_assumed_config_valid;
	int32_t altitude_assumed_config;
	u8 min_intermediate_interval_valid;
	u32 min_intermediate_interval;
	u8 timeout_ms_valid;
	u32 timeout_ms;
	u8 share_position_valid;
	u8 share_position;
	u8 gnss_only_position_valid;
	u8 gnss_only_position;
	u8 power_mode_valid;
	struct qmi_loc_power_mode power_mode;
	u8 special_request_valid;
	int32_t special_request;
};

struct qmi_loc_dop {
	float pdop, hdop, vdop;
};

struct qmi_loc_gps_time {
	u16 week;
	u32 time_of_week_ms;
};

struct qmi_loc_sensor_usage {
	u32 usage_mask;
	u32 aiding_indicator_mask;
};

struct qmi_loc_extended_dop {
	float pdop, hdop, vdop, gdop, tdop;
};

struct qmi_loc_jammer_indicator {
	int32_t agc_metric_db;
	int32_t bp_metric_db;
};

/* Floating point fields carry native-endian IEEE 754 values. */
struct qmi_loc_position {
	int32_t status;
	u8 session_id;
	u8 latitude_valid;
	double latitude;
	u8 longitude_valid;
	double longitude;
	u8 h_unc_valid;
	float h_unc;
	u8 hor_unc_ellipse_semi_minor_valid;
	float hor_unc_ellipse_semi_minor;
	u8 hor_unc_ellipse_semi_major_valid;
	float hor_unc_ellipse_semi_major;
	u8 hor_unc_ellipse_orient_azimuth_valid;
	float hor_unc_ellipse_orient_azimuth;
	u8 hor_confidence_valid;
	u8 hor_confidence;
	u8 hor_reliability_valid;
	int32_t hor_reliability;
	u8 speed_valid;
	float speed;
	u8 speed_unc_valid;
	float speed_unc;
	u8 altitude_valid;
	float altitude;
	u8 altitude_msl_valid;
	float altitude_msl;
	u8 v_unc_valid;
	float v_unc;
	u8 vert_confidence_valid;
	u8 vert_confidence;
	u8 vert_reliability_valid;
	int32_t vert_reliability;
	u8 speed_vertical_valid;
	float speed_vertical;
	u8 heading_valid;
	float heading;
	u8 heading_unc_valid;
	float heading_unc;
	u8 magnetic_deviation_valid;
	float magnetic_deviation;
	u8 technology_valid;
	u32 technology;
	u8 dop_valid;
	struct qmi_loc_dop dop;
	u8 utc_ms_valid;
	u64 utc_ms;
	u8 leap_seconds_valid;
	u8 leap_seconds;
	u8 gps_time_valid;
	struct qmi_loc_gps_time gps_time;
	u8 time_unc_valid;
	float time_unc;
	u8 time_source_valid;
	int32_t time_source;
	u8 sensor_usage_valid;
	struct qmi_loc_sensor_usage sensor_usage;
	u8 fix_id_valid;
	u32 fix_id;
	u8 sv_used_valid;
	u32 sv_used_count;
	u16 sv_used[QMI_LOC_MAX_SV_USED];
	u8 altitude_assumed_valid;
	u8 altitude_assumed;
	u8 velocity_enu_valid;
	float velocity_enu[QMI_LOC_MAX_ENU];
	u8 velocity_uncertainty_enu_valid;
	float velocity_uncertainty_enu[QMI_LOC_MAX_ENU];
	u8 navigation_solution_valid;
	u64 navigation_solution;
	u8 sensor_subtechnology_valid;
	u32 sensor_subtechnology;
	u8 gnss_only_valid;
	u8 gnss_only;
	u8 extended_dop_valid;
	struct qmi_loc_extended_dop extended_dop;
	u8 dgnss_station_valid;
	u32 dgnss_station_count;
	u16 dgnss_station[QMI_LOC_MAX_DGNSS_STATION_IDS];
	u8 spoof_report_valid;
	u64 spoof_report;
	u8 expanded_sv_used_valid;
	u32 expanded_sv_used_count;
	u16 expanded_sv_used[QMI_LOC_EXPANDED_MAX_SVS];
	u8 sv_used_signal_type_valid;
	u32 sv_used_signal_type_count;
	u64 sv_used_signal_type[QMI_LOC_EXPANDED_MAX_SVS];
	u8 jammer_indicator_valid;
	u32 jammer_indicator_count;
	struct qmi_loc_jammer_indicator jammer_indicator[QMI_LOC_MAX_GNSS_SIGNAL_TYPES];
	u8 dgnss_source_valid;
	int32_t dgnss_source;
	u8 dgnss_source_id_valid;
	u32 dgnss_source_id;
	u8 dgnss_constellation_valid;
	u64 dgnss_constellation;
	u8 dgnss_reference_station_valid;
	u16 dgnss_reference_station;
	u8 dgnss_data_age_valid;
	u32 dgnss_data_age;
	u8 conformity_index_valid;
	float conformity_index;
	u8 system_tick_valid;
	u64 system_tick;
	u8 system_tick_unc_valid;
	float system_tick_unc;
	u8 system_clock_bias_valid;
	float system_clock_bias;
	u8 system_clock_bias_unc_valid;
	float system_clock_bias_unc;
	u8 payload_valid;
	u32 payload_count;
	u8 payload[QMI_LOC_POSITION_PAYLOAD_MAX];
};

struct qmi_loc_sv {
	u32 valid_mask;
	int32_t system;
	u16 id;
	u8 health;
	int32_t status;
	u8 info_mask;
	float elevation;
	float azimuth;
	float snr;
};

struct qmi_loc_expanded_sv {
	struct qmi_loc_sv info;
	u8 glo_frequency;
};

struct qmi_loc_sv_info {
	u8 altitude_assumed;
	u8 list_valid;
	u32 count;
	struct qmi_loc_sv list[QMI_LOC_MAX_SVS];
	u8 expanded_list_valid;
	u32 expanded_count;
	struct qmi_loc_expanded_sv expanded_list[QMI_LOC_EXPANDED_MAX_SVS];
	u8 signal_type_list_valid;
	u32 signal_type_count;
	u64 signal_type_list[QMI_LOC_EXPANDED_MAX_SVS];
	u8 rf_loss_valid;
	u32 rf_loss_count;
	float rf_loss[QMI_LOC_EXPANDED_MAX_SVS];
};

struct qmi_loc_nmea {
	char sentence[QMI_LOC_NMEA_MAX + 1];
	u8 expanded_valid;
	char expanded[QMI_LOC_EXPANDED_NMEA_MAX + 1];
};

struct qmi_loc_fix_session {
	int32_t state;
	u8 session_id_valid;
	u8 session_id;
};

struct qmi_loc_engine {
	int32_t state;
};

struct qmi_loc_stop_req {
	u8 session_id;
};

union qmi_loc_indication {
	struct qmi_loc_position position;
	struct qmi_loc_sv_info sv;
	struct qmi_loc_nmea nmea;
	int32_t engine_state;
	struct qmi_loc_fix_session fix;
};

/* Owner serializes the handle and polls it. Check resp->result after completion. */
/* The instance and node are selected from QRTR service discovery. */
int qmi_loc_connect(qmi_handle *qmi);
int qmi_loc_inform_client_revision(qmi_handle *qmi, qmi_txn *txn,
				   qmi_response_type_v01 *resp,
				   unsigned int timeout);
int qmi_loc_register(qmi_handle *qmi, qmi_txn *txn,
		     qmi_response_type_v01 *resp, unsigned int timeout);
int qmi_loc_register_ex(qmi_handle *qmi, qmi_txn *txn,
			qmi_response_type_v01 *resp,
			const struct qmi_loc_register_req *req,
			unsigned int timeout);
int qmi_loc_start(qmi_handle *qmi, qmi_txn *txn,
		  qmi_response_type_v01 *resp,
		  const struct qmi_loc_start_req *req, unsigned int timeout);
int qmi_loc_stop(qmi_handle *qmi, qmi_txn *txn,
		 qmi_response_type_v01 *resp, u8 session_id,
		 unsigned int timeout);
/* Decode a handle indication into caller-owned storage. Discard it on error. */
int qmi_loc_decode(unsigned int id, const void *data, size_t len,
		   union qmi_loc_indication *out);

#endif
