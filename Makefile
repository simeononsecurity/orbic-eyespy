# orbic-eyespy — build and validate.
#
# `make test` is the gate: it compiles and runs the host suite with no unit, no
# radio and no root. `make arm` cross-compiles the daemon for the RC400L.

CXX ?= c++
CROSS ?= arm-linux-gnueabihf-g++

CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -Os
INC := -Isrc -Isrc/detect

SRC := src/main.cpp src/detect_engines.cpp src/radio/wifi_scan.cpp \
       src/score/es_score.cpp src/ui/fb.cpp src/ui/splash.cpp

# Every header the sources include, at whatever depth. Without these in the
# prerequisites a header-only change (history.h, trend.h) rebuilt nothing, so
# `make test` happily ran yesterday's binary against today's header — which is
# how a fixed defect can look fixed when it is not.
HDRS := $(wildcard src/*.h src/*/*.h src/*/*/*.h)

# Host test build: everything but main.cpp, which owns the daemon's main().
# fb.cpp is in here because --virtual-panel makes the compositor runnable with no
# device: the pixel assertions below are what catch a renderer regression on a
# laptop instead of on the glass.
TEST_SRC := test/test_detect.cpp src/detect_engines.cpp \
            src/radio/wifi_scan.cpp src/score/es_score.cpp src/ui/fb.cpp \
            src/ui/splash.cpp

BIN := build/orbic-eyespy
TESTBIN := build/test_detect

.PHONY: all test check lint flags clean arm demo dist splash

all: $(BIN)

build:
	mkdir -p build

$(BIN): $(SRC) $(HDRS) | build
	$(CXX) $(CXXFLAGS) $(INC) -o $@ $(SRC)

$(TESTBIN): $(TEST_SRC) $(HDRS) | build
	$(CXX) $(CXXFLAGS) $(INC) -o $@ $(TEST_SRC)

test: $(TESTBIN)
	./$(TESTBIN)

