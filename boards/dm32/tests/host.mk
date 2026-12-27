# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# This board's host tests, included by tests/host/Makefile and run from there. HERE is this directory, read while the
# file is included; recipes use $< (the test, first) and $^ instead, which keep the paths they were given
HERE := $(dir $(lastword $(MAKEFILE_LIST)))

# Receive past the bands on the board's real band table and the FD6818's real band select and frequency words:
# 770 / 851 / 935 / 1100 / 1120 MHz receive only, keypad entry, never transmit
TESTS   += dm32RxExtTest
dm32RxExtTest: $(HERE)dm32RxExtTest.c $(ROOT)/hal/board.h $(ROOT)/core/ui/ui_freq_entry.h $(HERE)../dm32_bands.h \
		$(ROOT)/drivers/rf/fd6818/fd6818.c $(ROOT)/core/radio/ref_trim.h $(RFBUS)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(ROOT)/core -I$(ROOT)/drivers -I$(dir $<).. -DCONFIG_FM=1 -DCONFIG_BCAST_FM=1 \
		-DCONFIG_AM_RX=1 -DCONFIG_RX_EXT=1 -Wshadow -o $@ $< $(ROOT)/drivers/rf/fd6818/fd6818.c $(RFBUS) $(SUBAUDIO)

# The board's radio file on a fake FD6818, one RF section a run: set-up B's 0x7D, GPIO 5 and 0x24 writes and its P25 and
# NXDN receive words, none on A. The modes' own profiles, with what their files call
DM32_RADIO := $(ROOT)/drivers/rf/fd6818/fd6818.c $(ROOT)/drivers/rf/fd6818/fd6818_setup_b.c $(RFBUS) $(SUBAUDIO) \
		$(ROOT)/core/radio/pa_keyup.c
DM32_MODES := $(addprefix $(CORE)/,p25/p25_rx.c p25/p25_unit.c nxdn/nxdn_rx.c nxdn/nxdn_frame.c ysf/ysf_rx.c ysf/ysf_frame.c \
		ysf/ysf_voice.c dmr/ambe/ambeFec.c m17/m17_engine.c m17/m17_frame.c dstar/dv_engine.c dstar/dv_frame.c dstar/dv_stream.c \
		air/air_session.c air/air_framer.c) $(wildcard $(CORE)/fec/*.c)
TESTS   += dm32RfBTest
dm32RfBTest: $(HERE)dm32RfBTest.c $(HERE)../radio_dm32.c $(HERE)../dm32_bands.h $(DM32_RADIO) $(DM32_MODES)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(ROOT)/platform/hrc7000 -I$(dir $<).. -DCONFIG_FM=1 -DCONFIG_DMR=1 -DCONFIG_BCAST_FM=1 \
		-DCONFIG_AM_RX=1 -DCONFIG_RX_EXT=1 -DCONFIG_APRS=1 -DCONFIG_APRS_AFSK=1 -DCONFIG_TONE_SCAN=1 -DCONFIG_REF_TRIM=1 \
		-DCONFIG_DTMF=1 -DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_YSF=1 -DCONFIG_M17=1 -DCONFIG_DSTAR=1 \
		-Wno-unused-function -Wno-unused-variable -o $@ $< $(DM32_RADIO) $(DM32_MODES)

run-boards:: dm32RxExtTest dm32RfBTest
	./dm32RxExtTest
	./dm32RfBTest A
	./dm32RfBTest B
