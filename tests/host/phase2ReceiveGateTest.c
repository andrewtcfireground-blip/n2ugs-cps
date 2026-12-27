// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 lyra XE1POC
// Exercise the radio's actual Phase 2 receive callbacks without a physical modem or speaker.
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "hal_time.h"
#include "air/air_session.h"
#include "dmr/ambe/ambeVoice.h"
#include "p25/p25_follow.h"
#include "p25p2/p2_pcm.h"

#include "p2_selftest_wave.inc"
#include "p2_test_air.inc"
static unsigned checks, failures, audio_frames;
static uint8_t received[100][P2_VCW_BYTES];
static uint32_t clock_ms;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

uint32_t hal_millis(void) { return clock_ms; }
static unsigned busy_attempts;
static bool capture_start(void)
{
	if (!busy_attempts)
		return true;
	busy_attempts--;
	return false;
}
static void capture_stop(void) {}
// N2UGS: samples for phase2_poll itself (test_timed_read, test_encrypted_air); none by default
static const int16_t *cap_pcm;
static unsigned cap_n, cap_at, cap_plain_reads, cap_timed_reads;
static uint32_t cap_epoch_us, cap_skew_us;	// what rx_time_us is off by: a block landed between the two calls
static uint32_t cap_us(void) { return cap_epoch_us + cap_at * 125u; }
static uint16_t cap_take(int16_t *pcm, uint16_t size)
{
	uint16_t n = 0;
	while (cap_pcm != NULL && n < size && cap_at < cap_n && (int32_t)(clock_ms * 1000u - cap_us()) >= 0)
		pcm[n++] = cap_pcm[cap_at++];
	return n;
}
static uint16_t capture_read(int16_t *pcm, uint16_t size) { cap_plain_reads++; return cap_take(pcm, size); }
static uint16_t capture_read_timed(int16_t *pcm, uint16_t size, uint32_t *first_us)
{
	cap_timed_reads++;
	*first_us = cap_us();
	return cap_take(pcm, size);
}
static uint32_t capture_time(void) { return cap_pcm != NULL ? cap_us() + cap_skew_us : clock_ms * 1000u; }
static hal_baseband_t capture = {
	.rx_rate_hz = 8000, .rx_channels = 1,
	.rx_start = capture_start, .rx_stop = capture_stop, .rx_read = capture_read,
	.rx_time_us = capture_time,
};
const board_t board = { .baseband = &capture };

static void audio_begin(const dmr_caller_t *caller, void *ctx) { (void)caller; (void)ctx; }
static void audio_frame(const uint8_t *frame, void *ctx)
{
	(void)ctx;
	if (audio_frames < 100)
		memcpy(received[audio_frames], frame, P2_VCW_BYTES);
	audio_frames++;
}
static void audio_end(void *ctx) { (void)ctx; }
static const dmr_voice_sink_t audio_sink = {
	.begin = audio_begin, .frame = audio_frame, .end = audio_end,
};
const dmr_voice_sink_t *ambeVoiceSink(void) { return &audio_sink; }
void ambeVoiceStop(void) {}

#include "radio/phase2_radio.inc"

static p25_follow_cfg_t cfg;

static void begin(p25_follow_t *f, uint8_t slot)
{
	phase2_stop();
	memset(&phase2, 0, sizeof phase2);
	memset(f, 0, sizeof *f);
	f->cfg = &cfg;
	f->view.state = P25_FOLLOW_VOICE;
	f->view.voice_tdma = true;
	f->view.voice_slot = slot;
	f->view.tg = 1234;
	f->view.wacn = 0xBEE00;
	f->view.sysid = 0x3A5;
	f->view.nac = 0x293;
	f->t_good = 100;
	clock_ms = 200;
	audio_frames = 0;
	phase2_start(f, false);
	phase2_poll();
}

