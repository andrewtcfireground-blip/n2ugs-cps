// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 N2UGS
// The screen mirror (core/debuglink/dl_mirror.c, EasyDV by OE4JHW; docs/spec/debuglink.md 3.3) on the real drawing
// code (core/ui/gfx.c) at 240 x 320 in 16 colors, read as a host does through the debug link's own framing.
// `mirrorTest serve` answers debug link frames on stdin and stdout, for the site's decoder (mirrorSite.test.mjs)
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "cps/cps_lz4.h"
#include "debuglink/debuglink_proto.h"
#include "debuglink/dl_mirror.h"
#include "debuglink/dl_shot.h"
#include "ui/gfx.h"

#define W	240
#define H	320
#define STRIDE	(W / 2)

static int failures, checks;
#define CHECK(c)                                                                                                   \
	do {                                                                                                       \
		checks++;                                                                                          \
		if (!(c)) {                                                                                        \
			failures++;                                                                                \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                        \
		}                                                                                                  \
	} while (0)

static int panel_rows;
static void d_flush(const void *fb, uint16_t y0, uint16_t y1) { (void)fb; (void)y0; (void)y1; }
static void d_flush_indexed(const void *fb, const uint16_t *pal, uint16_t y0, uint16_t y1)
{
	(void)fb;
	(void)pal;
	panel_rows += y1 - y0;
}
static hal_display_t disp = { .width = W, .height = H, .bpp = 4, .inset_top = 5, .inset_bottom = 5, .inset_left = 10,
			      .inset_right = 10, .flush = d_flush, .flush_indexed = d_flush_indexed };

// --- the radio: scenes, and the SCREENSHOT command routed as debuglink.c's cmd_screenshot does ---

static void scene(int n)
{
	static const color_t back[] = { RGB565(0, 0, 0), RGB565(240, 240, 240), RGB565(16, 32, 64) };
	color_t ink = back[n / 4 % 3] == RGB565(240, 240, 240) ? RGB565(0, 0, 0) : RGB565(255, 255, 255);

	gfx_frame_begin();
	gfx_clear(back[n / 4 % 3]);	// every fourth scene another theme
	gfx_fill(0, 0, 220, 24, RGB565(0, 96, 200));
	for (int i = 0; i < 12; i++)
		gfx_fill(8 + 7 * (i % 4), 40 + 20 * i, 90 + 9 * i, 9, ink);
	gfx_fill(20 * (n % 4), 100, 20, 6, RGB565(255, 0, 0));		// what moves from one scene to the next
	gfx_fill(0, 290, 40 * (n % 4) + 10, 4, RGB565(0, 200, 0));
	gfx_flush();
}

// Noise a packer can't shrink, 16 colors over the whole panel
static void noise(void)
{
	uint32_t r = 1;
	gfx_frame_begin();
	gfx_clear(0);
	for (int y = 0; y < gfx_height(); y++)
		for (int x = 0; x < gfx_width(); x++) {
			r = r * 1103515245u + 12345u;
			gfx_pixel(x, y, (color_t)((r >> 24 & 15u) * 0x1082u));
		}
	gfx_flush();
}

static size_t handler(uint8_t cmd, const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	out[0] = DL_ST_OK;
	if (cmd == DL_CMD_VERSION)
		return 1u + (size_t)snprintf((char *)out + 1, cap - 1u, "proto=1\nboard=test\n");
	if (cmd == DL_CMD_KEY && len == 1) {	// the test's own: draw scene n, 255 the noise
		if (req[0] == 255u)
			noise();
		else
			scene(req[0]);
		return 1;
	}
	if (cmd == DL_CMD_SCREENSHOT && len == 2 && req[0] == DL_MIRROR)
		return dl_mirror_reply(req[1], out, cap);
	if (cmd == DL_CMD_SCREENSHOT && len == 5 && req[4] == DL_SHOT_LZ4) {
		dl_shot_t s = { .fb = gfx_framebuffer(), .size = STRIDE * H, .width = W, .height = H, .bpp = 4,
				.insets = { 5, 5, 10, 10 } };
		bool last;
		s.drawing = !gfx_frame_idle(&s.frame);
		for (uint8_t i = 0; i < 16; i++)
			s.palette[i] = gfx_palette(i);
		size_t n = dl_shot_reply(&s, (uint32_t)req[0] | (uint32_t)req[1] << 8 | (uint32_t)req[2] << 16, out, cap,
					 &last);
		if (n > 0)
			return n;
	}
	out[0] = DL_ST_BAD_ARG;
	return 1;
}

// --- the host ---

