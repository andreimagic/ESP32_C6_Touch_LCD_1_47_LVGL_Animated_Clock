# Makefile — build the flashable firmware image locally.
#
#   make                      every board -> dist/firmware-<ver>-<variant>-full.bin
#   make esp32c6 | esp32s3 | esp32s3-amoled175c    one board
#   make flash CHIP=esp32s3 PORT=/dev/cu.usbmodem101
#   make setup                install the pinned core + libraries (needs arduino-cli)
#   make clean
#
# The FQBN and toolchain pins are read from .github/board-targets.json, the
# same file build.yml and release.yml use, so a local image matches CI's. The
# trim to a flash-at-0x0 image is done by .devcontainer/scripts/build-full-bin.sh,
# which reproduces release.yml's "Collect release assets" step.
#
# Requires: arduino-cli, jq. `flash` also needs esptool (pip install esptool).

# Targets are keyed by "variant", which defaults to the chip. Two boards share
# the esp32s3 chip, so the chip alone no longer identifies an entry.
TARGETS := .github/board-targets.json
CHIPS   := $(shell jq -r '.[] | .variant // .chip' $(TARGETS))
field    = $(shell jq -r --arg c '$(1)' '.[] | select((.variant // .chip) == $$c) | .["$(2)"] // empty' $(TARGETS))

# Recipes use bash arrays for the optional partition-table build properties.
SHELL := bash

CHIP ?= esp32c6
PORT ?=
BAUD ?= 921600

.PHONY: all $(CHIPS) setup flash clean help

all: $(CHIPS)

# Always delegate to arduino-cli: it tracks sketch dependencies itself and
# reuses its build cache, so a rebuild with no changes is quick.
# A board with "partitions" in board-targets.json gets its repo-local table
# through partition-props.sh, exactly as the arduino-build action applies it.
$(CHIPS):
	@props=(); \
	if [ -n "$(call field,$@,partitions)" ]; then \
	  while IFS= read -r p; do props+=(--build-property "$$p"); done \
	    < <(bash .github/scripts/partition-props.sh "$(call field,$@,partitions)"); \
	fi; \
	flags='$(call field,$@,build-flags)'; \
	if [ -n "$$flags" ]; then \
	  props+=(--build-property "compiler.c.extra_flags=$$flags" \
	          --build-property "compiler.cpp.extra_flags=$$flags"); \
	fi; \
	set -x; \
	arduino-cli compile \
	  --fqbn "$(call field,$@,fqbn)" \
	  "$${props[@]}" \
	  --warnings default \
	  --output-dir "build-out/$(call field,$@,slug)" \
	  .
	bash .devcontainer/scripts/build-full-bin.sh $(call field,$@,chip) "build-out/$(call field,$@,slug)" $@

setup:
	arduino-cli config init --overwrite
	arduino-cli config add board_manager.additional_urls \
	  https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json
	arduino-cli core update-index
	arduino-cli core install "esp32:esp32@$(call field,$(CHIP),core-version)"
	arduino-cli lib update-index
	arduino-cli lib install "lvgl@$(call field,$(CHIP),lvgl-version)"
	arduino-cli lib install "GFX Library for Arduino@$(call field,$(CHIP),gfx-version)"
	arduino-cli lib install "FastIMU@$(call field,$(CHIP),fastimu-version)"
	for spec in $(call field,$(CHIP),extra-libraries); do arduino-cli lib install "$$spec"; done
	mkdir -p "$(HOME)/Arduino/libraries"
	cp lv_conf.h "$(HOME)/Arduino/libraries/lv_conf.h"

# Writes the trimmed image at 0x0. Never flash build-out/*.merged.bin instead:
# it is padded to the whole chip and wipes the S3's FFat (config.ini, GIFs).
flash: $(CHIP)
	@test -n "$(PORT)" || { echo "PORT is required, e.g. make flash CHIP=$(CHIP) PORT=/dev/cu.usbmodem101"; exit 1; }
	esptool --chip $(call field,$(CHIP),chip) --port "$(PORT)" --baud $(BAUD) write-flash 0x0 "$$(ls -t dist/*-$(CHIP)-full.bin | head -1)"

clean:
	rm -rf build build-out dist

help:
	@sed -n '3,8p' $(firstword $(MAKEFILE_LIST))
