// SPDX-License-Identifier: GPL-2.0-only
#include <errno.h>
#include <endian.h>
#include <string.h>
#include <kernel/soc/qcom/qmi-loc.h>

#define FIELD(t, s, f, k) \
	{ (k), 1, sizeof(((struct s *)0)->f), NO_ARRAY, (t), offsetof(struct s, f), NULL }
#define U8(t, s, f) FIELD(t, s, f, QMI_UNSIGNED_1_BYTE)
#define U16(t, s, f) FIELD(t, s, f, QMI_UNSIGNED_2_BYTE)
#define U32(t, s, f) FIELD(t, s, f, QMI_UNSIGNED_4_BYTE)
#define U64(t, s, f) FIELD(t, s, f, QMI_UNSIGNED_8_BYTE)
#define S32(t, s, f) FIELD(t, s, f, QMI_SIGNED_4_BYTE_ENUM)
#define OPT(t, s, f) FIELD(t, s, f##_valid, QMI_OPT_FLAG)
#define STR(t, s, f) \
	{ QMI_STRING, sizeof(((struct s *)0)->f), 1, NO_ARRAY, (t), offsetof(struct s, f), NULL }
#define STR16(t, s, f) \
	{ QMI_STRING, sizeof(((struct s *)0)->f), 2, NO_ARRAY, (t), offsetof(struct s, f), NULL }
#define AGG(t, s, f, child) \
	{ QMI_STRUCT, 1, sizeof(((struct s *)0)->f), NO_ARRAY, (t), \
	  offsetof(struct s, f), child }
#define END { .data_type = QMI_EOTI }

static const qmi_elem_info application_id_ei[] = {
	STR(0, qmi_loc_application_id, provider),
	STR(0, qmi_loc_application_id, name),
	U8(0, qmi_loc_application_id, version_valid),
	STR(0, qmi_loc_application_id, version),
	END,
};

static const qmi_elem_info power_mode_ei[] = {
	S32(0, qmi_loc_power_mode, mode),
	U32(0, qmi_loc_power_mode, time_between_measurement),
	END,
};

static const qmi_elem_info register_ei[] = {
	U64(1, qmi_loc_register_req, event_mask),
	OPT(0x10, qmi_loc_register_req, client_string),
	STR(0x10, qmi_loc_register_req, client_string),
	OPT(0x11, qmi_loc_register_req, client_type),
	S32(0x11, qmi_loc_register_req, client_type),
	OPT(0x12, qmi_loc_register_req, enable_position_notification),
	U8(0x12, qmi_loc_register_req, enable_position_notification),
	END,
};

static const qmi_elem_info revision_ei[] = {
	U32(1, qmi_loc_revision_req, revision),
	END,
};

static const qmi_elem_info start_ei[] = {
	U8(1, qmi_loc_start_req, session_id),
	OPT(0x10, qmi_loc_start_req, recurrence), S32(0x10, qmi_loc_start_req, recurrence),
	OPT(0x11, qmi_loc_start_req, accuracy), S32(0x11, qmi_loc_start_req, accuracy),
	OPT(0x12, qmi_loc_start_req, intermediate_report_state),
	S32(0x12, qmi_loc_start_req, intermediate_report_state),
	OPT(0x13, qmi_loc_start_req, interval_ms), U32(0x13, qmi_loc_start_req, interval_ms),
	OPT(0x14, qmi_loc_start_req, application_id),
	AGG(0x14, qmi_loc_start_req, application_id, application_id_ei),
	OPT(0x15, qmi_loc_start_req, altitude_assumed_config),
	S32(0x15, qmi_loc_start_req, altitude_assumed_config),
	OPT(0x16, qmi_loc_start_req, min_intermediate_interval),
	U32(0x16, qmi_loc_start_req, min_intermediate_interval),
	OPT(0x17, qmi_loc_start_req, timeout_ms), U32(0x17, qmi_loc_start_req, timeout_ms),
	OPT(0x18, qmi_loc_start_req, share_position), U8(0x18, qmi_loc_start_req, share_position),
	OPT(0x19, qmi_loc_start_req, gnss_only_position),
	U8(0x19, qmi_loc_start_req, gnss_only_position),
	OPT(0x1a, qmi_loc_start_req, power_mode),
	AGG(0x1a, qmi_loc_start_req, power_mode, power_mode_ei),
	OPT(0x1b, qmi_loc_start_req, special_request),
	S32(0x1b, qmi_loc_start_req, special_request),
	END,
};

static const qmi_elem_info stop_ei[] = {
	U8(1, qmi_loc_stop_req, session_id),
	END,
};

