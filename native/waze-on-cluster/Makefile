# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Robert Nisipeanu
# waze-on-cluster. See README.md.
#
#   make test                 host build + NAL, RTP, the SPS fields, the decoder
#                             against a fake MSDK, receive queue and catch-up, stream health,
#                             keyframe wait, the turn-box setting, the turn card and the
#                             navigation's route box and arrival time it shows, the map's saved settings,
#                             the opt-in settings, aapd's input relay payloads, the map feed
#                             against the shared renderer, the kit's tests, patcher,
#                             the aapd locator on every build in AAPD_BIN and
#                             AAPD_BINS, patchd patch/install activation/DLT/restart/driver profiles, the CarPlay
#                             Wi-Fi band, capture, boot-recovery, journal keeper, logs
#                             page, the logs archive and its firewall rule, unit tests,
#                             every release's patcher and boot recovery against this one's patch,
#                             and the daemons' own tests and lints (cargo test, clippy)
#   make test-x86             the C++ host tests built and run with the unit's toolchain
#                             in Docker (x86-64: the SSE2 paths against their scalar twins)
#   make test-firmware ROOTFS=<dir>
#                             DLT capture against the firmware's own dlt-daemon,
#                             libdlt, dlt-receive, dlt-control and /etc/dlt.conf,
#                             in Docker
#   make target               head-unit binaries build/target/waze-on-cluster,
#                             woc-aa-relays, and the daemons woc-recovery and
#                             woc-journal (Rust, static: daemon/),
#                             built in Docker (Ubuntu 18.04 amd64: gcc 7.5,
#                             glibc 2.27, the unit's libstdc++ ABI), linked
#                             against stubs of the unit's libmfxhw64, libva,
#                             libva-drm, the IAS AVB bridge and libvsomeip3,
#                             every import checked; waze-on-cluster loads
#                             libvsomeip3 at run time and is checked not to
#                             need it
#
# The map is drawn by the shared cluster renderer (CR, ../cluster-render),
# whose client and kit are compiled in, and whose tree holds the log, the
# config, the unit's ABI tools and the build image this build uses.

CXX     ?= c++
NODE    ?= node
PYTHON  ?= python3
BUILD   ?= build
JOBS    ?= $(shell nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 1)   # parallel compiles

CR      ?= ../cluster-render
KIT      = $(CR)/kit
# the unit's toolchain ABI: the shared renderer's build image, by the same tag
IMAGE   := cluster-render-build:$(shell cksum < $(CR)/docker/Dockerfile | cut -d' ' -f1)
DOCKER_IMAGE = docker image inspect $(IMAGE) >/dev/null 2>&1 || \
	docker build --progress=plain --platform linux/amd64 -t $(IMAGE) $(CR)/docker
CXXFLAGS = -std=c++14 -O2 -g -Wall -Wextra -Werror
CPPFLAGS = -I. -Isrc -I$(KIT) -I$(CR)/include -Iabi/include -I$(CR)/src

T = $(BUILD)/target

# component.json's version, compiled into the binary for its log file.
VERSION := $(shell sed -n 's/^ *"version": *"\([^"]*\)".*/\1/p' component.json)

# The capture, decode and map feed (own files), the kit's atlas, packing and
# geometry, and the shared renderer's client.
WOC_SRC = src/main.cpp src/refused.cpp src/video_producer.cpp src/freeze_watch.cpp src/alt_screen.cpp src/map_feed.cpp src/map_feeds.cpp src/atlas_scale.cpp src/control.cpp src/h264_source.cpp \
          src/guide_setting.cpp src/turn_card.cpp src/card_font.cpp src/card_font_data.cpp src/card_pack.cpp src/turn_card_setting.cpp \
          src/route_box.cpp src/guidance_link.cpp \
          src/keys.cpp src/map_state.cpp src/opt_in.cpp \
          src/udp_source.cpp src/avb_source.cpp src/framing_probe.cpp src/rtp_h264.cpp src/sps_info.cpp \
          src/decoder_msdk.cpp src/nal_reader.cpp src/stream_health.cpp $(KIT)/map_geometry.cpp $(KIT)/yuv_atlas.cpp \
          $(KIT)/block_pack.cpp
