/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 lyra XE1POC (changes) */
#ifdef P2_TEST_TAP
#include "hal_baseband.h"
#include "p2_selftest_wave.inc"
#include "p2_end_tail.inc"
#include "p2_test_air.inc"

enum { P2_END_AT_MS = (sizeof p2_fixture - sizeof p2_end_tail) / 8u };
_Static_assert(P2_END_AT_MS * 8u + sizeof p2_end_tail == sizeof p2_fixture, "Phase 2 fixture tail");

static uint32_t p2_test_start_ms, p2_test_pos;
static uint32_t p2_test_offset_ms, p2_test_delay_ms;
static bool p2_test_receiving, p2_test_silent, p2_test_sync_fade;
static bool p2_test_tick_during_read, p2_test_step;
static unsigned p2_test_busy;
static uint32_t p2_test_last_read_ms;

// N2UGS: any other signal than the fixture (p2_test_play): what is heard on hz, read in a loop. On another frequency
// the tap hears nothing (zeros), as a receiver on an empty channel
static struct { const int16_t *pcm; unsigned n; uint32_t hz; } p2_test_play[2];
// The modem has one owner: the tap can't start under an open air session, nor the session under the tap (air_open)
static bool p2_test_halves;	// samples come 32 ms at a time, as out of the HR_C7000's copy
static unsigned p2_test_conflicts, p2_test_starts, p2_test_stops, p2_test_timed_reads, p2_test_plain_reads;

static bool p2_test_start(void)
{
	if (fair[0].open || p2_test_receiving) {
		p2_test_conflicts++;
		return false;
	}
	if (p2_test_busy) {
		p2_test_busy--;
		return false;
	}
	p2_test_starts++;
	p2_test_start_ms = now + p2_test_delay_ms;
	p2_test_pos = p2_test_offset_ms * 8u;
	p2_test_receiving = true;
	return true;
}

static void p2_test_stop(void) { p2_test_receiving = false; p2_test_stops++; }
static uint32_t p2_test_now_us(void) { return now * 1000u; }
static uint32_t p2_test_sample_us(void)
{
	return p2_test_start_ms * 1000u + (p2_test_pos - p2_test_offset_ms * 8u) * 125u;
}

static uint16_t p2_test_take(int16_t *pcm, uint16_t max)
{
	if (p2_test_silent || (int32_t)(now - p2_test_start_ms) < 0)
		return 0;
	uint32_t available = (now - p2_test_start_ms + p2_test_offset_ms) * 8u;
	if (p2_test_halves)
		available -= available % 256u;
	if (p2_test_play[0].pcm != NULL || p2_test_play[1].pcm != NULL) {
		uint16_t k = 0;
		for (; p2_test_receiving && p2_test_pos < available && k < max; p2_test_pos++, k++) {
			pcm[k] = 0;
			for (unsigned i = 0; i < 2; i++)
				if (p2_test_play[i].pcm != NULL && hw.rx_hz == p2_test_play[i].hz)
					pcm[k] = p2_test_play[i].pcm[p2_test_pos % p2_test_play[i].n];
		}
		return k;
	}
	if (available > sizeof p2_fixture)
		available = sizeof p2_fixture;
	uint16_t n = 0;
	while (p2_test_receiving && p2_test_pos < available && n < max) {
		unsigned pos = p2_test_pos++;
		int8_t sample = pos < P2_END_AT_MS * 8u ? p2_fixture[pos] : p2_end_tail[pos - P2_END_AT_MS * 8u];
		// The 8 kHz fixture starts at S-ISCH. Fade the first header of each
		// 120 ms pair, leaving the second header and the voice payload intact.
		if (p2_test_sync_fade && pos < P2_END_AT_MS * 8u && pos % 960u < 30u)
			sample = 0;
		// Receiver settles after initial sync. The rest of the call has lower gain and a delayed copy.
		if (p2_test_step && pos && pos < P2_END_AT_MS * 8u)
			pcm[n++] = sample * (pos >= 960u ? 128 : 256) + 80 * p2_fixture[pos - 1];
		else
			pcm[n++] = (int16_t)sample * 256;
	}
	if (n)
		p2_test_last_read_ms = now;
	return n;
}

static uint16_t p2_test_read(int16_t *pcm, uint16_t max)
{
	p2_test_plain_reads++;
	return p2_test_take(pcm, max);
}

// N2UGS: the read that gives its first sample's time with it
static uint16_t p2_test_read_timed(int16_t *pcm, uint16_t max, uint32_t *first_us)
{
	p2_test_timed_reads++;
	*first_us = p2_test_sample_us();
	return p2_test_take(pcm, max);
}