static const qmi_elem_info response_ei[] = {
	{ QMI_STRUCT, 1, sizeof(qmi_response_type_v01), NO_ARRAY, 2, 0,
	  qmi_response_type_v01_ei },
	END,
};

static const qmi_elem_info dop_ei[] = {
	U32(0, qmi_loc_dop, pdop),
	U32(0, qmi_loc_dop, hdop),
	U32(0, qmi_loc_dop, vdop),
	END,
};

static const qmi_elem_info gps_time_ei[] = {
	U16(0, qmi_loc_gps_time, week),
	U32(0, qmi_loc_gps_time, time_of_week_ms),
	END,
};

static const qmi_elem_info sensor_usage_ei[] = {
	U32(0, qmi_loc_sensor_usage, usage_mask),
	U32(0, qmi_loc_sensor_usage, aiding_indicator_mask),
	END,
};

static const qmi_elem_info extended_dop_ei[] = {
	U32(0, qmi_loc_extended_dop, pdop),
	U32(0, qmi_loc_extended_dop, hdop),
	U32(0, qmi_loc_extended_dop, vdop),
	U32(0, qmi_loc_extended_dop, gdop),
	U32(0, qmi_loc_extended_dop, tdop),
	END,
};

static const qmi_elem_info jammer_indicator_ei[] = {
	S32(0, qmi_loc_jammer_indicator, agc_metric_db),
	S32(0, qmi_loc_jammer_indicator, bp_metric_db),
	END,
};