CR_SRC  = $(CR)/client/client.cpp $(CR)/client/protocol.cpp
SRC     = $(WOC_SRC) $(CR_SRC) $(CR)/src/config.cpp $(CR)/src/log.cpp $(CR)/src/head_unit.cpp

.PHONY: all test test-bin test-cpp test-node test-x86 test-x86-in-docker test-firmware target target-in-docker daemons-target test-daemon test-preload test-preload-in-docker clean

CPP_TESTS = $(BUILD)/host/nal_reader_test $(BUILD)/host/rtp_h264_test $(BUILD)/host/udp_probe_test \
		$(BUILD)/host/map_feed_test $(BUILD)/host/keyframe_wait_test $(BUILD)/host/freeze_watch_test \
		$(BUILD)/host/alt_screen_test $(BUILD)/host/packet_queue_test \
		$(BUILD)/host/stream_health_test $(BUILD)/host/source_crop_test \
		$(BUILD)/host/map_rect_test $(BUILD)/host/guide_setting_test $(BUILD)/host/turn_card_test $(BUILD)/host/route_box_test \
		$(BUILD)/host/arrival_test \
		$(BUILD)/host/decoder_test \
		$(BUILD)/host/map_state_test $(BUILD)/host/opt_in_test $(BUILD)/host/atlas_scale_test $(BUILD)/host/sps_info_test \
		$(BUILD)/host/picture_pace_test $(BUILD)/host/aa_relays_test $(BUILD)/host/keys_test
# The control socket (accept4) and the producer (pipe2) are Linux's: built and run on Linux only
# (make test-x86).
LINUX_TESTS = $(if $(filter Linux,$(shell uname -s)),$(BUILD)/host/refused_test $(BUILD)/host/video_producer_test)
CPP_TESTS += $(LINUX_TESTS)

all: test

# ---- host tests (no unit libraries) ---------------------------------------
# The test binaries build in parallel, then the tests run at once, each its own
# target (--output-sync keeps a test's lines together); rollback_test.js, the
# longest, in parts (its --part I/N), one per entry of ROLLBACK_PART_IDS.
ROLLBACK_PART_IDS = 0 1 2 3 4 5 6 7 8 9 10 11
RUN_JOBS ?= $(JOBS)

test:
	$(MAKE) -j$(JOBS) test-bin
	$(MAKE) -j$(RUN_JOBS) --output-sync=target $(CPP_RUNS) $(NODE_RUNS) test-daemon

test-bin: $(CPP_TESTS)
	$(MAKE) -C $(CR) test-kit-bin BUILD=$(abspath $(BUILD))/kit

# The patchers, patchd and boot recovery under the umask an installer may
# set (077): every file they replace keeps the mode its service needs.
NODE_TESTS = locate permissions file_mode mutation undo rollback_conf patch patchd_patch patchd_activate \
	patchd_hud patchd_profile patchd_profile_write patchd_dlt patchd_reboot patchd_wifi wifi_band dlt_capture capture_host recovery recovery_watcher recovery_boot \
	recovery_lock recmgr_list inmem journal_keep journal_keep_native logs collect_logs logs_fw units x86_flow aapd_locate aapd head_unit coding
NODE_RUNS = $(addprefix node-,$(NODE_TESTS)) $(addprefix node-rollback.,$(ROLLBACK_PART_IDS))

test-node: $(DAEMONS_HOST)
	$(MAKE) -j$(RUN_JOBS) --output-sync=target $(NODE_RUNS)