static uint8_t wire[DL_HDR + DL_REPLY_MAX + 2u], reply_buf[DL_HDR + DL_REPLY_MAX + 2u];
static size_t wire_len;
static void to_wire(const uint8_t *b, size_t n)
{
	if (wire_len + n <= sizeof wire)
		memcpy(wire + wire_len, b, n);
	wire_len += n;
}

// One command through the parser; the reply's payload, status first
static size_t ask(uint8_t cmd, const uint8_t *req, uint16_t len, const uint8_t **out)
{
	static dl_parser_t p;
	static uint8_t seq;
	uint8_t f[DL_HDR + DL_REQ_MAX + 2u];

	if (seq == 0)
		dl_parser_init(&p);
	memcpy(f + DL_HDR, req, len);
	size_t n = dl_frame(f, cmd, ++seq, len);
	wire_len = 0;
	for (size_t at = 0; at < n;)
		at += dl_parser_feed(&p, f + at, n - at, 0, handler, to_wire, reply_buf);
	CHECK(wire_len >= DL_HDR + 3u && wire_len <= sizeof wire);
	*out = wire + DL_HDR;
	return wire_len - DL_HDR - 2u;
}

static uint16_t copy[H][W];	// the host's picture, RGB565
static int rows_got, bytes_got;
static bool got[H];

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static void put_rows(int first, int n, const uint8_t *px, const uint8_t *pal)
{
	for (int y = 0; y < n; y++)
		for (int x = 0; x < W; x++) {
			uint8_t v = px[y * STRIDE + x / 2];
			copy[first + y][x] = u16(pal + 2 * (x & 1 ? v & 15 : v >> 4));
		}
}

// One changed-rows request; the reply's flags
static int take(bool all)
{
	static uint8_t px[STRIDE * H];
	const uint8_t *r;
	cps_lz4_dec_t d;
	size_t len = ask(DL_CMD_SCREENSHOT, (const uint8_t[]){ DL_MIRROR, all }, 2, &r);

	CHECK(len >= DL_MIRROR_HDR && len <= DL_REPLY_MAX && r[0] == DL_ST_OK && u16(r + 1) == W && u16(r + 3) == H);
	if (len < DL_MIRROR_HDR || r[0] != DL_ST_OK)
		return 0;
	int first = u16(r + 7), n = u16(r + 9);
	CHECK(first + n <= H && (n > 0 || len == DL_MIRROR_HDR) && !((r[5] & 2) && n > 0));
	bytes_got += (int)wire_len;
	if (n > 0 && first + n <= H) {
		cps_lz4_dec_init(&d, px, (uint32_t)n * STRIDE);
		CHECK(cps_lz4_dec_feed(&d, r + DL_MIRROR_HDR, (uint32_t)(len - DL_MIRROR_HDR)) && cps_lz4_dec_done(&d));
		put_rows(first, n, px, r + 11);
		rows_got += n;
		for (int y = first; y < first + n; y++)
			got[y] = true;
	}
	return r[5];
}

// Every row that waits; how many replies it took
static int take_all(bool all)
{
	int n = 0;
	rows_got = bytes_got = 0;
	memset(got, 0, sizeof got);
	while (n < 2 * H && (take(all && n == 0) & 1))
		n++;
	return n + 1;
}

static bool same(void)
{
	static uint8_t whole[H * W * 2];
	gfx_read_rgb565(0, whole, sizeof whole);
	return memcmp(whole, copy, sizeof whole) == 0;
}

static void test_rows(void)
{
	scene(0);
	take_all(true);
	CHECK(rows_got == H && same());		// the start: the whole screen
	take_all(false);
	CHECK(rows_got == 0 && bytes_got == (int)(DL_HDR + DL_MIRROR_HDR + 2u));	// nothing changed: no rows
	scene(0);
	take_all(false);
	CHECK(rows_got == 0 && same());		// drawn again, the same

	panel_rows = 0;
	scene(1);
	int replies = take_all(false);
	CHECK(panel_rows == 10 && rows_got == 10 && replies == 2 && same());	// two small places, two replies
	bool only = true;
	for (int y = 0; y < H; y++)
		only &= got[y] == ((y >= 105 && y < 111) || (y >= 295 && y < 299));
	CHECK(only);
	CHECK(bytes_got < 400);		// 35 ms at 115200 baud
	printf("  a small change: %d rows, %d replies, %d bytes\n", rows_got, replies, bytes_got);

	// Changes 2 rows apart go in one reply, 3 apart in two
	gfx_frame_begin();
	gfx_fill(0, 200, 30, 1, 0xF800);
	gfx_fill(0, 203, 30, 1, 0xF800);
	gfx_flush();
	CHECK(take_all(false) == 1 && rows_got == 4 && same());
	gfx_frame_begin();
	gfx_fill(0, 210, 30, 1, 0xF800);
	gfx_fill(0, 214, 30, 1, 0xF800);
	gfx_flush();
	CHECK(take_all(false) == 2 && rows_got == 2 && same());

	// Changes that pile up while the host is away
	scene(2);
	scene(3);
	take_all(false);
	CHECK(rows_got > 0 && rows_got < 40 && same());
}

