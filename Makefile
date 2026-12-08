# Collection entry point. Individual wallpapers and their modules own their rules.
.DEFAULT_GOAL := all
BUILD_DIR ?= build
CFLAGS ?= -O2 -g

.PHONY: all check clean
all: crystallize
check: check-crystallize
clean: clean-crystallize clean-crystallize-music

include wallpapers/crystallize/crystallize.mk
include wallpapers/crystallize/modules/music/music.mk
