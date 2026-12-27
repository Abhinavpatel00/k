CC      ?= cc
CXX     ?= g++
GLSLC   ?= glslc
BUILD   ?= build

INCS    := -I../external/mu_lib -I. -I../external
CFLAGS  := -std=c11 -O2 -Wall -Wextra -Werror $(INCS)
CXXFLAGS:= -std=c++17 -O2 -Wall -Wextra -Werror $(INCS)
LDFLAGS := -ldl -lpthread -lm

OBJS    := $(BUILD)/mu_vk_mobile_impl.o $(BUILD)/mu_platform_headless.o $(BUILD)/mu_profile.o $(BUILD)/volk.o
SHADERS := $(BUILD)/tri_subpass.vert.spv $(BUILD)/tri_subpass.frag.spv \
           $(BUILD)/tonemap_subpass.vert.spv $(BUILD)/tonemap_subpass.frag.spv

.PHONY: all test syntax release-check clean run-android

all: $(BUILD)/test_headless $(SHADERS)

syntax: $(OBJS) $(BUILD)/mu_platform_android_game.o $(BUILD)/mu_platform_android_native.o

release-check: | $(BUILD)
	$(CXX) -std=c++17 -O2 -Wall -Wextra -Werror -DNDEBUG -DMU_VKM_PROFILE=0 $(INCS) -c mu_vk_mobile_impl.cpp -o $(BUILD)/mu_vk_mobile_impl_rel.o
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -DNDEBUG -DMU_VKM_PROFILE=0 $(INCS) -c tests/test_headless.c -o $(BUILD)/test_headless_rel.o
	@echo "release-check (MU_VKM_PROFILE=0): OK"

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.vert.spv: tests/%.vert shaders/mu_vk_mobile_common.glsl | $(BUILD)
	$(GLSLC) --target-env=vulkan1.1 $< -o $@

$(BUILD)/%.frag.spv: tests/%.frag shaders/mu_vk_mobile_common.glsl | $(BUILD)
	$(GLSLC) --target-env=vulkan1.1 $< -o $@

$(BUILD)/mu_vk_mobile_impl.o: mu_vk_mobile_impl.cpp mu_vk_mobile.h mu_vk_mobile_prof.h ../external/vk_mem_alloc.h | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/mu_profile.o: ../external/mu_lib/mu/mu_profile.c ../external/mu_lib/mu/mu_profile.h | $(BUILD)
	$(CC) -std=c11 -O2 -w -I../external/mu_lib -c $< -o $@

$(BUILD)/mu_platform_headless.o: mu_platform_headless.c mu_platform_mobile.h mu_vk_mobile.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/mu_platform_android_game.o: mu_platform_android_game.c mu_platform_mobile.h mu_vk_mobile.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/mu_platform_android_native.o: mu_platform_android_native.c mu_platform_mobile.h mu_vk_mobile.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/volk.o: /usr/include/volk.c | $(BUILD)
	$(CC) -std=c11 -O2 -w -c $< -o $@

$(BUILD)/test_headless.o: tests/test_headless.c mu_platform_mobile.h mu_vk_mobile.h mu_vk_mobile_2d.h mu_vk_mobile_prof.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/test_headless: $(OBJS) $(BUILD)/test_headless.o
	$(CXX) $(OBJS) $(BUILD)/test_headless.o -o $@ $(LDFLAGS)

test: $(BUILD)/test_headless $(SHADERS)
	cd .. && ./mobile/$(BUILD)/test_headless

run-android:
	bash tools/run_android_triangle.sh --install-run

clean:
	rm -rf $(BUILD)