static void test_active(uint8_t slot)
{
	static const struct {
		uint16_t group;
		uint8_t service;
		bool encrypted, other_encrypted, accepted;
	} cases[] = {
		{ 1234, 0, false, false, true },
		{ 1235, 0, false, false, false },
		{ 1234, P2_SVC_ENCRYPTED, false, false, false },
		{ 1234, 0, true, false, false },
		{ 1234, 0, false, true, true },
	};
	for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
		p25_follow_t f;
		begin(&f, slot);
		phase2.pcm.rx.ch[slot].encrypted = cases[i].encrypted;
		phase2.pcm.rx.ch[slot].ess_valid = cases[i].encrypted;
		phase2.pcm.rx.ch[slot ^ 1u].encrypted = cases[i].other_encrypted;
		p2_mac mac = {
			.opcode = P2_MAC_ACTIVE, .user = true, .user_group = cases[i].group,
			.user_source = 4321, .svc = cases[i].service,
		};
		phase2_mac(&f, slot, &mac);
		// N2UGS: an encrypted call of our group is held, muted (its receiver time refreshed), as a Phase 1 one is
		bool held = !cases[i].accepted && cases[i].group == f.view.tg;
		CHECK(f.t_good == (cases[i].accepted || held ? clock_ms : 100u));
		CHECK(f.view.enc == held);
		CHECK(held || f.tdma_heard == cases[i].accepted);	// (held: the follower may count it as heard)
		CHECK(!phase2.playing && !audio_frames);
		// Even accepted metadata does not open the speaker before a complete clear ESS.
		phase2_frame(&f, slot, p2_silence_vcw, cases[i].encrypted);
		CHECK(!audio_frames);
		phase2.pcm.rx.ch[slot].ess_valid = true;
		phase2_frame(&f, slot, p2_silence_vcw, cases[i].encrypted);
		CHECK(audio_frames == (cases[i].accepted ? 1u : 0u));
	}
}

// N2UGS: a signaling burst in the voice's place that fails its check may have begun another, encrypted, call: quiet until
// a fresh encryption sync says clear
static void test_doubt(uint8_t slot)
{
	p25_follow_t f;
	begin(&f, slot);
	p2_mac mac = { .opcode = P2_MAC_PTT, .source = 4321, .group = 1234, .algid = P2_ALGID_CLEAR };
	phase2_mac(&f, slot, &mac);
	phase2_frame(&f, slot, p2_silence_vcw, false);
	CHECK(audio_frames == 1 && phase2.playing);
	phase2.pcm.rx.mac_bad++;	// a slow channel burst beside the voice: not in its place, nothing in doubt
	phase2_frame(&f, slot, p2_silence_vcw, false);
	CHECK(audio_frames == 2);
	phase2.pcm.rx.facch_bad++;
	phase2_frame(&f, slot, p2_silence_vcw, false);
	phase2_frame(&f, slot, p2_silence_vcw, false);
	CHECK(audio_frames == 2 && !phase2.playing);
	phase2.pcm.rx.ch[slot].ess_valid = true;	// the sync, whole again: clear
	phase2_frame(&f, slot, p2_silence_vcw, false);
	CHECK(audio_frames == 3 && phase2.playing);
	phase2.pcm.rx.facch_bad++;
	phase2_frame(&f, slot, p2_silence_vcw, false);
	phase2_frame(&f, slot, p2_silence_vcw, true);	// ... or encrypted
	phase2_frame(&f, slot, p2_silence_vcw, true);
	CHECK(audio_frames == 3 && !phase2.playing && f.view.enc);
	// A PTT that was read says what follows, bad ones before it or not
	phase2.pcm.rx.facch_bad++;
	phase2_mac(&f, slot, &mac);
	phase2_frame(&f, slot, p2_silence_vcw, false);
	CHECK(audio_frames == 4);
}