static const qmi_elem_info position_ei[] = {
	S32(1, qmi_loc_position, status),
	U8(2, qmi_loc_position, session_id),
	OPT(0x10, qmi_loc_position, latitude), U64(0x10, qmi_loc_position, latitude),
	OPT(0x11, qmi_loc_position, longitude), U64(0x11, qmi_loc_position, longitude),
	OPT(0x12, qmi_loc_position, h_unc), U32(0x12, qmi_loc_position, h_unc),
	OPT(0x13, qmi_loc_position, hor_unc_ellipse_semi_minor),
	U32(0x13, qmi_loc_position, hor_unc_ellipse_semi_minor),
	OPT(0x14, qmi_loc_position, hor_unc_ellipse_semi_major),
	U32(0x14, qmi_loc_position, hor_unc_ellipse_semi_major),
	OPT(0x15, qmi_loc_position, hor_unc_ellipse_orient_azimuth),
	U32(0x15, qmi_loc_position, hor_unc_ellipse_orient_azimuth),
	OPT(0x16, qmi_loc_position, hor_confidence),
	U8(0x16, qmi_loc_position, hor_confidence),
	OPT(0x17, qmi_loc_position, hor_reliability),
	S32(0x17, qmi_loc_position, hor_reliability),
	OPT(0x18, qmi_loc_position, speed), U32(0x18, qmi_loc_position, speed),
	OPT(0x19, qmi_loc_position, speed_unc), U32(0x19, qmi_loc_position, speed_unc),
	OPT(0x1a, qmi_loc_position, altitude), U32(0x1a, qmi_loc_position, altitude),
	OPT(0x1b, qmi_loc_position, altitude_msl), U32(0x1b, qmi_loc_position, altitude_msl),
	OPT(0x1c, qmi_loc_position, v_unc), U32(0x1c, qmi_loc_position, v_unc),
	OPT(0x1d, qmi_loc_position, vert_confidence),
	U8(0x1d, qmi_loc_position, vert_confidence),
	OPT(0x1e, qmi_loc_position, vert_reliability),
	S32(0x1e, qmi_loc_position, vert_reliability),
	OPT(0x1f, qmi_loc_position, speed_vertical),
	U32(0x1f, qmi_loc_position, speed_vertical),
	OPT(0x20, qmi_loc_position, heading), U32(0x20, qmi_loc_position, heading),
	OPT(0x21, qmi_loc_position, heading_unc), U32(0x21, qmi_loc_position, heading_unc),
	OPT(0x22, qmi_loc_position, magnetic_deviation),
	U32(0x22, qmi_loc_position, magnetic_deviation),
	OPT(0x23, qmi_loc_position, technology), U32(0x23, qmi_loc_position, technology),
	OPT(0x24, qmi_loc_position, dop),
	AGG(0x24, qmi_loc_position, dop, dop_ei),
	OPT(0x25, qmi_loc_position, utc_ms), U64(0x25, qmi_loc_position, utc_ms),
	OPT(0x26, qmi_loc_position, leap_seconds), U8(0x26, qmi_loc_position, leap_seconds),
	OPT(0x27, qmi_loc_position, gps_time),
	AGG(0x27, qmi_loc_position, gps_time, gps_time_ei),
	OPT(0x28, qmi_loc_position, time_unc), U32(0x28, qmi_loc_position, time_unc),
	OPT(0x29, qmi_loc_position, time_source), S32(0x29, qmi_loc_position, time_source),
	OPT(0x2a, qmi_loc_position, sensor_usage),
	AGG(0x2a, qmi_loc_position, sensor_usage, sensor_usage_ei),
	OPT(0x2b, qmi_loc_position, fix_id), U32(0x2b, qmi_loc_position, fix_id),
	OPT(0x2c, qmi_loc_position, sv_used),
	{ QMI_DATA_LEN, 1, 1, NO_ARRAY, 0x2c,
	  offsetof(struct qmi_loc_position, sv_used_count), NULL },
	{ QMI_UNSIGNED_2_BYTE, QMI_LOC_MAX_SV_USED, 2, VAR_LEN_ARRAY,
	  0x2c, offsetof(struct qmi_loc_position, sv_used), NULL },
	OPT(0x2d, qmi_loc_position, altitude_assumed),
	U8(0x2d, qmi_loc_position, altitude_assumed),
	OPT(0x2e, qmi_loc_position, velocity_enu),
	{ QMI_UNSIGNED_4_BYTE, QMI_LOC_MAX_ENU, 4, STATIC_ARRAY,
	  0x2e, offsetof(struct qmi_loc_position, velocity_enu), NULL },
	OPT(0x2f, qmi_loc_position, velocity_uncertainty_enu),
	{ QMI_UNSIGNED_4_BYTE, QMI_LOC_MAX_ENU, 4, STATIC_ARRAY,
	  0x2f, offsetof(struct qmi_loc_position, velocity_uncertainty_enu), NULL },
	OPT(0x30, qmi_loc_position, navigation_solution),
	U64(0x30, qmi_loc_position, navigation_solution),
	OPT(0x31, qmi_loc_position, sensor_subtechnology),
	U32(0x31, qmi_loc_position, sensor_subtechnology),
	OPT(0x32, qmi_loc_position, gnss_only), U8(0x32, qmi_loc_position, gnss_only),
	OPT(0x33, qmi_loc_position, extended_dop),
	AGG(0x33, qmi_loc_position, extended_dop, extended_dop_ei),
	OPT(0x34, qmi_loc_position, dgnss_station),
	{ QMI_DATA_LEN, 1, 1, NO_ARRAY, 0x34,
	  offsetof(struct qmi_loc_position, dgnss_station_count), NULL },
	{ QMI_UNSIGNED_2_BYTE, QMI_LOC_MAX_DGNSS_STATION_IDS, 2, VAR_LEN_ARRAY,
	  0x34, offsetof(struct qmi_loc_position, dgnss_station), NULL },
	OPT(0x35, qmi_loc_position, spoof_report), U64(0x35, qmi_loc_position, spoof_report),
	OPT(0x36, qmi_loc_position, expanded_sv_used),
	{ QMI_DATA_LEN, 1, 1, NO_ARRAY, 0x36,
	  offsetof(struct qmi_loc_position, expanded_sv_used_count), NULL },
	{ QMI_UNSIGNED_2_BYTE, QMI_LOC_EXPANDED_MAX_SVS, 2, VAR_LEN_ARRAY,
	  0x36, offsetof(struct qmi_loc_position, expanded_sv_used), NULL },
	OPT(0x37, qmi_loc_position, sv_used_signal_type),
	{ QMI_DATA_LEN, 1, 1, NO_ARRAY, 0x37,
	  offsetof(struct qmi_loc_position, sv_used_signal_type_count), NULL },
	{ QMI_UNSIGNED_8_BYTE, QMI_LOC_EXPANDED_MAX_SVS, 8, VAR_LEN_ARRAY,
	  0x37, offsetof(struct qmi_loc_position, sv_used_signal_type), NULL },
	OPT(0x38, qmi_loc_position, jammer_indicator),
	{ QMI_DATA_LEN, 1, 1, NO_ARRAY, 0x38,
	  offsetof(struct qmi_loc_position, jammer_indicator_count), NULL },
	{ QMI_STRUCT, QMI_LOC_MAX_GNSS_SIGNAL_TYPES,
	  sizeof(struct qmi_loc_jammer_indicator), VAR_LEN_ARRAY, 0x38,
	  offsetof(struct qmi_loc_position, jammer_indicator), jammer_indicator_ei },
	OPT(0x39, qmi_loc_position, dgnss_source), S32(0x39, qmi_loc_position, dgnss_source),
	OPT(0x3a, qmi_loc_position, dgnss_source_id), U32(0x3a, qmi_loc_position, dgnss_source_id),
	OPT(0x3b, qmi_loc_position, dgnss_constellation),
	U64(0x3b, qmi_loc_position, dgnss_constellation),
	OPT(0x3c, qmi_loc_position, dgnss_reference_station),
	U16(0x3c, qmi_loc_position, dgnss_reference_station),
	OPT(0x3d, qmi_loc_position, dgnss_data_age), U32(0x3d, qmi_loc_position, dgnss_data_age),
	OPT(0x3e, qmi_loc_position, conformity_index),
	U32(0x3e, qmi_loc_position, conformity_index),
	OPT(0x3f, qmi_loc_position, system_tick), U64(0x3f, qmi_loc_position, system_tick),
	OPT(0x40, qmi_loc_position, system_tick_unc), U32(0x40, qmi_loc_position, system_tick_unc),
	OPT(0x41, qmi_loc_position, system_clock_bias),
	U32(0x41, qmi_loc_position, system_clock_bias),
	OPT(0x42, qmi_loc_position, system_clock_bias_unc),
	U32(0x42, qmi_loc_position, system_clock_bias_unc),
	OPT(0x43, qmi_loc_position, payload),
	{ QMI_DATA_LEN, 1, 2, NO_ARRAY, 0x43,
	  offsetof(struct qmi_loc_position, payload_count), NULL },
	{ QMI_UNSIGNED_1_BYTE, QMI_LOC_POSITION_PAYLOAD_MAX, 1, VAR_LEN_ARRAY,
	  0x43, offsetof(struct qmi_loc_position, payload), NULL },
	END,
};

