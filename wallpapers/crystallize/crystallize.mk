CRYSTALLIZE := wallpapers/crystallize
CRYSTALLIZE_OBJ := $(BUILD_DIR)/obj/crystallize
CRYSTALLIZE_BIN := $(BUILD_DIR)/crystallize
CRYSTALLIZE_LEGACY := $(BUILD_DIR)/niri-wallpaper-renderer
CRYSTALLIZE_PKGS := wayland-client wayland-egl egl glesv2 freetype2 libpng libpipewire-0.3
CRYSTALLIZE_CPPFLAGS = -D_POSIX_C_SOURCE=200809L -I$(CRYSTALLIZE_OBJ) -Icommon $(shell pkg-config --cflags $(CRYSTALLIZE_PKGS))
CRYSTALLIZE_CFLAGS := -std=c23 -Wall -Wextra -Wpedantic
CRYSTALLIZE_LIBS = $(shell pkg-config --libs $(CRYSTALLIZE_PKGS)) -lm
SCANNER ?= wayland-scanner
PROTO_DIR := $(shell pkg-config --variable=pkgdatadir wayland-protocols)
PROTOCOLS := wlr-layer-shell-unstable-v1 xdg-shell viewporter fractional-scale-v1
CRYSTALLIZE_PROTO_OBJ := $(addprefix $(CRYSTALLIZE_OBJ)/,$(addsuffix -protocol.o,$(PROTOCOLS)))
CRYSTALLIZE_PROTO_HEADERS := $(addprefix $(CRYSTALLIZE_OBJ)/,$(addsuffix -client.h,$(PROTOCOLS)))
CRYSTALLIZE_COMMON := $(addprefix $(CRYSTALLIZE_OBJ)/,scene.o graphics.o fonts.o audio.o kick.o wallpaper_control.o) $(CRYSTALLIZE_PROTO_OBJ)

.PHONY: crystallize check-crystallize bench-scene clean-crystallize
crystallize: $(CRYSTALLIZE_BIN) $(CRYSTALLIZE_LEGACY)

$(CRYSTALLIZE_BIN): $(CRYSTALLIZE_OBJ)/main.o $(CRYSTALLIZE_COMMON)
	$(CC) $(LDFLAGS) $^ $(CRYSTALLIZE_LIBS) $(LDLIBS) -o $@

# Atomically replace the old executable path, which existing Wayland launchers use.
$(CRYSTALLIZE_LEGACY): $(CRYSTALLIZE_BIN)
	ln -sfn $(notdir $<) $@.tmp
	mv -f $@.tmp $@

$(CRYSTALLIZE_OBJ)/main.o: $(CRYSTALLIZE_PROTO_HEADERS)
$(CRYSTALLIZE_OBJ)/wallpaper_control.o: common/wallpaper_control.c | $(CRYSTALLIZE_OBJ)
	$(CC) $(CPPFLAGS) $(CRYSTALLIZE_CPPFLAGS) $(CFLAGS) $(CRYSTALLIZE_CFLAGS) -MMD -MP -c $< -o $@
$(CRYSTALLIZE_OBJ)/fonts.o: $(wildcard $(CRYSTALLIZE)/assets/*.woff2)
# PipeWire/SPA headers rely on GNU statement expressions.
$(CRYSTALLIZE_OBJ)/audio.o: private CRYSTALLIZE_CFLAGS += -std=gnu23 -Wno-pedantic
$(CRYSTALLIZE_OBJ)/%.o: $(CRYSTALLIZE)/src/%.c | $(CRYSTALLIZE_OBJ)
	$(CC) $(CPPFLAGS) $(CRYSTALLIZE_CPPFLAGS) $(CFLAGS) $(CRYSTALLIZE_CFLAGS) -MMD -MP -c $< -o $@
$(CRYSTALLIZE_OBJ)/%-protocol.o: $(CRYSTALLIZE_OBJ)/%-protocol.c
	$(CC) $(CPPFLAGS) $(CRYSTALLIZE_CPPFLAGS) $(CFLAGS) $(CRYSTALLIZE_CFLAGS) -c $< -o $@

# layer-shell references xdg_popup, so also compile the xdg-shell descriptors.
define crystallize_protocol
$(CRYSTALLIZE_OBJ)/$(1)-client.h: $(2) | $(CRYSTALLIZE_OBJ)
	$$(SCANNER) client-header $$< $$@
$(CRYSTALLIZE_OBJ)/$(1)-protocol.c: $(2) | $(CRYSTALLIZE_OBJ)
	$$(SCANNER) private-code $$< $$@
endef
$(eval $(call crystallize_protocol,wlr-layer-shell-unstable-v1,$(CRYSTALLIZE)/protocols/wlr-layer-shell-unstable-v1.xml))
$(eval $(call crystallize_protocol,xdg-shell,$(PROTO_DIR)/stable/xdg-shell/xdg-shell.xml))
$(eval $(call crystallize_protocol,viewporter,$(PROTO_DIR)/stable/viewporter/viewporter.xml))
$(eval $(call crystallize_protocol,fractional-scale-v1,$(PROTO_DIR)/staging/fractional-scale/fractional-scale-v1.xml))

$(CRYSTALLIZE_OBJ):
	mkdir -p $@

$(BUILD_DIR)/test-scene: $(CRYSTALLIZE)/tests/scene.c $(CRYSTALLIZE)/src/scene.h $(CRYSTALLIZE)/src/kick.h $(CRYSTALLIZE_OBJ)/scene.o $(CRYSTALLIZE_OBJ)/kick.o
	$(CC) $(CPPFLAGS) $(CRYSTALLIZE_CPPFLAGS) $(CFLAGS) $(CRYSTALLIZE_CFLAGS) -I$(CRYSTALLIZE)/src $(LDFLAGS) $< $(filter %.o,$^) -lm -o $@

$(BUILD_DIR)/bench-scene: $(CRYSTALLIZE)/tests/bench-scene.c $(CRYSTALLIZE)/src/scene.h $(CRYSTALLIZE_OBJ)/scene.o
	$(CC) $(CPPFLAGS) $(CRYSTALLIZE_CPPFLAGS) $(CFLAGS) $(CRYSTALLIZE_CFLAGS) -I$(CRYSTALLIZE)/src $(LDFLAGS) $< $(filter %.o,$^) -lm -o $@

bench-scene: $(BUILD_DIR)/bench-scene
	$(BUILD_DIR)/bench-scene

check-crystallize: $(BUILD_DIR)/test-scene crystallize
	$(BUILD_DIR)/test-scene
	$(CRYSTALLIZE_BIN) --preview $(BUILD_DIR)/test-preview.png 800 450 2.5

clean-crystallize:
	rm -rf $(CRYSTALLIZE_OBJ)
	rm -f $(CRYSTALLIZE_BIN) $(CRYSTALLIZE_LEGACY) $(BUILD_DIR)/test-scene $(BUILD_DIR)/bench-scene $(BUILD_DIR)/test-preview.png

-include $(wildcard $(CRYSTALLIZE_OBJ)/*.d)