// Late entry: the first sync is read whole, then the call's end and the next call's PTT are lost before a voice frame
// opened the audio. That sync was the old call's: the next one decides.
static void test_doubt_entry(uint8_t slot)
{
	p25_follow_t f;
	begin(&f, slot);
	p2_mac mac = { .opcode = P2_MAC_ACTIVE, .user = true, .user_group = 1234, .user_source = 4321, .svc = 4 };
	phase2_mac(&f, slot, &mac);
	CHECK(phase2.group_seen && !phase2.clear);
	phase2.pcm.rx.ch[slot].ess_valid = true;
	phase2.pcm.rx.facch_bad++;
	phase2_frame(&f, slot, p2_silence_vcw, false);
	phase2_frame(&f, slot, p2_silence_vcw, false);
	CHECK(audio_frames == 0 && !phase2.playing);
	phase2.pcm.rx.ch[slot].ess_valid = true;	// the next sync: clear
	phase2_frame(&f, slot, p2_silence_vcw, false);
	CHECK(audio_frames == 1 && phase2.playing);
}

static void test_ptt(uint8_t slot)
{
	for (unsigned i = 0; i < 3; i++) {
		p25_follow_t f;
		begin(&f, slot);
		p2_mac mac = {
			.opcode = P2_MAC_PTT, .source = 4321,
			.group = i == 1 ? 1235 : 1234,
			.algid = i == 2 ? 0x84 : P2_ALGID_CLEAR,
		};
		phase2_mac(&f, slot, &mac);
		CHECK(f.t_good == (i != 1 ? clock_ms : 100u) && f.view.enc == (i == 2));	// N2UGS: encrypted: held
		CHECK(!audio_frames);
		phase2_frame(&f, slot, p2_silence_vcw, i == 2);
		CHECK(audio_frames == (i == 0 ? 1u : 0u));
	}
}

static void test_sync_entry(void)
{
	const unsigned b = P2_BURST_DIBITS;
	p2_pcm_phase p = { 0 };
	CHECK(!p2_pcm_candidate(&p, 0, false, 950));
	CHECK(p2_pcm_candidate(&p, 3*b, false, 940)); // entered on second sync
	CHECK(p2_pcm_candidate(&p, 4*b, false, 940));
	CHECK(!p2_pcm_candidate(&p, 5*b, false, 970)); // incorrect next spacing
	CHECK(!p2_pcm_candidate(&p, 6*b, true, 990));  // polarity changed
	CHECK(!p2_pcm_candidate(&p, 7*b+1, true, 990));
	CHECK(!p2_pcm_candidate(&p, 11*b+1, true, 990)); // skipped header
	CHECK(p2_pcm_candidate(&p, 14*b+1, true, 990));
	p = (p2_pcm_phase){ 0 };
	CHECK(!p2_pcm_candidate(&p, (uint16_t)(0u-b), true, 820));
	CHECK(!p2_pcm_candidate(&p, 0, true, 820)); // wrap
	CHECK(!p2_pcm_candidate(&p, 3*b, true, 820));
	CHECK(p2_pcm_candidate(&p, 4*b, true, 820));
	p = (p2_pcm_phase){ 0 };
	CHECK(!p2_pcm_candidate(&p, 0, true, 990));
	CHECK(p2_pcm_candidate(&p, b, true, 990));
}

static void test_busy_capture(void)
{
	p25_follow_t f;
	busy_attempts = 10;
	begin(&f, 0);
	for (unsigned i = 0; i < 12; ++i) {
		clock_ms += 25u;
		phase2_poll();
	}
	CHECK(!phase2.tap && !phase2.playing && busy_attempts == 6);
	phase2_stop();
	busy_attempts = 0;
	phase2_poll();
	CHECK(!phase2.tap && !audio_frames);
}

