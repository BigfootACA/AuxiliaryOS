// SPDX-License-Identifier: GPL-2.0-only

#include <errno.h>
#include <endian.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/net/qrtr.h>
#include <kernel/soc/qcom/qmi-loc.h>
#include <kernel/tests/selftest.h>

struct qmi_loc_peer {
	qrtr_endpoint ep;
	u32 port;
	u8 last[256];
	size_t last_len;
	unsigned int requests;
	unsigned int indications;
	unsigned int indication_mask;
};

static int loc_peer_control(struct qmi_loc_peer *p, unsigned int type)
{
	u32 packet[] = {1,
			     type,
			     17,
			     QRTR_PORT_CTRL,
			     0,
			     20,
			     QRTR_LOCAL_NODE,
			     QRTR_PORT_CTRL,
			     type,
			     QMI_LOC_SERVICE_ID,
			     QMI_LOC_QRTR_VERSION,
			     17,
			     42};
	for (unsigned int i = 0; i < ARRAY_SIZE(packet); i++)
		packet[i] = htole32(packet[i]);
	return qrtr_endpoint_post(&p->ep, packet, sizeof(packet));
}

static int loc_peer_xmit(qrtr_endpoint *ep, struct sk_buff *skb)
{
	struct qmi_loc_peer *p = ep->priv;
	const u8 *packet = skb->data;

	if (skb->len >= 32 + sizeof(qmi_header) &&
	    le32toh(((const u32 *)packet)[1]) == QRTR_TYPE_DATA) {
		const u8 *msg = packet + 32;

		p->port = le32toh(((const u32 *)packet)[3]);
		p->last_len = MIN((size_t)skb->len - 32, sizeof(p->last));
		memcpy(p->last, msg, p->last_len);
		p->requests++;
	}
	kfree_skb(skb);
	return 0;
}

static int loc_peer_reply(struct qmi_loc_peer *p, unsigned int id, unsigned int txn)
{
	u8 packet[48] = {0};
	u32 header[] = {1, QRTR_TYPE_DATA, 17, 42, 0, 14, QRTR_LOCAL_NODE, p->port};
	u8 *msg = packet + 32;

	for (unsigned int i = 0; i < ARRAY_SIZE(header); i++)
		header[i] = htole32(header[i]);
	memcpy(packet, header, sizeof(header));
	msg[0] = QMI_RESPONSE;
	msg[1] = txn;
	msg[2] = txn >> 8;
	msg[3] = id;
	msg[4] = id >> 8;
	msg[5] = 7;
	msg[7] = QMI_COMMON_TLV_TYPE + 2;
	msg[8] = 4;
	return qrtr_endpoint_post(&p->ep, packet, sizeof(packet));
}

static int loc_peer_indication(struct qmi_loc_peer *p, const u8 *msg, size_t len)
{
	u8 *packet;
	u32 header[] = {1, QRTR_TYPE_DATA, 17, 42, 0, len, QRTR_LOCAL_NODE, p->port};
	size_t padded = (len + 3) & ~(size_t)3;
	int r;

	if (len > QMI_LOC_RX_SIZE)
		return -EINVAL;
	packet = malloc(32 + padded);
	if (!packet)
		return -ENOMEM;
	for (unsigned int i = 0; i < ARRAY_SIZE(header); i++)
		header[i] = htole32(header[i]);
	memcpy(packet, header, sizeof(header));
	memcpy(packet + 32, msg, len);
	memset(packet + 32 + len, 0, padded - len);
	r = qrtr_endpoint_post(&p->ep, packet, 32 + padded);
	free(packet);
	return r;
}

static size_t loc_qmi_start(u8 *msg, unsigned int id)
{
	memset(msg, 0, 9476);
	msg[0] = QMI_INDICATION;
	msg[3] = id;
	return sizeof(qmi_header);
}

static size_t loc_tlv(u8 *msg, size_t pos, unsigned int type, const void *data, size_t len)
{
	msg[pos++] = type;
	msg[pos++] = len;
	msg[pos++] = len >> 8;
	memcpy(msg + pos, data, len);
	return pos + len;
}

static void loc_qmi_finish(u8 *msg, size_t len)
{
	u16 payload = htole16(len - sizeof(qmi_header));

	memcpy(msg + 5, &payload, sizeof(payload));
}