static void test_theme(void)
{
	scene(3);
	take_all(true);
	scene(4);	// another background: an index's color changed, so every row
	take_all(false);
	CHECK(rows_got == H && same());
	printf("  a theme change: %d rows, %d bytes\n", rows_got, bytes_got);
	scene(8);
	take_all(false);
	CHECK(rows_got == H && same());
	// Night mode tints the panel only: every row again, in the true colors, as whole pictures have them
	gfx_night(1);
	scene(8);
	take_all(false);
	CHECK(rows_got == H && same());
	gfx_night(0);
	scene(8);
	take_all(false);
	// A color added to the palette leaves the rows alone that don't use it
	gfx_frame_begin();
	gfx_fill(0, 200, 30, 2, RGB565(200, 100, 0));
	gfx_flush();
	take_all(false);
	CHECK(rows_got == 2 && same());
}

static void test_drawing(void)
{
	scene(0);
	take_all(true);
	gfx_frame_begin();
	gfx_fill(0, 60, 220, 30, 0xF800);
	rows_got = 0;
	CHECK((take(false) & 2) && rows_got == 0);	// half a frame isn't sent
	CHECK((take(true) & 2) && rows_got == 0);	// and a start during one isn't lost
	gfx_flush();
	take_all(false);
	CHECK(rows_got == H && same());
}

static void test_noise(void)
{
	noise();
	int replies = take_all(false);
	CHECK(rows_got == H && same());	// runs cut to what fits a reply
	printf("  noise: %d replies, %d bytes\n", replies, bytes_got);
}

// A host that knows nothing of the rows
static void test_whole(void)
{
	static uint8_t px[STRIDE * H];
	uint8_t pal[32];
	const uint8_t *r;
	cps_lz4_dec_t d;

	scene(5);
	memset(copy, 0, sizeof copy);
	cps_lz4_dec_init(&d, px, sizeof px);
	for (uint32_t at = 0, total = 1; at < total;) {
		size_t len = ask(DL_CMD_SCREENSHOT, (const uint8_t[]){ (uint8_t)at, (uint8_t)(at >> 8), 0, 0, DL_SHOT_LZ4 }, 5,
				 &r);
		CHECK(len > 60 && r[0] == DL_ST_OK && r[6] == DL_SHOT_LZ4);
		if (len <= 60)
			return;
		total = (uint32_t)u16(r + 11) | (uint32_t)u16(r + 13) << 16;
		memcpy(pal, r + DL_SHOT_HDR, sizeof pal);
		CHECK(cps_lz4_dec_feed(&d, r + 60, (uint32_t)(len - 60)));
		at += (uint32_t)(len - 60);
	}
	CHECK(cps_lz4_dec_done(&d));
	put_rows(0, H, px, pal);
	CHECK(same());
	take_all(false);
	CHECK(rows_got > 0 && same());	// whole pictures take no rows from a mirror
}

static void test_limits(void)
{
	uint8_t out[DL_REPLY_MAX];
	CHECK(dl_mirror_reply(1, out, DL_MIRROR_HDR + STRIDE) == 1 && out[0] == DL_ST_UNAVAILABLE);	// no room for a row
	disp.bpp = 1;
	CHECK(gfx_init(&disp) && dl_mirror_reply(1, out, sizeof out) == 1 && out[0] == DL_ST_UNAVAILABLE);
	disp.bpp = 4;
	CHECK(gfx_init(&disp));
}

static void to_stdout(const uint8_t *b, size_t n)
{
	if (write(1, b, n) != (ssize_t)n)
		_exit(1);
}

static int serve(void)
{
	dl_parser_t p;
	uint8_t b[256];
	ssize_t n;
	dl_parser_init(&p);
	scene(0);
	while ((n = read(0, b, sizeof b)) > 0)
		for (size_t at = 0; at < (size_t)n;)
			at += dl_parser_feed(&p, b + at, (size_t)n - at, 0, handler, to_stdout, reply_buf);
	return 0;
}

int main(int argc, char **argv)
{
	if (!gfx_init(&disp))
		return 1;
	if (argc > 1 && strcmp(argv[1], "serve") == 0)
		return serve();
	test_rows();
	test_theme();
	test_drawing();
	test_noise();
	test_whole();
	test_limits();
	printf("# mirrorTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
