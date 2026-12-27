/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 N2UGS */
/* A Phase 2 (TDMA) site's outbound signal for the host tests: bursts from core/p25p2's own encoder (a clear call, an
 * encrypted one, a control channel's signaling), then the 8 kHz discriminator signal of them. Test only. */
#include <math.h>
#include <string.h>
#include "p25p2/p2_call.h"
#include "p25p2/p2_lcch_crc.h"

enum { P2TA_DIBITS_MAX = 24 * P2_SUPERFRAME_DIBITS, P2TA_PCM_MAX = P2TA_DIBITS_MAX * 4 / 3 };
static uint8_t p2ta_dibits[P2TA_DIBITS_MAX];
static unsigned p2ta_n;			/* dibits built */

/* What of a call says it is encrypted. All of them on: a normal encrypted call */
enum { P2TA_ENC_PTT = 1, P2TA_ENC_SVC = 2, P2TA_ENC_ESS = 4, P2TA_ENC_ALL = 7, P2TA_NO_PTT = 8 };

static void p2ta_isch(unsigned b, unsigned sf, uint8_t duid, const uint8_t *payload, const uint8_t *mask)
{
	uint64_t isch = p2_burst_has_sync(b) ? P2_S_ISCH :
			p2_isch_encode(p2_isch_value((uint8_t)(b & 3u), (uint8_t)(b / 4), false, (uint8_t)(sf & 3u)));

	p2_burst_build(isch, duid, payload, mask, b, p2ta_dibits + p2ta_n);
	p2ta_n += P2_BURST_DIBITS;
}

/* One group call on slot, the other slot idle: a superframe of idle, sfs of the call (its MAC_PTT unless
 * P2TA_NO_PTT: silence there), then its MAC_END_PTT and hang time, three superframes */
static unsigned p2ta_first;		/* the superframe position the call starts at */
static void p2ta_call(uint8_t slot, uint32_t wacn, uint16_t sysid, uint16_t nac, uint16_t tg, uint32_t src, unsigned sfs,
		      unsigned enc)
{
	static const uint8_t mi[9] = { 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0, 0x11 };
	uint8_t mask[P2_MASK_BYTES], payload[P2_PAYLOAD_DIBITS];
	p2_tx tx[2];

	p2_mask(wacn, sysid, nac, mask);
	p2_tx_init(&tx[0], nac);
	p2_tx_init(&tx[1], nac);
	p2ta_n = 0;
	for (unsigned sf = 0; sf < sfs + 4; sf++) {
		if (sf == sfs + 1)
			p2_tx_end(&tx[slot]);
		for (unsigned b = 0; b < P2_SUPERFRAME_BURSTS; b++) {
			unsigned c = p2_burst_channel(b);
			if (sf == 1 && b == p2ta_first) {
				p2_tx_begin(&tx[slot], tg, src);
				if (enc & P2TA_ENC_ESS)
					p2_ess_encode(0x84, 0x1234, mi, tx[slot].ess);
			}
			bool ptt = c == slot && tx[c].state == P2_TX_PTT;

			while (c == slot && tx[c].count < 8 && p2_tx_voice(&tx[c], p2_silence_vcw))
				;
			uint8_t duid = p2_tx_burst(&tx[c], b, payload);
			bool facch = duid == P2_DUID_FACCH_S, mac = facch || duid == P2_DUID_SACCH_S;
			uint8_t pdu[P2_SACCH_BYTES];

			if (c == slot && mac && p2_xcch_decode(facch, payload, pdu) >= 0) {
				p2_mac m;

				p2_mac_parse(pdu, facch ? P2_FACCH_BYTES : P2_SACCH_BYTES, &m);
				if (m.opcode == P2_MAC_PTT && (enc & P2TA_ENC_PTT))
					m.algid = 0x84;
				if (m.user && (enc & P2TA_ENC_SVC))
					m.svc |= P2_SVC_ENCRYPTED;
				p2_mac_build(&m, pdu, facch ? P2_FACCH_BYTES : P2_SACCH_BYTES);
				p2_xcch_encode(facch, pdu, payload);
			}
			if (ptt && (enc & P2TA_NO_PTT))
				memset(payload, 0, sizeof payload);	/* a burst that doesn't decode */
			p2ta_isch(b, sf, duid, payload, mask);
		}
	}
}

static void p2ta_lcch_payload(const uint8_t pdu[P2_LCCH_BYTES], uint8_t payload[P2_PAYLOAD_DIBITS])
{
	uint8_t bits[24] = { 0 }, cw[63] = { 0 };
	uint16_t crc = p2_lcch_crc16(pdu, 164);
	unsigned at = 0;

	memcpy(bits, pdu, P2_LCCH_BYTES);
	bits[20] = (uint8_t)((bits[20] & 0xF0u) | crc >> 12);
	bits[21] = (uint8_t)(crc >> 4);
	bits[22] = (uint8_t)(crc << 4);
	for (unsigned i = 0; i < 180; i++)
		cw[5 + i / 6] |= (uint8_t)(((bits[i / 8] >> (7 - i % 8)) & 1u) << (5 - i % 6));
	p2_rs_encode(cw);
	memset(payload, 0, P2_PAYLOAD_DIBITS);
	for (unsigned p = 1; at < 156; p++)
		if (p != 37 && p != 122) {	/* the DUID's places */
			payload[p] = (uint8_t)((cw[5 + at / 3] >> (4 - 2 * (at % 3))) & 3u);
			at++;
		}
}

/* A control channel: sfs superframes whose bursts carry the n PDUs in turn */
static void p2ta_control(const uint8_t pdu[][P2_LCCH_BYTES], unsigned n, unsigned sfs)
{
	uint8_t payload[P2_PAYLOAD_DIBITS];

	p2ta_n = 0;
	for (unsigned i = 0; i < sfs * P2_SUPERFRAME_BURSTS; i++) {
		p2ta_lcch_payload(pdu[i % n], payload);
		p2ta_isch(i % P2_SUPERFRAME_BURSTS, i / P2_SUPERFRAME_BURSTS, P2_DUID_LCCH, payload, NULL);
	}
}

/* The dibits as samples (raised cosine 0.33, no intersymbol interference at the symbol centers), circular: it can be
 * read as a loop. Returns how many */
static unsigned p2ta_render(int16_t *pcm)
{
	static const int lvl[4] = { 1, 3, -1, -3 };
	unsigned total = p2ta_n * 4 / 3;

	for (unsigned i = 0; i < total; i++) {
		double t = i * 0.75, v = 0;	/* in symbols */
		int k0 = (int)t;

		for (int k = k0 - 10; k <= k0 + 11; k++) {
			double x = t - k, d = 1 - 4 * 0.33 * 0.33 * x * x;
			double s = fabs(x) < 1e-9 ? 1 : sin(M_PI * x) / (M_PI * x);
			double c = fabs(d) < 1e-9 ? M_PI / 4 : cos(M_PI * 0.33 * x) / d;

			v += lvl[p2ta_dibits[(unsigned)(k + (int)p2ta_n) % p2ta_n]] * s * c;
		}
		pcm[i] = (int16_t)lrint(2600 * v);
	}
	return total;
}