static int loc_find_tlv(const u8 *msg, size_t len, unsigned int type)
{
	size_t pos = sizeof(qmi_header);

	while (pos + 3 <= len) {
		size_t size = msg[pos + 1] | ((size_t)msg[pos + 2] << 8);

		if (pos + 3 + size > len)
			return 0;
		if (msg[pos] == type)
			return 1;
		pos += 3 + size;
	}
	return 0;
}

static void loc_indication(void *priv, unsigned int id, const void *data, size_t len)
{
	struct qmi_loc_peer *p = priv;
	union qmi_loc_indication *out = malloc(sizeof(*out));

	if (!out || qmi_loc_decode(id, data, len, out)) {
		free(out);
		return;
	}
	if (id == QMI_LOC_POSITION && out->position.latitude_valid && out->position.technology == 1)
		p->indication_mask |= 1;
	if (id == QMI_LOC_SV_INFO && out->sv.list_valid && out->sv.count == QMI_LOC_MAX_SVS)
		p->indication_mask |= 2;
	if (id == QMI_LOC_NMEA && out->nmea.expanded_valid &&
	    strlen(out->nmea.expanded) == QMI_LOC_EXPANDED_NMEA_MAX)
		p->indication_mask |= 4;
	if (id == QMI_LOC_ENGINE && out->engine_state == 1)
		p->indication_mask |= 8;
	if (id == QMI_LOC_FIX_SESSION && out->fix.session_id_valid && out->fix.session_id == 9)
		p->indication_mask |= 16;
	p->indications++;
	free(out);
}

static size_t loc_position(u8 *msg)
{
	u32 status = 0, technology = 1;
	u8 session = 9;
	u64 latitude = 0x3ff0000000000000ULL;
	size_t pos = loc_qmi_start(msg, QMI_LOC_POSITION);

	pos = loc_tlv(msg, pos, 1, &status, sizeof(status));
	pos = loc_tlv(msg, pos, 2, &session, sizeof(session));
	pos = loc_tlv(msg, pos, 0x10, &latitude, sizeof(latitude));
	pos = loc_tlv(msg, pos, 0x23, &technology, sizeof(technology));
	loc_qmi_finish(msg, pos);
	return pos;
}

static size_t loc_sv(u8 *msg, unsigned int count)
{
	u8 altitude = 1;
	u8 *value;
	size_t pos = loc_qmi_start(msg, QMI_LOC_SV_INFO);

	value = malloc(1 + (QMI_LOC_MAX_SVS + 1) * 28);
	if (!value)
		return 0;
	memset(value, 0, 1 + (QMI_LOC_MAX_SVS + 1) * 28);
	value[0] = count;
	for (unsigned int i = 0; i < count; i++) {
		size_t at = 1 + i * 28;
		u32 system = 1, status = 2, elevation = 3, azimuth = 4, snr = 5;
		u16 id = i;

		memcpy(value + at, &system, 4);
		at += 4;
		memcpy(value + at, &system, 4);
		at += 4;
		memcpy(value + at, &id, 2);
		at += 2;
		value[at++] = 1;
		memcpy(value + at, &status, 4);
		at += 4;
		value[at++] = 1;
		memcpy(value + at, &elevation, 4);
		at += 4;
		memcpy(value + at, &azimuth, 4);
		at += 4;
		memcpy(value + at, &snr, 4);
	}
	pos = loc_tlv(msg, pos, 1, &altitude, sizeof(altitude));
	pos = loc_tlv(msg, pos, 0x10, value, 1 + count * 28);
	loc_qmi_finish(msg, pos);
	free(value);
	return pos;
}

static size_t loc_nmea(u8 *msg, size_t sentence_len, size_t expanded_len)
{
	char *sentence = (char *)msg + 5000;
	char *expanded = (char *)msg + 5000 + QMI_LOC_NMEA_MAX + 1;
	size_t pos = loc_qmi_start(msg, QMI_LOC_NMEA);

	memset(sentence, 'N', sentence_len);
	memset(expanded + 2, 'E', expanded_len);
	expanded[0] = expanded_len;
	expanded[1] = expanded_len >> 8;
	pos = loc_tlv(msg, pos, 1, sentence, sentence_len);
	if (expanded_len)
		pos = loc_tlv(msg, pos, 0x10, expanded, expanded_len + 2);
	loc_qmi_finish(msg, pos);
	return pos;
}