static void test_discriminator(void)
{
	p25_follow_t f;
	uint8_t reference[80][P2_VCW_BYTES];
	for (unsigned mode = 0; mode < 5; ++mode) {
		begin(&f, 0);
		memset(received, 0, sizeof received);
		for (unsigned i = 0; i < sizeof p2_fixture; i += 64) {
			int16_t samples[64];
			unsigned n = sizeof p2_fixture - i;
			if (n > 64)
				n = 64;
			for (unsigned j = 0; j < n; ++j) {
				unsigned pos = i + j;
				int gain = 256, echo = 0, off = 0;
				if (mode && pos >= 960)
					gain = 128;
				if (mode == 1 && pos / 960u % 2u == 0)
					gain = 256;
				if ((mode == 2 || mode == 3) && pos)
					echo = 80 * p2_fixture[pos - 1];
				if (mode == 4 && pos >= 2) {
					echo = 55 * p2_fixture[pos - 2];
					off = 1200;
				}
				int v = gain * p2_fixture[pos] + echo + off;
				samples[j] = (int16_t)(mode == 3 ? -v : v);
			}
			clock_ms = i / 8u;
			p2_pcm_push(&phase2.pcm, samples, n, i * 125u);
		}
		CHECK(audio_frames == 80);
		CHECK(phase2.pcm.rx.sync_losses == 0);
		CHECK(phase2.pcm.rx.mac_ok >= 23);
		if (!mode)
			memcpy(reference, received, sizeof reference);
		unsigned errors = 0;
		for (unsigned i = 0; i < 80; ++i)
			for (unsigned j = 0; j < P2_VCW_BYTES; ++j)
				errors += __builtin_popcount(received[i][j] ^ reference[i][j]);
		printf("  Phase 2 tap %u: %u frames, %u changed bits, %u valid MACs\n",
		       mode, audio_frames, errors, phase2.pcm.rx.mac_ok);
		// Require exact air words except for the longer, two-sample echo.
		// Its raw bit error budget before AMBE FEC is one in 500.
		CHECK(errors <= (mode == 4 ? sizeof reference * 8u / 500u : 0u));
		p2_pcm_reset(&phase2.pcm);
		for (unsigned k = 0; k < sizeof phase2.pcm.eq; ++k)
			CHECK(!phase2.pcm.eq[k]);
	}
}

// N2UGS: the tests below are this fork's
// phase2_poll over a rendered signal; returns the frames that reached the speaker
static unsigned play(p25_follow_t *f, uint8_t slot, uint8_t flags, const int16_t *pcm, unsigned n)
{
	begin(f, slot);
	cfg.flags = flags;
	cap_pcm = pcm;
	cap_n = n;
	cap_at = 0;
	cap_epoch_us = clock_ms * 1000u;
	cap_plain_reads = cap_timed_reads = 0;
	while (cap_at < cap_n) {
		clock_ms += 10;
		phase2_poll();
	}
	cap_pcm = NULL;
	cfg.flags = 0;
	return audio_frames;
}

static int16_t air_pcm[P2TA_PCM_MAX];
static unsigned call_pcm(uint8_t slot, unsigned sfs, unsigned enc)
{
	p2ta_call(slot, 0xBEE00, 0x3A5, 0x293, 1234, 4321, sfs, enc);
	return p2ta_render(air_pcm);
}

static void test_timed_read(void)
{
	p25_follow_t f;
	unsigned n = call_pcm(0, 4, 0);

	// The two calls: a clear call plays (18 frames a superframe)
	unsigned all = play(&f, 0, 0, air_pcm, n);
	CHECK(all >= 4 * 18 && cap_plain_reads > 0 && cap_timed_reads == 0);
	CHECK(phase2.pcm.rx.sync_losses == 0 && f.view.src == 4321 && !f.view.enc);
	// The one call is used when it is there, whatever rx_time_us says
	capture.rx_read_timed = capture_read_timed;
	cap_skew_us = 777777;
	CHECK(play(&f, 0, 0, air_pcm, n) == all && cap_timed_reads > 0 && cap_plain_reads == 0);
	cap_skew_us = 0;
	capture.rx_read_timed = NULL;
	CHECK(phase2.pcm.rx.sync_losses == 0);
}