lint:
	$(CXX) $(CXXFLAGS) $(INC) -fsyntax-only $(SRC)
	shellcheck -s sh scripts/*.sh scripts/eyespy.initd
	python3 scripts/img2rgb565.py --selftest
	python3 scripts/make_panel_gif.py --selftest
	python3 scripts/make_splash.py --selftest
	python3 scripts/opsec_lint.py --selftest
	python3 scripts/opsec_lint.py

# The boot screen is drawn, not borrowed: `make splash` rewrites the asset from
# scripts/make_splash.py, so the file in assets/ is always a build product of code a
# reviewer can read. `make demo` renders the boot frame from whatever is here.
splash:
	python3 scripts/make_splash.py --out assets/splash.png

check: test lint flags

# The one guard that must never be relaxed for convenience: --fake-clock exists so a
# dwell can be demoed without waiting for one, and a daemon on the glass must report the
# real clock ("SEEN 1:12" and the band's decay are both derived from it). So the binary
# is asked to refuse it without --virtual-panel, and asked to accept it with, which also
# proves the positive path --frames/--replay take. Asserted here rather than in the host
# suite because it lives in main(), which the suite deliberately does not compile.
flags: $(BIN)
	@./$(BIN) --fake-clock >/dev/null 2>&1; \
	  test $$? -eq 2 || { echo "FAIL: --fake-clock accepted without --virtual-panel"; exit 1; }
	@./$(BIN) --history 99 >/dev/null 2>&1; \
	  test $$? -eq 2 || { echo "FAIL: --history 99 was not refused"; exit 1; }
	@./$(BIN) --virtual-panel --fake-clock --frames 1 --no-splash \
	  --replay test/fixtures/iw_scan_clear.txt >/dev/null 2>&1; \
	  test $$? -eq 0 || { echo "FAIL: --virtual-panel --fake-clock should run"; exit 1; }
	@echo "flag guards: --fake-clock refused on the glass, --history range checked"

# The README animation and stills. Every frame is composed by this repository's own
# renderer against a synthetic dump from test/fixtures/ — no unit, no network, and
# nothing photographed off a live panel, which is why there is no anonymising pass to
# forget. Needs only python3: the GIF and the PNG are written by hand.
#
#   make demo && git diff --stat docs/img/
#
# Re-run it whenever a user-visible pixel changes, exactly like the firmware
# manager's `make demo` for its CLI output.
demo: $(BIN)
	rm -rf build/demo
	mkdir -p build/demo/frames
	python3 scripts/img2rgb565.py assets/splash.png --trim --fit 64x64 --out build/demo/splash.raw
	./$(BIN) --virtual-panel --frames 1 --splash build/demo/splash.raw \
		--dump-frames build/demo/boot >/dev/null
	./$(BIN) --virtual-panel --frames 1 --no-splash --replay test/fixtures/iw_scan_clear.txt \
		--dump-frames build/demo/clear >/dev/null
	./$(BIN) --virtual-panel --frames 2 --no-splash --replay test/fixtures/iw_scan_flock.txt \
		--dump-frames build/demo/alert >/dev/null
	# The two states history exists for, which a six-frame GIF cannot afford to animate:
	# twelve one-second frames replaying the same camera across three scans, the last of
	# which does not see it. Frame 8 is live with a dwell on it; frame 11 is the memory
	# it becomes. --fake-clock is what makes those ages reproducible without waiting
	# twelve seconds, and --steady keeps the ALERT band lit so a still is not caught
	# mid-blink. Both flags are demo-only and refused on a device (see ADR-0012).
	./$(BIN) --virtual-panel --frames 12 --no-splash --fake-clock --steady \
		--replay test/fixtures/iw_scan_flock.txt,test/fixtures/iw_scan_flock.txt,test/fixtures/iw_scan_clear.txt \
		--dump-frames build/demo/hist >/dev/null
	@i=0; for f in build/demo/boot/frame_000.raw build/demo/clear/frame_000.raw \
	          build/demo/alert/frame_000.raw build/demo/alert/frame_001.raw \
	          build/demo/hist/frame_008.raw build/demo/hist/frame_011.raw; do \
		printf 'demo: %s -> frame_%03d.raw\n' "$$f" "$$i"; \
		cp "$$f" "$$(printf 'build/demo/frames/frame_%03d.raw' $$i)"; \
		i=$$((i + 1)); \
	done
	cp build/demo/frames/frame_000.raw build/demo/boot.raw
	python3 scripts/make_panel_gif.py --frames build/demo/frames \
		--out docs/img/panel-demo.gif --delays 220,160,60,60,400,700
	# The fingerprint CI gates on: the renderer's bytes, not a compressor's opinion.
	python3 scripts/make_panel_gif.py --manifest build/demo/frames \
		--out docs/img/frames.sha256
	python3 scripts/fb_show.py build/demo/clear/frame_000.raw --out docs/img/panel-live-clear.png
	python3 scripts/fb_show.py build/demo/alert/frame_000.raw --out docs/img/panel-alert.png
	python3 scripts/fb_show.py build/demo/boot/frame_000.raw --out docs/img/panel-boot.png
	python3 scripts/fb_show.py build/demo/hist/frame_008.raw --out docs/img/panel-live-dwell.png
	python3 scripts/fb_show.py build/demo/hist/frame_011.raw --out docs/img/panel-memory.png

# Static ARMv7 build for the RC400L.
#
# Two paths, because the host tools are host-dependent:
#   * CROSS set and on PATH  -> use it directly (Debian/Ubuntu: g++-arm-linux-gnueabihf)
#   * otherwise              -> run the same compiler out of a container
#                               (`make cross-image` builds it once)
# -static is not optional: it removes glibc/version skew between RC400L images and
# is the reason one artifact runs on every unit.
CROSS ?= arm-linux-gnueabihf-g++
CROSS_IMAGE ?= orbic-eyespy-cross
ARMBIN := build/orbic-eyespy-arm

cross-image:
	docker build -t $(CROSS_IMAGE) tools/arm-cross

arm: $(SRC) | build
	@if command -v $(CROSS) >/dev/null 2>&1; then \
		echo "cross: using host $(CROSS)"; \
		$(CROSS) -std=c++17 -Os -static -pthread $(INC) -o $(ARMBIN) $(SRC); \
	else \
		echo "cross: using container $(CROSS_IMAGE) (make cross-image if missing)"; \
		docker run --rm -v "$(CURDIR)":/src -w /src $(CROSS_IMAGE) \
			$(CROSS) -std=c++17 -Os -static -pthread $(INC) -o $(ARMBIN) $(SRC); \
	fi
	@file $(ARMBIN) | sed 's/^/cross: /'
	@ls -l $(ARMBIN) | awk '{print "cross: size " $$5 " bytes"}'

# Release artifact. Same layout whether it is built here or by .github/workflows/
# release.yml, so a tarball from a laptop and one from CI are interchangeable.
#
#   make dist  ->  build/dist/orbic-eyespy-<version>-armv7.tar.gz
#
# The version comes from src/main.cpp, which is the single place it is written down;
# release.yml refuses to publish a tag whose version does not match it.
VERSION := $(shell sed -n 's/.*kVersion = "\(.*\)";.*/\1/p' src/main.cpp)
DISTNAME := orbic-eyespy-$(VERSION)-armv7
DISTDIR := build/dist/$(DISTNAME)