/* Public v02.97 expanded NMEA uses a 16-bit length inside TLV 0x10. */
static size_t loc_public_nmea_golden(u8 *msg)
{
	static const u8 expanded[] = {3, 0, 'X', 'Y', 'Z'};
	static const u8 sentence[] = {0};
	size_t pos = loc_qmi_start(msg, QMI_LOC_NMEA);

	pos = loc_tlv(msg, pos, 1, sentence, 0);
	pos = loc_tlv(msg, pos, 0x10, expanded, sizeof(expanded));
	loc_qmi_finish(msg, pos);
	return pos;
}

static size_t loc_public_position_golden(u8 *msg)
{
	u32 status = htole32(0);
	u8 session = 7;
	u64 latitude = htole64(0x3ff0000000000000ULL);
	u32 dop[] = {htole32(0x3f800000), htole32(0x40000000),
		      htole32(0x40400000)};
	u16 station = htole16(0x1234);
	u64 signal_type = htole64(0x1122334455667788ULL);
	u32 jammer_agc = htole32(0xffffff9cU);
	u32 jammer_bp = htole32(0x00000032U);
	u8 sv_used[] = {2, 7, 0, 8, 0};
	u8 dgnss_station[] = {1, 0, 0};
	u8 expanded_sv_used[] = {1, 9, 0};
	u8 sv_used_signal_type[9] = {1};
	u8 jammer_indicator[9] = {1};
	u8 payload[] = {3, 0, 0xaa, 0xbb, 0xcc};
	size_t pos = loc_qmi_start(msg, QMI_LOC_POSITION);

	memcpy(dgnss_station + 1, &station, sizeof(station));
	memcpy(sv_used_signal_type + 1, &signal_type, sizeof(signal_type));
	memcpy(jammer_indicator + 1, &jammer_agc, sizeof(jammer_agc));
	memcpy(jammer_indicator + 5, &jammer_bp, sizeof(jammer_bp));

	pos = loc_tlv(msg, pos, 1, &status, sizeof(status));
	pos = loc_tlv(msg, pos, 2, &session, sizeof(session));
	pos = loc_tlv(msg, pos, 0x10, &latitude, sizeof(latitude));
	pos = loc_tlv(msg, pos, 0x24, dop, sizeof(dop));
	pos = loc_tlv(msg, pos, 0x2c, sv_used, sizeof(sv_used));
	pos = loc_tlv(msg, pos, 0x34, dgnss_station, sizeof(dgnss_station));
	pos = loc_tlv(msg, pos, 0x36, expanded_sv_used, sizeof(expanded_sv_used));
	pos = loc_tlv(msg, pos, 0x37, sv_used_signal_type,
		      sizeof(sv_used_signal_type));
	pos = loc_tlv(msg, pos, 0x38, jammer_indicator,
		      sizeof(jammer_indicator));
	pos = loc_tlv(msg, pos, 0x43, payload, sizeof(payload));
	loc_qmi_finish(msg, pos);
	return pos;
}