static const qmi_elem_info sv_entry_ei[] = {
	U32(0, qmi_loc_sv, valid_mask),
	S32(0, qmi_loc_sv, system),
	U16(0, qmi_loc_sv, id),
	U8(0, qmi_loc_sv, health),
	S32(0, qmi_loc_sv, status),
	U8(0, qmi_loc_sv, info_mask),
	U32(0, qmi_loc_sv, elevation),
	U32(0, qmi_loc_sv, azimuth),
	U32(0, qmi_loc_sv, snr),
	END,
};

static const qmi_elem_info expanded_sv_ei[] = {
	AGG(0, qmi_loc_expanded_sv, info, sv_entry_ei),
	U8(0, qmi_loc_expanded_sv, glo_frequency),
	END,
};

static const qmi_elem_info sv_ei[] = {
	U8(1, qmi_loc_sv_info, altitude_assumed),
	OPT(0x10, qmi_loc_sv_info, list),
	{ QMI_DATA_LEN, 1, 1, NO_ARRAY, 0x10,
	  offsetof(struct qmi_loc_sv_info, count), NULL },
	{ QMI_STRUCT, QMI_LOC_MAX_SVS, sizeof(struct qmi_loc_sv), VAR_LEN_ARRAY,
	  0x10, offsetof(struct qmi_loc_sv_info, list), sv_entry_ei },
	OPT(0x11, qmi_loc_sv_info, expanded_list),
	{ QMI_DATA_LEN, 1, 1, NO_ARRAY, 0x11,
	  offsetof(struct qmi_loc_sv_info, expanded_count), NULL },
	{ QMI_STRUCT, QMI_LOC_EXPANDED_MAX_SVS, sizeof(struct qmi_loc_expanded_sv),
	  VAR_LEN_ARRAY, 0x11, offsetof(struct qmi_loc_sv_info, expanded_list),
	  expanded_sv_ei },
	OPT(0x12, qmi_loc_sv_info, signal_type_list),
	{ QMI_DATA_LEN, 1, 1, NO_ARRAY, 0x12,
	  offsetof(struct qmi_loc_sv_info, signal_type_count), NULL },
	{ QMI_UNSIGNED_8_BYTE, QMI_LOC_EXPANDED_MAX_SVS, 8, VAR_LEN_ARRAY,
	  0x12, offsetof(struct qmi_loc_sv_info, signal_type_list), NULL },
	OPT(0x13, qmi_loc_sv_info, rf_loss),
	{ QMI_DATA_LEN, 1, 1, NO_ARRAY, 0x13,
	  offsetof(struct qmi_loc_sv_info, rf_loss_count), NULL },
	{ QMI_UNSIGNED_4_BYTE, QMI_LOC_EXPANDED_MAX_SVS, 4, VAR_LEN_ARRAY,
	  0x13, offsetof(struct qmi_loc_sv_info, rf_loss), NULL },
	END,
};

