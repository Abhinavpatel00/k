CC      ?= cc
CXX     ?= g++
GLSLC   ?= glslc
BUILD   ?= build

INCS    := -Iexternal/mu_lib -Idesktop -Iexternal
CFLAGS  := -std=c11 -O2 -Wall -Wextra  $(INCS)
CXXFLAGS:= -std=c++17 -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers $(INCS)
LDFLAGS := $(shell pkg-config --libs glfw3) -ldl -lpthread -lm

SHARED_OBJS := $(BUILD)/mu_vk_impl.o $(BUILD)/mu_vk_vma.o $(BUILD)/mu_platform_glfw.o $(BUILD)/mu_video.o $(BUILD)/mu_recorder.o $(BUILD)/mu_gltf.o $(BUILD)/volk.o $(BUILD)/mu_id_pool.o $(BUILD)/mu_bitset.o $(BUILD)/mu_profile.o
TRI_SHADERS := $(BUILD)/tri.vert.spv $(BUILD)/tri.frag.spv
GAME_SHADERS:= $(BUILD)/sprite.vert.spv $(BUILD)/sprite.frag.spv
COLOR_SHADERS:=$(BUILD)/color_spaces.vert.spv $(BUILD)/color_spaces.frag.spv

.PHONY: all clean run run-game game run-color-spaces color-spaces run-mobile release-check

all: $(BUILD)/triangle $(TRI_SHADERS) $(BUILD)/game $(GAME_SHADERS) $(BUILD)/color_spaces $(COLOR_SHADERS)

game: $(BUILD)/game $(GAME_SHADERS)

color-spaces: $(BUILD)/color_spaces $(COLOR_SHADERS)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.vert.spv: shaders/%.vert | $(BUILD)
	$(GLSLC) $< -o $@

$(BUILD)/%.frag.spv: shaders/%.frag | $(BUILD)
	$(GLSLC) $< -o $@

$(BUILD)/mu_vk_impl.o: desktop/mu_vk_impl.c desktop/mu_vk.h desktop/mu_vk_prof.h desktop/mu_vk_vma.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/mu_vk_vma.o: desktop/mu_vk_vma.cpp desktop/mu_vk_vma.h external/vk_mem_alloc.h | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/volk.o: /usr/include/volk.c | $(BUILD)
	$(CC) -std=c11 -O2 -w -c $< -o $@

$(BUILD)/mu_id_pool.o: external/mu_lib/mu/mu_id_pool.c | $(BUILD)
	$(CC) -std=c11 -O2 -Wall -Wextra -Iexternal/mu_lib -c $< -o $@

$(BUILD)/mu_bitset.o: external/mu_lib/mu/mu_bitset.c | $(BUILD)
	$(CC) -std=c11 -O2 -Wall -Wextra -Iexternal/mu_lib -c $< -o $@

$(BUILD)/mu_profile.o: external/mu_lib/mu/mu_profile.c external/mu_lib/mu/mu_profile.h | $(BUILD)
	$(CC) -std=c11 -O2 -Wall -Wextra -Iexternal/mu_lib -c $< -o $@

$(BUILD)/mu_platform_glfw.o: desktop/mu_platform_glfw.c desktop/mu_platform.h desktop/mu_vk.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/mu_video.o: desktop/mu_video.c desktop/mu_video.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/mu_recorder.o: desktop/mu_recorder.c desktop/mu_recorder.h desktop/mu_video.h desktop/mu_platform.h desktop/mu_vk.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/mu_gltf.o: desktop/mu_gltf.c desktop/mu_gltf.h external/cgltf.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/triangle.o: triangle.c desktop/mu_platform.h desktop/mu_vk.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/game.o: game.c desktop/mu_platform.h desktop/mu_vk.h desktop/mu_vk_prof.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/triangle: $(SHARED_OBJS) $(BUILD)/triangle.o
	$(CXX) $(SHARED_OBJS) $(BUILD)/triangle.o -o $@ $(LDFLAGS)

$(BUILD)/game: $(SHARED_OBJS) $(BUILD)/game.o
	$(CXX) $(SHARED_OBJS) $(BUILD)/game.o -o $@ $(LDFLAGS)

$(BUILD)/color_spaces.o: color_spaces.c desktop/mu_platform.h desktop/mu_vk.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/color_spaces: $(SHARED_OBJS) $(BUILD)/color_spaces.o
	$(CXX) $(SHARED_OBJS) $(BUILD)/color_spaces.o -o $@ $(LDFLAGS)

run: $(BUILD)/triangle $(TRI_SHADERS)
	./$(BUILD)/triangle

run-game: $(BUILD)/game $(GAME_SHADERS)
	./$(BUILD)/game

run-color-spaces: $(BUILD)/color_spaces $(COLOR_SHADERS)
	./$(BUILD)/color_spaces

run-mobile:
	$(MAKE) -C mobile run-android

release-check: | $(BUILD)
	$(CC) $(CFLAGS) -DNDEBUG -DMU_VK_PROFILE=0 -c desktop/mu_vk_impl.c -o $(BUILD)/mu_vk_impl_rel.o
	$(CC) $(CFLAGS) -DNDEBUG -DMU_VK_PROFILE=0 -c game.c -o $(BUILD)/game_rel.o
	@echo "release-check OK (MU_VK_PROFILE=0)"

.PHONY: run-my-game

$(BUILD)/my_game.o: my_game.c desktop/mu_platform.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/my_game: $(SHARED_OBJS) $(BUILD)/my_game.o
	$(CXX) $(SHARED_OBJS) $(BUILD)/my_game.o -o $@ $(LDFLAGS)

run-my-game: $(BUILD)/my_game
	./$(BUILD)/my_game


clean:
	rm -rf $(BUILD)
