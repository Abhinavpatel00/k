ROOT    := $(abspath ..)
BUILD   := $(ROOT)/build
CC      ?= cc
CXX     ?= g++

CFLAGS  := -std=c11 -O2 -Wall -Wextra -I$(ROOT)/external/mu_lib -I$(ROOT)/desktop -I$(ROOT)/external
LDFLAGS := $(shell pkg-config --libs glfw3) -ldl -lpthread -lm

HAS_PULSE := $(shell pkg-config --exists libpulse-simple && echo 1 || echo 0)
ifeq ($(HAS_PULSE),1)
    AUDIO_CFLAGS  := $(shell pkg-config --cflags libpulse-simple)
    AUDIO_LDFLAGS := $(shell pkg-config --libs libpulse-simple)
else
    AUDIO_CFLAGS  := -DCOZY_NO_AUDIO
    AUDIO_LDFLAGS :=
endif

EXAMPLES     := $(patsubst %.c,%,$(wildcard *.c))
EXAMPLE_BINS := $(addprefix $(BUILD)/,$(EXAMPLES))
COZY_SRCS    := $(wildcard cozy_farm/*.c)
COZY_OBJS    := $(patsubst cozy_farm/%.c,$(BUILD)/cozy_%.o,$(COZY_SRCS))
COZY_BIN     := $(BUILD)/cozy_farm
SUN_SRCS     := $(wildcard sunbeam_vale/*.c)
SUN_OBJS     := $(patsubst sunbeam_vale/%.c,$(BUILD)/sunbeam_%.o,$(SUN_SRCS))
SUN_BIN      := $(BUILD)/sunbeam_vale
MOSS_SRCS    := $(wildcard moss_glade/*.c)
MOSS_OBJS    := $(patsubst moss_glade/%.c,$(BUILD)/moss_%.o,$(MOSS_SRCS))
MOSS_BIN     := $(BUILD)/moss_glade
SHARED       := $(addprefix $(BUILD)/,mu_vk_impl.o mu_vk_vma.o mu_platform_glfw.o mu_video.o mu_recorder.o mu_gltf.o volk.o mu_id_pool.o mu_bitset.o mu_profile.o)

.PHONY: all run clean
all: $(EXAMPLE_BINS) $(COZY_BIN) $(SUN_BIN) $(MOSS_BIN)

$(BUILD):
	mkdir -p $@

$(BUILD)/%.o: %.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%: $(BUILD)/%.o $(SHARED) | $(BUILD)
	$(CXX) $^ -o $@ $(LDFLAGS)

$(BUILD)/cozy_%.o: cozy_farm/%.c cozy_farm/game.h | $(BUILD)
	$(CC) $(CFLAGS) $(AUDIO_CFLAGS) -c $< -o $@

$(COZY_BIN): $(COZY_OBJS) $(SHARED) | $(BUILD)
	$(CXX) $^ -o $@ $(LDFLAGS) $(AUDIO_LDFLAGS)

$(BUILD)/sunbeam_%.o: sunbeam_vale/%.c sunbeam_vale/game.h | $(BUILD)
	$(CC) $(CFLAGS) $(AUDIO_CFLAGS) -c $< -o $@

$(SUN_BIN): $(SUN_OBJS) $(SHARED) | $(BUILD)
	$(CXX) $^ -o $@ $(LDFLAGS) $(AUDIO_LDFLAGS)

$(BUILD)/moss_%.o: moss_glade/%.c moss_glade/game.h | $(BUILD)
	$(CC) $(CFLAGS) $(AUDIO_CFLAGS) -c $< -o $@

$(MOSS_BIN): $(MOSS_OBJS) $(SHARED) | $(BUILD)
	$(CXX) $^ -o $@ $(LDFLAGS) $(AUDIO_LDFLAGS)

$(BUILD)/rat_cats.o: rat_cats.c rat_assets/rat_audio.h rat_assets/rat_cameras.h rat_assets/rat_meshes.h $(ROOT)/desktop/mu_slug.h $(ROOT)/desktop/mu_slug_font.h | $(BUILD)
	$(CC) $(CFLAGS) $(AUDIO_CFLAGS) -c $< -o $@

$(BUILD)/rat_cats: $(BUILD)/rat_cats.o $(SHARED) | $(BUILD)
	$(CXX) $^ -o $@ $(LDFLAGS) $(AUDIO_LDFLAGS)

$(BUILD)/slime_net.o: slime_net.c slime_assets/slime_audio.h slime_assets/slime_meshes.h $(ROOT)/desktop/mu_slug.h $(ROOT)/desktop/mu_slug_font.h | $(BUILD)
	$(CC) $(CFLAGS) $(AUDIO_CFLAGS) -c $< -o $@

$(BUILD)/slime_net: $(BUILD)/slime_net.o $(SHARED) | $(BUILD)
	$(CXX) $^ -o $@ $(LDFLAGS) $(AUDIO_LDFLAGS)

$(BUILD)/clover_haven.o: clover_haven.c clover_assets/clover_audio.h clover_assets/clover_meshes.h $(ROOT)/desktop/mu_slug.h $(ROOT)/desktop/mu_slug_font.h | $(BUILD)
	$(CC) $(CFLAGS) $(AUDIO_CFLAGS) -c $< -o $@

$(BUILD)/clover_haven: $(BUILD)/clover_haven.o $(SHARED) | $(BUILD)
	$(CXX) $^ -o $@ $(LDFLAGS) $(AUDIO_LDFLAGS)

$(BUILD)/sunbell.o: sunbell.c sunbell_assets/sunbell_audio.h sunbell_assets/sunbell_meshes.h $(ROOT)/desktop/mu_slug.h $(ROOT)/desktop/mu_slug_font.h | $(BUILD)
	$(CC) $(CFLAGS) $(AUDIO_CFLAGS) -c $< -o $@

$(BUILD)/sunbell: $(BUILD)/sunbell.o $(SHARED) | $(BUILD)
	$(CXX) $^ -o $@ $(LDFLAGS) $(AUDIO_LDFLAGS)

$(SHARED):
	+$(MAKE) -C $(ROOT) build/$(notdir $@)

# Usage: make -C desktopexamples run EXAMPLE=cozy_farm
run: $(BUILD)/$(EXAMPLE)
	cd $(ROOT) && ./build/$(EXAMPLE)

clean:
	rm -f $(addprefix $(BUILD)/,$(addsuffix .o,$(EXAMPLES))) $(COZY_OBJS) $(EXAMPLE_BINS) $(COZY_BIN)