// Encrypted calls through the whole receiver: whatever says so, nothing reaches the speaker
static void test_encrypted_air(void)
{
	static const struct { unsigned enc; bool heard; } cases[] = {
		{ 0, true }, { P2TA_ENC_ALL, false }, { P2TA_ENC_ALL | P2TA_NO_PTT, false },
		{ P2TA_ENC_ESS | P2TA_NO_PTT, false },		// late entry, only the encryption sync says it
		{ P2TA_ENC_SVC | P2TA_NO_PTT, false }, { P2TA_NO_PTT, true },
	};
	for (uint8_t slot = 0; slot < 2; slot++) {
		for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
			p25_follow_t f;
			unsigned n = call_pcm(slot, 4, cases[i].enc);
			unsigned frames = play(&f, slot, 0, air_pcm, n);
			bool ess_only = cases[i].enc == (P2TA_ENC_SVC | P2TA_NO_PTT);	// a clear sync contradicts it
			CHECK(cases[i].heard ? frames >= 18 : ess_only || frames == 0);
			if (!ess_only)
				CHECK(f.view.enc == !cases[i].heard);
			if (!ess_only && !cases[i].heard) {
				// held through the call's six superframes (its terminator may end it)
				CHECK(f.t_good >= 200u + 5 * 360u && f.view.enc_skip == 0);
				// Skip encrypted calls: the channel is left, and marked so its updates are not joined again
				CHECK(play(&f, slot, P25_FOLLOW_SKIP_ENC, air_pcm, n) == 0);
				CHECK(f.view.state != P25_FOLLOW_VOICE && f.view.enc_skip == 1 && f.view.refused == P25_REFUSE_ENC);
			}
			phase2_stop();
		}
	}
	// The encryption sync of a call that claimed to be clear mutes it from the cycle that completes it on
	p25_follow_t f;
	unsigned n = call_pcm(0, 6, P2TA_ENC_ESS);
	CHECK(play(&f, 0, 0, air_pcm, n) <= 18 && f.view.enc);
	phase2_stop();
}

// A control channel's signaling: every burst's message out of the receiver as it went in, from either polarity
static unsigned lcch_n, lcch_bad;
static uint8_t lcch_sent[3][P2_LCCH_BYTES];
static void lcch_got(void *ctx, uint8_t slot, const uint8_t pdu[P2_LCCH_BYTES])
{
	(void)ctx;
	(void)slot;
	lcch_n++;
	lcch_bad += memcmp(pdu, lcch_sent[pdu[0] % 3], P2_LCCH_BYTES) != 0;
}
static void test_control_air(void)
{
	static p2_pcm rx;
	for (unsigned i = 0; i < 3; i++) {
		for (unsigned k = 0; k < P2_LCCH_BYTES; k++)
			lcch_sent[i][k] = (uint8_t)(i + 3 * (k * 29u % 80u));
		lcch_sent[i][P2_LCCH_BYTES - 1] &= 0xF0;	// 164 bits
	}
	p2ta_control(lcch_sent, 3, 6);
	unsigned n = p2ta_render(air_pcm);
	for (unsigned inverted = 0; inverted < 2; inverted++) {
		p2_rx_init(&rx.rx, P2_RX_CONTROL, 0xFFFFFFFF, 0xFFFF, P25_NAC_ANY, NULL, NULL, NULL);
		rx.rx.on_lcch = lcch_got;
		p2_pcm_reset(&rx);
		lcch_n = lcch_bad = 0;
		for (unsigned i = 0; i + 64 <= n; i += 64)
			p2_pcm_push(&rx, air_pcm + i, 64, i * 125u);
		CHECK(lcch_n >= 72 - 10 && lcch_bad == 0 && rx.rx.sync_losses == 0);
		for (unsigned i = 0; i < n; i++)
			air_pcm[i] = (int16_t)-air_pcm[i];
	}
}

int main(void)
{
	test_control_air();
	test_timed_read();
	test_encrypted_air();
	test_sync_entry();
	test_busy_capture();
	test_discriminator();
	for (uint8_t slot = 0; slot < 2; slot++) {
		test_active(slot);
		test_ptt(slot);
		test_doubt(slot);
		test_doubt_entry(slot);
	}
	phase2_stop();
	printf("# phase2ReceiveGateTest: %u checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