static size_t loc_public_sv_golden(u8 *msg)
{
	u8 altitude = 1;
	u8 list[29] = {1};
	u8 expanded[30] = {1};
	u8 signals[9] = {1};
	u8 rf_loss[5] = {1};
	u32 word;
	u16 id;
	size_t pos = loc_qmi_start(msg, QMI_LOC_SV_INFO);

	word = htole32(0x55);
	memcpy(list + 1, &word, sizeof(word));
	word = htole32(2);
	memcpy(list + 5, &word, sizeof(word));
	id = htole16(7);
	memcpy(list + 9, &id, sizeof(id));
	list[11] = 1;
	word = htole32(3);
	memcpy(list + 12, &word, sizeof(word));
	list[16] = 1;
	word = htole32(0x3f800000);
	memcpy(list + 17, &word, sizeof(word));
	word = htole32(0x40000000);
	memcpy(list + 21, &word, sizeof(word));
	word = htole32(0x40400000);
	memcpy(list + 25, &word, sizeof(word));

	word = htole32(0xff);
	memcpy(expanded + 1, &word, sizeof(word));
	word = htole32(1);
	memcpy(expanded + 5, &word, sizeof(word));
	id = htole16(3);
	memcpy(expanded + 9, &id, sizeof(id));
	expanded[11] = 1;
	word = htole32(3);
	memcpy(expanded + 12, &word, sizeof(word));
	expanded[16] = 1;
	word = htole32(0x3f800000);
	memcpy(expanded + 17, &word, sizeof(word));
	memcpy(expanded + 21, &word, sizeof(word));
	memcpy(expanded + 25, &word, sizeof(word));
	expanded[29] = 9;
	{
		u64 signal = htole64(0xdeadbeefULL);

		memcpy(signals + 1, &signal, sizeof(signal));
	}
	pos = loc_tlv(msg, pos, 1, &altitude, sizeof(altitude));
	pos = loc_tlv(msg, pos, 0x10, list, sizeof(list));
	pos = loc_tlv(msg, pos, 0x11, expanded, sizeof(expanded));
	pos = loc_tlv(msg, pos, 0x12, signals, sizeof(signals));
	word = htole32(0x3f000000);
	memcpy(rf_loss + 1, &word, sizeof(word));
	pos = loc_tlv(msg, pos, 0x13, rf_loss, sizeof(rf_loss));
	loc_qmi_finish(msg, pos);
	return pos;
}

static size_t loc_public_sv_count_golden(u8 *msg, unsigned int count)
{
	u8 value = count;
	size_t pos = loc_qmi_start(msg, QMI_LOC_SV_INFO);

	pos = loc_tlv(msg, pos, 1, &(u8){1}, 1);
	pos = loc_tlv(msg, pos, 0x11, &value, sizeof(value));
	loc_qmi_finish(msg, pos);
	return pos;
}

static size_t loc_engine(u8 *msg)
{
	u32 state = 1;
	size_t pos = loc_qmi_start(msg, QMI_LOC_ENGINE);

	pos = loc_tlv(msg, pos, 1, &state, sizeof(state));
	loc_qmi_finish(msg, pos);
	return pos;
}

static size_t loc_fix(u8 *msg)
{
	u32 state = 1;
	u8 session = 9;
	size_t pos = loc_qmi_start(msg, QMI_LOC_FIX_SESSION);

	pos = loc_tlv(msg, pos, 1, &state, sizeof(state));
	pos = loc_tlv(msg, pos, 0x10, &session, sizeof(session));
	loc_qmi_finish(msg, pos);
	return pos;
}