# The archive must not carry the builder's identity: tar records the owner's user and
# group names by default, so a tarball made on a laptop ships that person's account name
# in every header (and macOS adds `. _` resource forks unless told not to). GNU tar and
# bsdtar spell the same option differently, so pick the one this tar understands.
TAROWN := $(shell tar --version 2>/dev/null | grep -q 'GNU tar' \
	&& echo '--owner=0 --group=0' || echo '--uid 0 --gid 0 --uname root --gname root')
TARENV := COPYFILE_DISABLE=1
dist: arm
	rm -rf $(DISTDIR)
	mkdir -p $(DISTDIR)
	cp $(ARMBIN) $(DISTDIR)/orbic-eyespy
	cp scripts/eyespy.initd $(DISTDIR)/eyespy.initd
	cp docs/install-release.md $(DISTDIR)/INSTALL.md
	python3 scripts/img2rgb565.py assets/splash.png --trim --fit 64x64 \
		--out $(DISTDIR)/splash.raw
	@cd $(DISTDIR) && if command -v sha256sum >/dev/null 2>&1; then \
		sha256sum * > SHA256SUMS; \
	else \
		shasum -a 256 * > SHA256SUMS; \
	fi
# Stamp every member with one fixed time, in UTC so the host's zone cannot leak in
# through `touch -t` (which reads its argument as local time). Without this the archive
# changes on every build and the SHA-256 published beside a release means nothing.
	@TZ=UTC touch -t 202001010000 $(DISTDIR) $(DISTDIR)/*
# Feed tar a sorted list instead of letting it walk the directory. readdir order is
# filesystem luck: two runs of this workflow on the same commit produced archives whose
# members were byte-identical but ordered differently, so the tarball hash moved while its
# contents did not. Every path is already in the list, hence --no-recursion.
	@cd build/dist && LC_ALL=C find $(DISTNAME) | LC_ALL=C sort > .members
	$(TARENV) tar -cf - $(TAROWN) --no-recursion -C build/dist -T build/dist/.members \
		| gzip -n > build/dist/$(DISTNAME).tar.gz
	@rm -f build/dist/.members
	# Two checksums on purpose: the inner SHA256SUMS verifies the files after unpacking,
	# and this one verifies the download itself, which is the check a user can make
	# before they run anything.
	@cd build/dist && if command -v sha256sum >/dev/null 2>&1; then \
		sha256sum $(DISTNAME).tar.gz > $(DISTNAME).tar.gz.sha256; \
	else \
		shasum -a 256 $(DISTNAME).tar.gz > $(DISTNAME).tar.gz.sha256; \
	fi
	@echo "dist: build/dist/$(DISTNAME).tar.gz"
# The regression test for the sort above: if member order stops being sorted, this fails
# here rather than shipping a hash nobody can reproduce.
	@tar -tzf build/dist/$(DISTNAME).tar.gz | LC_ALL=C sort -c \
		|| { echo "dist: archive member order is not deterministic" >&2; exit 1; }
	@tar -tzf build/dist/$(DISTNAME).tar.gz | sed 's/^/dist:   /'
	@sed 's/^/dist: /' $(DISTDIR)/SHA256SUMS
	@sed 's/^/dist: /' build/dist/$(DISTNAME).tar.gz.sha256

clean:
	rm -rf build
