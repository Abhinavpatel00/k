CC      ?= cc
CXX     ?= g++
GLSLC   ?= glslc
BUILD   ?= build

INCS    := -Iexternal/mu_lib -Imu_vk -Iexternal
CFLAGS  := -std=c11 -O2 -Wall -Wextra -Werror $(INCS)
CXXFLAGS:= -std=c++17 -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers $(INCS)
LDFLAGS := $(shell pkg-config --libs glfw3) -ldl -lpthread -lm

SHARED_OBJS := $(BUILD)/mu_vk_impl.o $(BUILD)/mu_vk_vma.o $(BUILD)/mu_platform_glfw.o $(BUILD)/volk.o $(BUILD)/mu_id_pool.o $(BUILD)/mu_bitset.o
TRI_SHADERS := $(BUILD)/tri.vert.spv $(BUILD)/tri.frag.spv
GAME_SHADERS:= $(BUILD)/sprite.vert.spv $(BUILD)/sprite.frag.spv

.PHONY: all clean run run-game game run-mobile

all: $(BUILD)/triangle $(TRI_SHADERS) $(BUILD)/game $(GAME_SHADERS)

game: $(BUILD)/game $(GAME_SHADERS)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.vert.spv: shaders/%.vert | $(BUILD)
	$(GLSLC) $< -o $@

$(BUILD)/%.frag.spv: shaders/%.frag | $(BUILD)
	$(GLSLC) $< -o $@

$(BUILD)/mu_vk_impl.o: mu_vk/mu_vk_impl.c mu_vk/mu_vk.h mu_vk/mu_vk_vma.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/mu_vk_vma.o: mu_vk/mu_vk_vma.cpp mu_vk/mu_vk_vma.h external/vk_mem_alloc.h | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/volk.o: /usr/include/volk.c | $(BUILD)
	$(CC) -std=c11 -O2 -w -c $< -o $@

$(BUILD)/mu_id_pool.o: external/mu_lib/mu/mu_id_pool.c | $(BUILD)
	$(CC) -std=c11 -O2 -Wall -Wextra -Iexternal/mu_lib -c $< -o $@

$(BUILD)/mu_bitset.o: external/mu_lib/mu/mu_bitset.c | $(BUILD)
	$(CC) -std=c11 -O2 -Wall -Wextra -Iexternal/mu_lib -c $< -o $@

$(BUILD)/mu_platform_glfw.o: mu_vk/mu_platform_glfw.c mu_vk/mu_platform.h mu_vk/mu_vk.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/triangle.o: triangle.c mu_vk/mu_platform.h mu_vk/mu_vk.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/game.o: game.c mu_vk/mu_platform.h mu_vk/mu_vk.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/triangle: $(SHARED_OBJS) $(BUILD)/triangle.o
	$(CXX) $(SHARED_OBJS) $(BUILD)/triangle.o -o $@ $(LDFLAGS)

$(BUILD)/game: $(SHARED_OBJS) $(BUILD)/game.o
	$(CXX) $(SHARED_OBJS) $(BUILD)/game.o -o $@ $(LDFLAGS)

run: $(BUILD)/triangle $(TRI_SHADERS)
	./$(BUILD)/triangle

run-game: $(BUILD)/game $(GAME_SHADERS)
	./$(BUILD)/game

run-mobile:
	$(MAKE) -C mu_vk_mobile run-android

clean:
	rm -rf $(BUILD)