static hal_baseband_t p2_test_tap = {
	.rx_rate_hz = 8000, .rx_channels = 1,
	.rx_start = p2_test_start, .rx_read = p2_test_read, .rx_stop = p2_test_stop,
	.now_us = p2_test_now_us, .rx_time_us = p2_test_sample_us,
};
#else
static void test_p25_tdma_receive_case(uint32_t offset_ms, uint32_t delay_ms, uint32_t minimum_frames)
{
	p2_test_offset_ms = offset_ms;
	p2_test_delay_ms = delay_ms;
	const radio_p25_view_t *v = &sm.view.p25;
	ambe_voice_stats_t before, after;
	const uint16_t sysid = 0x3A5, tg = 1234;

	setup_codeplug_p25();
	add(3, "P25T sys", TS_CC1, RADIO_MODE_DMR, true, 2);
	chans[3].kind = CODEPLUG_KIND_P25_TRUNK;
	memset(&stored_trunk, 0, sizeof stored_trunk);
	stored_trunk.sys = (p25_tsys_t){ .wacn = TS_WACN, .sysid = sysid, .cc_nac = P25_NAC_ANY };
	stored_trunk.ctl_count = 1;
	stored_trunk.ctl[0] = (p25_ctl_t){ .chan = 0x1001, .rx_hz = TS_CC1 };
	stored_trunk.iden_set = 1u << 3;
	stored_trunk.iden[3] = (p25_iden_t){
		.base_hz = TS_BASE, .spacing_hz = 12500, .type = P25_IDEN_TDMA, .slots = 2,
	};
	stored_trunk.listen_only = stored_trunk.follow_all = true;
	memset(&site, 0, sizeof site);
	site.cc_hz = TS_CC1;
	site.voice_hz = TS_VOICE;
	site.sysid = sysid;
	site.on = true;
	start();
	aud.feed = true;
	req(RREQ_ZONE_POS, 2);
	run(1500);
	CHECK(v->trunk == RADIO_P25_TRUNK_CONTROL && !v->phase2);
	CHECK(v->tuned_hz == TS_CC1 && v->heard_nac == TS_NAC);

	ambeVoiceGetStats(&before);
	p2_test_last_read_ms = now - 1u;
	p2_test_tick_during_read = true;
	hw.st.rssi_dbm = -105;
	site.grant_tg = tg;
	site.grant_ch = 0x3014;
	for (unsigned i = 0; i < 60 && !p2_test_receiving; i++)
		run(5);
	CHECK(hw.rx_hz == TS_VOICE && p2_test_receiving);
	CHECK(v->tuned_hz == TS_VOICE && v->heard_nac == TS_NAC);
	site.grant_tg = 0;
	if (offset_ms) {
		// Early lock still has to wait for a complete clear ESS.
		run(620);
		CHECK(p2_test_receiving && v->trunk == RADIO_P25_TRUNK_VOICE && hw.rx_hz == TS_VOICE);
		CHECK(!(v->flags & RADIO_P25_PLAYED));
		run(140);
		CHECK(v->phase2 && (v->flags & RADIO_P25_PLAYED));
		run(440);
	} else {
		run(1200);
	}
	CHECK(v->phase2 && sm.view.state == RS_RX && v->dst == tg && (v->flags & RADIO_P25_PLAYED));
	CHECK(v->nac == TS_NAC && v->heard_nac == TS_NAC && v->tuned_hz == TS_VOICE);
	run(p2_test_start_ms + P2_END_AT_MS - offset_ms + 235u - now);
	CHECK(p2_test_receiving && v->trunk == RADIO_P25_TRUNK_VOICE && hw.rx_hz == TS_VOICE);
	run(165);
	ambeVoiceGetStats(&after);
	CHECK(after.rx_frames - before.rx_frames >= minimum_frames);
	CHECK(p2_test_conflicts == 0 && fair[0].open);		// N2UGS: the modem changed hands in order
	CHECK(!v->phase2 && !p2_test_receiving && v->trunk == RADIO_P25_TRUNK_CONTROL && hw.rx_hz == TS_CC1);
	CHECK(v->tuned_hz == TS_CC1 && v->heard_nac == TS_NAC);
	CHECK(hw.tx_calls == 0);
	p2_test_tick_during_read = false;
	req(RREQ_ZONE_POS, 0);
	site.on = false;
}

static void test_p25_tdma_receive(void)
{
	test_p25_tdma_receive_case(0, 0, 70);
	// A busy PCM provider at grant time must not lose the entire clear call.
	p2_test_busy = 2;
	test_p25_tdma_receive_case(0, 0, 70);
	CHECK(p2_test_busy == 0);
	// Join an active call after its PTT headers, allowing for receiver capture startup.
	// Its checked group metadata must keep the grant while encryption sync is collected.
	test_p25_tdma_receive_case(479, 120, 5);
	p2_test_sync_fade = true;
	test_p25_tdma_receive_case(0, 0, 70);
	p2_test_sync_fade = false;
	p2_test_busy = 2;
	p2_test_step = true;
	test_p25_tdma_receive_case(0, 0, 60);
	p2_test_step = false;
	p2_test_offset_ms = p2_test_delay_ms = 0;
}

#include "test_tdma_radio.inc"
#endif