static const qmi_elem_info nmea_ei[] = {
	STR(1, qmi_loc_nmea, sentence),
	OPT(0x10, qmi_loc_nmea, expanded),
	STR16(0x10, qmi_loc_nmea, expanded),
	END,
};

static const qmi_elem_info engine_ei[] = {
	S32(1, qmi_loc_engine, state),
	END,
};

static const qmi_elem_info fix_ei[] = {
	S32(1, qmi_loc_fix_session, state),
	OPT(0x10, qmi_loc_fix_session, session_id),
	U8(0x10, qmi_loc_fix_session, session_id),
	END,
};

int qmi_loc_connect(qmi_handle *qmi)
{
	return qmi_connect_service(qmi, QMI_LOC_SERVICE_ID, QMI_LOC_SERVICE_VERSION, 0,
				   QRTR_NODE_BCAST);
}

int qmi_loc_decode(unsigned int id, const void *data, size_t len,
		   union qmi_loc_indication *out)
{
	const qmi_elem_info *ei;
	qmi_header hdr;

	if (!data || !out || len < sizeof(hdr))
		return EINVAL;
	memset(out, 0, sizeof(*out));
	memcpy(&hdr, data, sizeof(hdr));
	if (hdr.type != QMI_INDICATION || le16toh(hdr.msg_id) != id)
		return EBADMSG;
	switch (id) {
	case QMI_LOC_POSITION:
		ei = position_ei;
		break;
	case QMI_LOC_SV_INFO:
		ei = sv_ei;
		break;
	case QMI_LOC_NMEA:
		ei = nmea_ei;
		break;
	case QMI_LOC_ENGINE:
		ei = engine_ei;
		break;
	case QMI_LOC_FIX_SESSION:
		ei = fix_ei;
		break;
	default:
		return EOPNOTSUPP;
	}
	return qmi_decode_message(data, len, ei, out);
}

static int loc_request(qmi_handle *qmi, qmi_txn *txn,
		       qmi_response_type_v01 *resp, unsigned int timeout,
		       unsigned int id, size_t max_len,
		       const qmi_elem_info *ei, const void *request)
{
	int r;

	if (!request || !timeout)
		return EINVAL;
	r = qmi_txn_init(qmi, txn, response_ei, resp);
	if (r)
		return r;
	r = qmi_send_request(qmi, txn, id, max_len, ei, request, timeout);
	if (r)
		qmi_txn_cancel(txn);
	return r;
}

int qmi_loc_inform_client_revision(qmi_handle *qmi, qmi_txn *txn,
				   qmi_response_type_v01 *resp,
				   unsigned int timeout)
{
	struct qmi_loc_revision_req req = {
		.revision = QMI_LOC_IDL_MINOR,
	};

	return loc_request(qmi, txn, resp, timeout,
			   QMI_LOC_INFORM_CLIENT_REVISION, 7,
			   revision_ei, &req);
}

int qmi_loc_register_ex(qmi_handle *qmi, qmi_txn *txn,
			qmi_response_type_v01 *resp,
			const struct qmi_loc_register_req *req,
			unsigned int timeout)
{
	if (!req)
		return EINVAL;
	return loc_request(qmi, txn, resp, timeout, QMI_LOC_REGISTER, 29,
			   register_ei, req);
}

int qmi_loc_register(qmi_handle *qmi, qmi_txn *txn,
		     qmi_response_type_v01 *resp, unsigned int timeout)
{
	struct qmi_loc_register_req req = { .event_mask = QMI_LOC_EVENTS };

	return qmi_loc_register_ex(qmi, txn, resp, &req, timeout);
}

int qmi_loc_start(qmi_handle *qmi, qmi_txn *txn,
		  qmi_response_type_v01 *resp,
		  const struct qmi_loc_start_req *req, unsigned int timeout)
{
	return loc_request(qmi, txn, resp, timeout, QMI_LOC_START, 150,
			   start_ei, req);
}

int qmi_loc_stop(qmi_handle *qmi, qmi_txn *txn,
		 qmi_response_type_v01 *resp, u8 session_id,
		 unsigned int timeout)
{
	struct qmi_loc_stop_req req = { .session_id = session_id };

	return loc_request(qmi, txn, resp, timeout, QMI_LOC_STOP, 4,
			   stop_ei, &req);
}
