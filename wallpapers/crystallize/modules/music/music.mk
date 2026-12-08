CRYSTALLIZE_MUSIC := $(CRYSTALLIZE)/modules/music
CRYSTALLIZE_MUSIC_OBJ := $(BUILD_DIR)/obj/crystallize-music
CRYSTALLIZE_MUSIC_BIN := $(BUILD_DIR)/crystallize-music
CRYSTALLIZE_ANALYZE := $(BUILD_DIR)/crystal-analyze
CRYSTALLIZE_MUSIC_INCLUDES := -I$(CRYSTALLIZE)/src -I$(CRYSTALLIZE_MUSIC)
CRYSTALLIZE_ENGINE_PKGS := openvino libavformat libavcodec libavutil libswresample fftw3f
CRYSTALLIZE_ENGINE_SRC := $(wildcard $(CRYSTALLIZE_MUSIC)/engine/*.c)
CRYSTALLIZE_ENGINE_OBJ := $(patsubst $(CRYSTALLIZE_MUSIC)/engine/%.c,$(CRYSTALLIZE_MUSIC_OBJ)/engine/%.o,$(CRYSTALLIZE_ENGINE_SRC))
CRYSTALLIZE_ENGINE_CFLAGS = -std=gnu23 -O3 -march=native -fopenmp -Wall -Wextra -g $(shell pkg-config --cflags $(CRYSTALLIZE_ENGINE_PKGS))

.PHONY: music crystallize-music check-music clean-crystallize-music
music: crystallize-music
crystallize-music: $(CRYSTALLIZE_MUSIC_BIN) $(CRYSTALLIZE_ANALYZE)

$(CRYSTALLIZE_MUSIC_BIN): $(CRYSTALLIZE_MUSIC_OBJ)/main.o $(CRYSTALLIZE_MUSIC_OBJ)/video.o $(CRYSTALLIZE_COMMON)
	$(CC) $(LDFLAGS) $^ $(CRYSTALLIZE_LIBS) $(LDLIBS) -o $@

$(CRYSTALLIZE_MUSIC_OBJ)/main.o: $(CRYSTALLIZE)/src/main.c $(CRYSTALLIZE_PROTO_HEADERS) | $(CRYSTALLIZE_MUSIC_OBJ)
	$(CC) $(CPPFLAGS) $(CRYSTALLIZE_CPPFLAGS) $(CRYSTALLIZE_MUSIC_INCLUDES) $(CFLAGS) $(CRYSTALLIZE_CFLAGS) -DCRYSTALLIZE_WITH_MUSIC -MMD -MP -c $< -o $@

$(CRYSTALLIZE_MUSIC_OBJ)/video.o: $(CRYSTALLIZE_MUSIC)/video.c | $(CRYSTALLIZE_MUSIC_OBJ)
	$(CC) $(CPPFLAGS) $(CRYSTALLIZE_CPPFLAGS) $(CRYSTALLIZE_MUSIC_INCLUDES) $(CFLAGS) $(CRYSTALLIZE_CFLAGS) -MMD -MP -c $< -o $@

$(CRYSTALLIZE_ANALYZE): $(CRYSTALLIZE_ENGINE_OBJ)
	$(CC) -fopenmp $(LDFLAGS) $^ $(shell pkg-config --libs $(CRYSTALLIZE_ENGINE_PKGS)) -lfftw3f_threads -lpthread -lm $(LDLIBS) -o $@

$(CRYSTALLIZE_MUSIC_OBJ)/engine/%.o: $(CRYSTALLIZE_MUSIC)/engine/%.c | $(CRYSTALLIZE_MUSIC_OBJ)/engine
	$(CC) $(CPPFLAGS) $(CRYSTALLIZE_ENGINE_CFLAGS) -MMD -MP -c $< -o $@

$(CRYSTALLIZE_MUSIC_OBJ) $(CRYSTALLIZE_MUSIC_OBJ)/engine:
	mkdir -p $@

check-music: crystallize-music
	$(CRYSTALLIZE_ANALYZE) --help >/dev/null
	printf 'fps 25\nc 0.5 0 0.5 0 0 0 0 0.7 0.5 0\nc 0.5 0 0.5 0 0 0 0 0.7 0.5 0\n' > $(CRYSTALLIZE_MUSIC_OBJ)/test-track.txt
	$(CRYSTALLIZE_MUSIC_BIN) --render-video $(CRYSTALLIZE_MUSIC_OBJ)/test-track.txt 320 180 25 > $(CRYSTALLIZE_MUSIC_OBJ)/test-frame.rgba
	test "$$(wc -c < $(CRYSTALLIZE_MUSIC_OBJ)/test-frame.rgba)" -eq $$((320 * 180 * 4))

clean-crystallize-music:
	rm -rf $(CRYSTALLIZE_MUSIC_OBJ)
	rm -f $(CRYSTALLIZE_MUSIC_BIN) $(CRYSTALLIZE_ANALYZE)

-include $(wildcard $(CRYSTALLIZE_MUSIC_OBJ)/*.d $(CRYSTALLIZE_MUSIC_OBJ)/engine/*.d)