# The daemons (daemon/, Rust): the tests that run the watcher or the journal
# keeper run them, built for this host with the toolchain
# daemon/rust-toolchain.toml pins (WOC_WATCHER, WOC_JOURNAL_KEEPER).
CARGO        ?= cargo
DAEMON_SRC    = daemon/Cargo.toml daemon/Cargo.lock daemon/rust-toolchain.toml $(wildcard daemon/src/*.rs daemon/src/bin/*.rs)
DAEMONS_HOST  = $(BUILD)/cargo/host.stamp
DAEMON_BIN    = $(abspath $(BUILD))/cargo/host/release

$(DAEMONS_HOST): $(DAEMON_SRC)
	cd daemon && CARGO_TARGET_DIR=$(abspath $(BUILD))/cargo/host $(CARGO) build --release --locked
	touch $@

# The daemons' unit tests, and clippy with every warning an error.
test-daemon: $(DAEMONS_HOST)
	cd daemon && CARGO_TARGET_DIR=$(abspath $(BUILD))/cargo/host $(CARGO) test --release --locked
	cd daemon && CARGO_TARGET_DIR=$(abspath $(BUILD))/cargo/host $(CARGO) clippy --release --locked --all-targets -- -D warnings

WATCHER_ENV = WOC_WATCHER=$(DAEMON_BIN)/woc-recovery WOC_JOURNAL_KEEPER=$(DAEMON_BIN)/woc-journal

node-rollback.%: $(DAEMONS_HOST)
	umask 077 && $(WATCHER_ENV) $(NODE) patch/test/rollback_test.js --part $*/$(words $(ROLLBACK_PART_IDS))

node-%: $(DAEMONS_HOST)
	umask 077 && $(WATCHER_ENV) $(NODE) patch/test/$*_test.js

CPP_RUNS = $(patsubst $(BUILD)/host/%_test,run-%,$(filter-out $(LINUX_TESTS),$(CPP_TESTS))) run-linux run-kit

test-cpp: $(CPP_TESTS)
	$(MAKE) -j$(RUN_JOBS) --output-sync=target $(CPP_RUNS)

run-rtp_h264: $(BUILD)/host/rtp_h264_test
	$(BUILD)/host/rtp_h264_test test/data/stream15_start.rtp

run-%: $(BUILD)/host/%_test
	$(BUILD)/host/$*_test

run-linux: $(LINUX_TESTS)
	$(if $(LINUX_TESTS),$(foreach t,$(LINUX_TESTS),$(t) &&) true,@echo 'refused_test, video_producer_test: Linux only (make test-x86)')

run-kit:
	$(MAKE) -C $(CR) test-kit BUILD=$(abspath $(BUILD))/kit

test-x86:
	$(DOCKER_IMAGE)
	docker run --rm --platform linux/amd64 --user "$$(id -u):$$(id -g)" -v "$(CURDIR):/w" -v "$(abspath $(CR)):/cr" -w /w $(IMAGE) \
		make -s BUILD=$(BUILD)/x86 CR=/cr CXX=g++ JOBS=$(JOBS) test-x86-in-docker

UNIT_CV_PRELOAD = /usr/local/lib/libunit_cv_monotonic.so

test-x86-in-docker:
	@grep -rnE '(->|\.)(wait_for|wait_until)[[:space:]]*\(' src; [ $$? -eq 1 ] || { \
		echo "FAIL: std::condition_variable timed waits hang on iDrive 7 (CLOCK_MONOTONIC libstdc++)" >&2; exit 1; }
	$(MAKE) -j$(JOBS) test-bin
	LD_PRELOAD=$(UNIT_CV_PRELOAD) $(MAKE) test-cpp

test-firmware:
	@test -n "$(ROOTFS)" || { echo "set ROOTFS (a copy of the unit's root file system)"; exit 2; }
	sh patch/test/firmware/run.sh "$(ROOTFS)"

$(BUILD)/host/source_crop_test: test/source_crop_test.cpp src/source_crop.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ test/source_crop_test.cpp

# The decoder against a fake MSDK and libva.
DEC_SRC = test/decoder_test.cpp test/fake_msdk.cpp src/decoder_msdk.cpp src/nal_reader.cpp $(KIT)/yuv_atlas.cpp $(CR)/src/log.cpp
$(BUILD)/host/decoder_test: $(DEC_SRC) test/fake_msdk.h src/decoder_msdk.h src/source_crop.h src/map_rect.h src/nal_reader.h src/bit_reader.h \
		$(KIT)/yuv_atlas.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -I$(KIT) -I$(CR)/src -Iabi/include -o $@ $(DEC_SRC) -lpthread

# The producer's picture pace against the fake MSDK, over its UDP source and FIFO.
VP_SRC = test/video_producer_test.cpp test/fake_msdk.cpp src/video_producer.cpp src/decoder_msdk.cpp src/nal_reader.cpp \
         src/rtp_h264.cpp src/framing_probe.cpp src/sps_info.cpp src/stream_health.cpp src/freeze_watch.cpp \
         src/h264_source.cpp src/udp_source.cpp src/avb_source.cpp $(KIT)/yuv_atlas.cpp $(CR)/src/log.cpp
$(BUILD)/host/video_producer_test: $(VP_SRC) $(wildcard src/*.h) test/fake_msdk.h $(KIT)/yuv_atlas.h $(KIT)/frame_clock.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -I$(KIT) -I$(CR)/src -Iabi/include -o $@ $(VP_SRC) -lpthread

$(BUILD)/host/map_rect_test: test/map_rect_test.cpp src/map_rect.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ test/map_rect_test.cpp

$(BUILD)/host/nal_reader_test: test/nal_reader_test.cpp src/nal_reader.cpp src/nal_reader.h src/bit_reader.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ test/nal_reader_test.cpp src/nal_reader.cpp

$(BUILD)/host/rtp_h264_test: test/rtp_h264_test.cpp src/rtp_h264.cpp src/rtp_h264.h src/gap_settler.h src/nal_reader.cpp src/nal_reader.h \
		src/bit_reader.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ test/rtp_h264_test.cpp src/rtp_h264.cpp src/nal_reader.cpp

$(BUILD)/host/udp_probe_test: test/udp_probe_test.cpp src/framing_probe.cpp src/framing_probe.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ test/udp_probe_test.cpp src/framing_probe.cpp -lpthread

# The map feed against the shared renderer's service on fake display
# backends, over its socket, with the freeze watch driving it: every service
# source but the units' backends, the starter and its main.
CR_CORE = $(filter-out $(addprefix $(CR)/src/,main.cpp settings.cpp graph_ramses19.cpp dcsm2_link.cpp config.cpp log.cpp \
                         unit_idrive7.cpp ramses_dlt.cpp unit_idrive8.cpp graph_ramses27.cpp launch.cpp generation.cpp refused.cpp head_unit.cpp), \
          $(wildcard $(CR)/src/*.cpp)) $(wildcard $(KIT)/*.cpp)
# Each of its sources compiles once, with its header dependencies.
MF       = $(BUILD)/host/map_feed
MF_FLAGS = $(CXXFLAGS) -Isrc -I$(KIT) -I$(CR)/include -I$(CR) -I$(CR)/src -isystem $(CR)/dcsm/third_party/vsomeip/interface
MF_SRC   = test/map_feed_test.cpp src/map_feed.cpp src/map_feeds.cpp src/turn_card.cpp src/card_font.cpp src/card_font_data.cpp src/card_pack.cpp src/atlas_scale.cpp src/freeze_watch.cpp $(filter-out $(CR)/client/protocol.cpp,$(CR_CORE)) $(CR_SRC) \
           $(CR)/src/log.cpp

# objects of sources in this tree under <dir>/, of the shared renderer's under <dir>/cr/
objs = $(foreach s,$(1),$(if $(filter $(CR)/%,$(s)),$(patsubst $(CR)/%.cpp,$(2)/cr/%.o,$(s)),$(patsubst %.cpp,$(2)/%.o,$(s))))

$(MF)/cr/%.o: $(CR)/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(MF_FLAGS) -MMD -MP -c -o $@ $<

$(MF)/%.o: %.cpp
	@mkdir -p $(@D)
	$(CXX) $(MF_FLAGS) -MMD -MP -c -o $@ $<

-include $(wildcard $(MF)/*/*.d $(MF)/cr/*/*.d)

$(BUILD)/host/map_feed_test: $(call objs,$(MF_SRC),$(MF))
	$(CXX) $(CXXFLAGS) -o $@ $^ -lpthread

$(BUILD)/host/sps_info_test: test/sps_info_test.cpp src/sps_info.cpp src/sps_info.h src/bit_reader.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ test/sps_info_test.cpp src/sps_info.cpp

$(BUILD)/host/keyframe_wait_test: test/keyframe_wait_test.cpp src/keyframe_wait.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ test/keyframe_wait_test.cpp

$(BUILD)/host/picture_pace_test: test/picture_pace_test.cpp src/picture_pace.h $(KIT)/frame_clock.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -I$(KIT) -o $@ test/picture_pace_test.cpp

$(BUILD)/host/freeze_watch_test: test/freeze_watch_test.cpp src/freeze_watch.cpp src/freeze_watch.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ test/freeze_watch_test.cpp src/freeze_watch.cpp

$(BUILD)/host/alt_screen_test: test/alt_screen_test.cpp src/alt_screen.cpp src/alt_screen.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ test/alt_screen_test.cpp src/alt_screen.cpp

$(BUILD)/host/packet_queue_test: test/packet_queue_test.cpp src/packet_queue.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ test/packet_queue_test.cpp -lpthread

$(BUILD)/host/stream_health_test: test/stream_health_test.cpp src/stream_health.cpp src/stream_health.h $(CR)/src/log.cpp
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -I$(CR)/src -o $@ test/stream_health_test.cpp src/stream_health.cpp $(CR)/src/log.cpp -lpthread

$(BUILD)/host/refused_test: test/refused_test.cpp src/refused.cpp src/refused.h src/control.cpp src/control.h \
		$(CR)/src/config.cpp $(CR)/src/log.cpp
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -I$(CR)/src -o $@ test/refused_test.cpp src/refused.cpp src/control.cpp $(CR)/src/config.cpp \
		$(CR)/src/log.cpp -lpthread

$(BUILD)/host/guide_setting_test: test/guide_setting_test.cpp src/guide_setting.cpp src/guide_setting.h $(CR)/src/log.cpp
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -I$(CR)/src -o $@ test/guide_setting_test.cpp src/guide_setting.cpp $(CR)/src/log.cpp -lpthread

CARD_SRC = src/turn_card.cpp src/card_font.cpp src/card_font_data.cpp src/card_pack.cpp
# the road font's packs (card_pack.h) in this tree
CARD_FONTS = -DWOC_FONTS='"$(abspath fonts)"'

$(BUILD)/host/turn_card_test: test/turn_card_test.cpp $(CARD_SRC) src/turn_card.h src/card_font.h src/card_pack.h src/card_choice.h src/turn_card_setting.cpp src/turn_card_setting.h $(CR)/src/log.cpp $(wildcard fonts/*.font)
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(CARD_FONTS) -Isrc -I$(CR)/src -o $@ test/turn_card_test.cpp $(CARD_SRC) src/turn_card_setting.cpp $(CR)/src/log.cpp -lpthread

# every kind of card as one picture (PAM) to look at, with or without an
# arrival time: not a test
$(BUILD)/host/turn_card_preview: tools/turn_card_preview.cpp $(CARD_SRC) src/turn_card.h src/card_font.h src/card_pack.h $(CR)/src/log.cpp
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(CARD_FONTS) -Isrc -I$(CR)/src -o $@ tools/turn_card_preview.cpp $(CARD_SRC) $(CR)/src/log.cpp -lpthread

$(BUILD)/host/route_box_test: test/route_box_test.cpp src/route_box.cpp src/route_box.h src/guided_card.h src/turn_card.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ test/route_box_test.cpp src/route_box.cpp

$(BUILD)/host/arrival_test: test/arrival_test.cpp src/arrival.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ test/arrival_test.cpp

$(BUILD)/host/map_state_test: test/map_state_test.cpp src/map_state.cpp src/map_state.h $(CR)/src/config.cpp $(CR)/src/log.cpp
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -I$(CR)/src -o $@ test/map_state_test.cpp src/map_state.cpp $(CR)/src/config.cpp $(CR)/src/log.cpp -lpthread

$(BUILD)/host/opt_in_test: test/opt_in_test.cpp src/opt_in.cpp src/opt_in.h $(CR)/src/config.cpp $(CR)/src/log.cpp
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -I$(CR)/src -o $@ test/opt_in_test.cpp src/opt_in.cpp $(CR)/src/config.cpp $(CR)/src/log.cpp -lpthread

# the shipped waze-on-cluster.conf against the keys the program knows; run from
# this directory (it reads the conf and src/)
$(BUILD)/host/keys_test: test/keys_test.cpp src/keys.cpp src/keys.h $(CR)/src/config.cpp $(CR)/src/log.cpp
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -I$(CR)/src -o $@ test/keys_test.cpp src/keys.cpp $(CR)/src/config.cpp $(CR)/src/log.cpp -lpthread

# ---- target binary (in Docker) --------------------------------------------
target: daemons-target
	$(DOCKER_IMAGE)
	docker run --rm --platform linux/amd64 --user "$$(id -u):$$(id -g)" -v "$(CURDIR):/w" -v "$(abspath $(CR)):/cr" -w /w $(IMAGE) \
		make -s -j$(JOBS) BUILD=$(BUILD) CR=/cr target-in-docker

target-in-docker: $(T)/waze-on-cluster $(T)/woc-aa-relays $(T)/libwocpatch.so

# The daemons for the head unit: static (musl), in the image
# daemon/docker/Dockerfile pins, the crates Cargo.lock names; each checked
# to load nothing from the unit (no interpreter, no shared library).
RUST_IMAGE := woc-daemon-build:$(shell cksum < daemon/docker/Dockerfile | cut -d' ' -f1)
daemons-target:
	docker image inspect $(RUST_IMAGE) >/dev/null 2>&1 || docker build --progress=plain --platform linux/amd64 -t $(RUST_IMAGE) daemon/docker
	docker run --rm --platform linux/amd64 --user "$$(id -u):$$(id -g)" -v "$(CURDIR):/w" -w /w/daemon -e CARGO_HOME=/w/$(BUILD)/cargo/home \
		-e CARGO_TARGET_DIR=/w/$(BUILD)/cargo/target $(RUST_IMAGE) sh -c 'set -e; \
		cargo build --release --locked --target x86_64-unknown-linux-musl; \
		for b in woc-recovery woc-journal; do f=/w/$(BUILD)/cargo/target/x86_64-unknown-linux-musl/release/$$b; \
			if readelf -lW $$f | grep -q INTERP || readelf -dW $$f | grep -q NEEDED; then echo "$$b: not static" >&2; exit 1; fi; \
			mkdir -p /w/$(T); cp $$f /w/$(T)/$$b; echo "$(T)/$$b: static"; done'

# The in-memory carplay patch (preload/wocpatch.c, PATCH.md "In memory"):
# C, no C++ runtime, libc and libdl only; exports only the open functions its
# redirects take.
PRELOAD_FLAGS = -std=gnu99 -Os -msse4.2 -mpopcnt -mtune=intel -Wall -Wextra -Werror -fPIC -fvisibility=hidden -D_FORTIFY_SOURCE=2 -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables
PRELOAD_LINK = -shared -Wl,-z,now -Wl,-z,relro -Wl,--no-undefined -Wl,--gc-sections
# dlsym (the redirects' next open functions) is in libdl on glibc 2.27
PRELOAD_LIBS = -ldl

$(T)/libwocpatch.so: preload/wocpatch.c
	@mkdir -p $(@D)
	gcc $(PRELOAD_FLAGS) -g0 $(PRELOAD_LINK) -o $@ $< $(PRELOAD_LIBS)
	strip --strip-unneeded $@

# The library against a test program, in the unit's toolchain image.
test-preload:
	$(DOCKER_IMAGE)
	docker run --rm --platform linux/amd64 --user "$$(id -u):$$(id -g)" -v "$(CURDIR):/w" -v "$(abspath $(CR)):/cr" -w /w $(IMAGE) \
		make -s BUILD=$(BUILD)/x86 CR=/cr test-preload-in-docker

test-preload-in-docker: $(BUILD)/preload/libwocpatch.so $(BUILD)/preload/libwocpatch-crash.so
	gcc -std=gnu99 -O2 -fPIE -pie -Wl,--build-id -o $(BUILD)/preload/target preload/test/target.c
	gcc -std=gnu99 -O2 -fPIC -shared -o $(BUILD)/preload/libthread.so preload/test/thread.c -lpthread
	g++ -O2 -fPIE -pie -Wl,--build-id -o $(BUILD)/preload/ifstream preload/test/ifstream.cpp
	sh preload/test/preload_test.sh $(abspath $(BUILD)/preload/libwocpatch.so) $(abspath $(BUILD)/preload/target) $(abspath $(BUILD)/preload/work)

# A test build that aborts once it has applied: an armed start that crashes.
$(BUILD)/preload/libwocpatch-crash.so: preload/wocpatch.c
	@mkdir -p $(@D)
	gcc $(PRELOAD_FLAGS) -DWOC_TEST_CRASH $(PRELOAD_LINK) -o $@ $< $(PRELOAD_LIBS)

$(BUILD)/preload/libwocpatch.so: preload/wocpatch.c
	@mkdir -p $(@D)
	gcc $(PRELOAD_FLAGS) $(PRELOAD_LINK) -o $@ $< $(PRELOAD_LIBS)

# Link-only stubs exporting the unit libraries' symbols. Each carries the real
# SONAME, so the binary records the right DT_NEEDED.
$(T)/stub/libmfxhw64.so: abi/libmfx.symbols
	mkdir -p $(@D)
	$(PYTHON) $(CR)/tools/ramses_abi.py stub-source $< > $(@D)/mfx_stub.c
	gcc -shared -Wl,-soname,libmfxhw64.so -o $@ $(@D)/mfx_stub.c

$(T)/stub/libva.so.1: abi/libva.symbols
	mkdir -p $(@D)
	$(PYTHON) $(CR)/tools/ramses_abi.py stub-source $< > $(@D)/va_stub.c
	gcc -shared -Wl,-soname,libva.so.1 -o $@ $(@D)/va_stub.c

$(T)/stub/libva-drm.so.1: abi/libva-drm.symbols
	mkdir -p $(@D)
	$(PYTHON) $(CR)/tools/ramses_abi.py stub-source $< > $(@D)/va_drm_stub.c
	gcc -shared -Wl,-soname,libva-drm.so.1 -o $@ $(@D)/va_drm_stub.c

$(T)/stub/libias-media_transport-avb_ufipc_bridge.so.1: abi/libias_avb.symbols
	mkdir -p $(@D)
	$(PYTHON) $(CR)/tools/ramses_abi.py stub-source $< > $(@D)/ias_avb_stub.c
	gcc -shared -Wl,-soname,libias-media_transport-avb_ufipc_bridge.so.1 -o $@ $(@D)/ias_avb_stub.c

STUBS = $(T)/stub/libmfxhw64.so $(T)/stub/libva.so.1 $(T)/stub/libva-drm.so.1 \
        $(T)/stub/libias-media_transport-avb_ufipc_bridge.so.1

# Each source compiles once, in parallel, with its header dependencies.
WOC_FLAGS = $(filter-out -g -O2,$(CXXFLAGS)) -g0 -O3 -msse4.2 -mpopcnt -mtune=intel -fvisibility=hidden -ffunction-sections -fdata-sections -flto $(CPPFLAGS) \
            -isystem $(CR)/dcsm/third_party/vsomeip/interface -pthread
WOC_LINK  = -Wl,--dynamic-linker=/lib/ld-linux-x86-64.so.2 -Wl,--gc-sections -Wl,--as-needed

$(T)/obj/src/main.o $(T)/obj/src/refused.o: $(T)/obj/%.o: %.cpp component.json
	@mkdir -p $(@D)
	g++ $(WOC_FLAGS) -DWOC_VERSION='"$(VERSION)"' -MD -MP -c -o $@ $<

$(T)/obj/cr/%.o: $(CR)/%.cpp
	@mkdir -p $(@D)
	g++ $(WOC_FLAGS) -MD -MP -c -o $@ $<

$(T)/obj/%.o: %.cpp
	@mkdir -p $(@D)
	g++ $(WOC_FLAGS) -MD -MP -c -o $@ $<

-include $(wildcard $(T)/obj/*/*.d $(T)/obj/cr/*/*.d)

# vsomeip is loaded at run time (src/guidance_link.h): the binary links no
# libvsomeip3, so it starts on head-unit software without it.
$(T)/waze-on-cluster: $(call objs,$(SRC),$(T)/obj) $(STUBS)
	g++ $(WOC_FLAGS) $(WOC_LINK) -o $@ $^ -ldl
	strip $@
	$(PYTHON) $(CR)/dcsm/tools/abi.py check $@ $(CR)/dcsm/abi/libvsomeip3.so.3.symbols   # loader, glibc/libstdc++ limits
	@! readelf -dW $@ | grep -i 'NEEDED.*vsomeip' || { echo "FAIL  $@ needs libvsomeip3: it would not start without it" >&2; exit 1; }
	$(PYTHON) tools/woc_abi.py check-imports $@ --prefix MFX va ias_ -- \
		abi/libmfx.symbols abi/libva.symbols abi/libva-drm.symbols abi/libias_avb.symbols

# A stub of the unit's libvsomeip3, from the shared renderer's DCSM client
# (its ABI list and stub tool): for the navigation's route box
# (src/guidance_link.h) and aapd's input relays.
$(T)/stub/libvsomeip3.so.3: $(CR)/dcsm/abi/libvsomeip3.so.3.symbols
	mkdir -p $(@D)
	$(PYTHON) $(CR)/dcsm/tools/abi.py stub $< $(@D)/vsomeip_stub.S
	g++ -shared -nostdlib -Wl,-soname,libvsomeip3.so.3 -o $@ $(@D)/vsomeip_stub.S

# Frees aapd's input relays at the HMI (src/aa_relays.cpp), against the
# shared renderer's vsomeip headers.
RELAYS_FLAGS = $(filter-out -g,$(CXXFLAGS)) -g0 -Os -mtune=intel -fvisibility=hidden -ffunction-sections -fdata-sections \
	-isystem $(CR)/dcsm/third_party/vsomeip/interface -pthread

$(T)/woc-aa-relays: src/aa_relays.cpp src/aa_relays.h $(T)/stub/libvsomeip3.so.3
	g++ $(RELAYS_FLAGS) $(WOC_LINK) -o $@ src/aa_relays.cpp $(T)/stub/libvsomeip3.so.3
	strip $@
	$(PYTHON) $(CR)/dcsm/tools/abi.py check $@ $(CR)/dcsm/abi/libvsomeip3.so.3.symbols

$(BUILD)/host/aa_relays_test: test/aa_relays_test.cpp src/aa_relays.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -o $@ test/aa_relays_test.cpp

clean:
	rm -rf $(BUILD)

$(BUILD)/host/atlas_scale_test: test/atlas_scale_test.cpp src/atlas_scale.cpp src/atlas_scale.h $(KIT)/yuv_atlas.cpp $(KIT)/yuv_atlas.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Isrc -I$(KIT) -o $@ test/atlas_scale_test.cpp src/atlas_scale.cpp $(KIT)/yuv_atlas.cpp -lpthread