#define CHECK(_expr)                                                                               \
	do {                                                                                       \
		if (!(_expr)) {                                                                    \
			log_error("line %u: %s", __LINE__, #_expr);                                \
			r = EIO;                                                                   \
			goto out_endpoint;                                                                  \
		}                                                                                  \
	} while (0)

static int qmi_loc_selftest(void)
{
	struct qmi_loc_peer peer = {0};
	qmi_handle *qmi = NULL;
	qmi_txn txn = {0};
	qmi_response_type_v01 response = {1, 1};
	struct qmi_loc_register_req reg = {
		.event_mask = QMI_LOC_EVENTS,
		.client_string_valid = 1,
		.client_string = "loc",
		.client_type_valid = 1,
		.client_type = 2,
		.enable_position_notification_valid = 1,
		.enable_position_notification = 1,
	};
	struct qmi_loc_start_req start = {.session_id = 9,
					  .recurrence_valid = 1,
					  .recurrence = 1,
					  .accuracy_valid = 1,
					  .accuracy = 2,
				  .intermediate_report_state_valid = 1,
				  .intermediate_report_state = 1,
					  .interval_ms_valid = 1,
					  .interval_ms = 1000,
				  .application_id_valid = 1,
				  .application_id = {
					  .provider = "provider",
					  .name = "client",
					  .version_valid = 1,
					  .version = "v1",
				  },
				  .altitude_assumed_config_valid = 1,
				  .altitude_assumed_config = 1,
				  .min_intermediate_interval_valid = 1,
				  .min_intermediate_interval = 250,
					  .timeout_ms_valid = 1,
				  .timeout_ms = 5000,
				  .share_position_valid = 1,
				  .share_position = 1,
				  .gnss_only_position_valid = 1,
				  .gnss_only_position = 1,
				  .power_mode_valid = 1,
				  .power_mode = {.mode = 2, .time_between_measurement = 1000},
				  .special_request_valid = 1,
				  .special_request = 1};
	u8 *indication = NULL;
	union qmi_loc_indication *decoded = NULL;
	size_t len;
	int r;

	indication = malloc(9500);
	decoded = malloc(sizeof(*decoded));
	if (!indication || !decoded) {
		r = -ENOMEM;
		goto out_free;
	}
	peer.ep = (qrtr_endpoint){.xmit = loc_peer_xmit, .priv = &peer};
	r = qrtr_endpoint_register(&peer.ep, 17);
	if (r)
		goto out_free;
	r = qmi_handle_init(&qmi, QMI_LOC_RX_SIZE, loc_indication, &peer);
	if (r)
		goto out_endpoint;
	CHECK(!loc_peer_control(&peer, QRTR_TYPE_NEW_SERVER));
	CHECK(!qmi_loc_connect(qmi));
	CHECK(!qmi_loc_inform_client_revision(qmi, &txn, &response, 1000));
	CHECK(peer.last[3] == QMI_LOC_INFORM_CLIENT_REVISION &&
	      peer.last[7] == 1 && peer.last[8] == 4 && peer.last[9] == 0 &&
	      peer.last[10] == QMI_LOC_IDL_MINOR && peer.last[11] == 0 &&
	      peer.last[12] == 0 && peer.last[13] == 0);
	CHECK(!loc_peer_reply(&peer, QMI_LOC_INFORM_CLIENT_REVISION, txn.id));
	CHECK(!qmi_handle_poll(qmi, 0) && !qmi_txn_result(&txn));
	CHECK(!qmi_loc_register(qmi, &txn, &response, 1000));
	CHECK(peer.requests == 2 && peer.last[3] == 0x21 && peer.last[7] == 1);
	CHECK(!loc_peer_reply(&peer, 0x21, txn.id));
	CHECK(!qmi_handle_poll(qmi, 0));
	CHECK(!qmi_txn_result(&txn) && !response.result && !response.error);
	CHECK(!qmi_loc_register_ex(qmi, &txn, &response, &reg, 1000));
	CHECK(peer.last[3] == QMI_LOC_REGISTER &&
	      loc_find_tlv(peer.last, peer.last_len, 0x10) &&
	      loc_find_tlv(peer.last, peer.last_len, 0x11) &&
	      loc_find_tlv(peer.last, peer.last_len, 0x12));
	CHECK(!loc_peer_reply(&peer, QMI_LOC_REGISTER, txn.id));
	CHECK(!qmi_handle_poll(qmi, 0) && !qmi_txn_result(&txn));
	CHECK(!qmi_loc_start(qmi, &txn, &response, &start, 1000));
	CHECK(peer.last[3] == 0x22 && loc_find_tlv(peer.last, peer.last_len, 0x10) &&
	      loc_find_tlv(peer.last, peer.last_len, 0x11) &&
	      loc_find_tlv(peer.last, peer.last_len, 0x12) &&
	      loc_find_tlv(peer.last, peer.last_len, 0x14) &&
	      loc_find_tlv(peer.last, peer.last_len, 0x15) &&
	      loc_find_tlv(peer.last, peer.last_len, 0x16) &&
	      loc_find_tlv(peer.last, peer.last_len, 0x13) &&
	      loc_find_tlv(peer.last, peer.last_len, 0x17) &&
	      loc_find_tlv(peer.last, peer.last_len, 0x18) &&
	      loc_find_tlv(peer.last, peer.last_len, 0x19) &&
	      loc_find_tlv(peer.last, peer.last_len, 0x1a) &&
	      loc_find_tlv(peer.last, peer.last_len, 0x1b));
	CHECK(!loc_peer_reply(&peer, 0x22, txn.id));
	CHECK(!qmi_handle_poll(qmi, 0));
	CHECK(!qmi_txn_result(&txn));
	CHECK(!qmi_loc_stop(qmi, &txn, &response, 9, 1000));
	CHECK(peer.last[3] == 0x23);
	CHECK(!loc_peer_reply(&peer, 0x23, txn.id));
	CHECK(!qmi_handle_poll(qmi, 0));
	CHECK(!qmi_txn_result(&txn));
	CHECK(!loc_peer_indication(&peer, indication, loc_position(indication)));
	CHECK(!loc_peer_indication(&peer, indication, loc_sv(indication, QMI_LOC_MAX_SVS)));
	CHECK(!loc_peer_indication(&peer, indication,
				   loc_nmea(indication, 200, QMI_LOC_EXPANDED_NMEA_MAX)));
	CHECK(!loc_peer_indication(&peer, indication, loc_engine(indication)));
	CHECK(!loc_peer_indication(&peer, indication, loc_fix(indication)));
	CHECK(!qmi_handle_poll(qmi, 0) && peer.indication_mask == 31 && peer.indications == 5);
	len = loc_sv(indication, QMI_LOC_MAX_SVS + 1);
	CHECK(qmi_loc_decode(QMI_LOC_SV_INFO, indication, len, decoded) == EINVAL);
	len = loc_public_sv_count_golden(indication, QMI_LOC_EXPANDED_MAX_SVS + 1);
	CHECK(qmi_loc_decode(QMI_LOC_SV_INFO, indication, len, decoded) == EINVAL);
	len = loc_nmea(indication, 201, 0);
	CHECK(qmi_loc_decode(QMI_LOC_NMEA, indication, len, decoded) == EOVERFLOW);
	len = loc_nmea(indication, 200, QMI_LOC_EXPANDED_NMEA_MAX + 1);
	CHECK(qmi_loc_decode(QMI_LOC_NMEA, indication, len, decoded) == EOVERFLOW);
	/* This vector is independent of the implementation descriptors. */
	len = loc_public_nmea_golden(indication);
	CHECK(!qmi_loc_decode(QMI_LOC_NMEA, indication, len, decoded) &&
	      decoded->nmea.expanded_valid && !strcmp(decoded->nmea.expanded, "XYZ"));
	len = loc_public_position_golden(indication);
	CHECK(!qmi_loc_decode(QMI_LOC_POSITION, indication, len, decoded) &&
	      decoded->position.dop_valid && decoded->position.dop.hdop == 2.0f &&
	      decoded->position.sv_used_valid && decoded->position.sv_used_count == 2 &&
	      decoded->position.dgnss_station_valid &&
	      decoded->position.dgnss_station_count == 1 &&
	      decoded->position.dgnss_station[0] == 0x1234 &&
	      decoded->position.expanded_sv_used_valid &&
	      decoded->position.expanded_sv_used_count == 1 &&
	      decoded->position.sv_used_signal_type_valid &&
	      decoded->position.sv_used_signal_type_count == 1 &&
	      decoded->position.jammer_indicator_valid &&
	      decoded->position.jammer_indicator_count == 1 &&
	      decoded->position.payload_valid && decoded->position.payload_count == 3 &&
	      decoded->position.payload[2] == 0xcc);
	len = loc_public_sv_golden(indication);
	CHECK(!qmi_loc_decode(QMI_LOC_SV_INFO, indication, len, decoded) &&
	      decoded->sv.list_valid && decoded->sv.count == 1 &&
	      decoded->sv.list[0].id == 7 && decoded->sv.list[0].system == 2 &&
	      decoded->sv.expanded_list_valid && decoded->sv.expanded_count == 1 &&
	      decoded->sv.expanded_list[0].glo_frequency == 9 &&
	      decoded->sv.signal_type_list_valid && decoded->sv.signal_type_count == 1 &&
	      decoded->sv.rf_loss_valid && decoded->sv.rf_loss_count == 1);
	r = 0;
out_endpoint:
	qmi_handle_release(qmi);
	qrtr_endpoint_unregister(&peer.ep);
out_free:
	free(decoded);
	free(indication);
	return r;
}

REGISTER_DRIVER_SELFTEST(qmi_loc, "qmi-loc", "QMI LOC descriptor self test", qmi_loc_selftest,
			 SELFTEST_DEFAULT);
