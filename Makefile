PYTHON ?= python3
IDF_PY ?= idf.py
VERSION ?= $(shell cat VERSION)
BUILD_DIR ?= build
DIST_DIR ?= dist
PRIVATE_KEY ?=
COMMIT ?= $(shell git rev-parse HEAD)

.PHONY: all help build binary factory package test
all: binary

help:
	@printf '%s\n' \
	  'Activate ESP-IDF 5.4.2 first (or use the devcontainer).' \
	  'make binary                         Build $(BUILD_DIR)/sonokids.bin for app-only updates' \
	  'make factory                        Also build $(BUILD_DIR)/sonokids-factory.bin (ERASES settings)' \
	  'make package VERSION=0.0.1           Package release assets and browser installer in $(DIST_DIR)' \
	  'make package PRIVATE_KEY=/safe/key  Also sign the OTA manifest (never put private keys in Git)' \
	  'make test                           Run host checks after building'

build:
	$(IDF_PY) -B "$(BUILD_DIR)" -DIDF_TARGET=esp32s3 -DPROJECT_VER="$(VERSION)" build

binary: build

factory: build
	cd "$(BUILD_DIR)" && $(PYTHON) -m esptool --chip esp32s3 merge_bin -o sonokids-factory.bin @flash_args

package: factory
	$(PYTHON) tools/release.py package --image "$(BUILD_DIR)/sonokids.bin" --version "$(VERSION)" \
	  --output "$(DIST_DIR)/release" $(if $(PRIVATE_KEY),--private-key "$(PRIVATE_KEY)")
	$(PYTHON) tools/release.py installer --build-dir "$(BUILD_DIR)" --version "$(VERSION)" \
	  --output "$(DIST_DIR)/site" --commit "$(COMMIT)"

test: build
	$(PYTHON) tools/test.py
