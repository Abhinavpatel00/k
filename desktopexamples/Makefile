ROOT    := $(abspath ..)
BUILD   := $(ROOT)/build
CC      ?= cc
CXX     ?= g++

CFLAGS  := -std=c11 -O2 -Wall -Wextra -I$(ROOT)/external/mu_lib -I$(ROOT)/desktop -I$(ROOT)/external
LDFLAGS := $(shell pkg-config --libs glfw3) -ldl -lpthread -lm

EXAMPLES := $(patsubst %.c,%,$(wildcard *.c))
BINS     := $(addprefix $(BUILD)/,$(EXAMPLES))
SHARED   := $(addprefix $(BUILD)/,mu_vk_impl.o mu_vk_vma.o mu_platform_glfw.o volk.o mu_id_pool.o mu_bitset.o mu_profile.o)

.PHONY: all run clean
all: $(BINS)

$(BUILD):
	mkdir -p $@

$(BUILD)/%.o: %.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%: $(BUILD)/%.o $(SHARED) | $(BUILD)
	$(CXX) $^ -o $@ $(LDFLAGS)

$(SHARED):
	+$(MAKE) -C $(ROOT) build/$(notdir $@)

# Usage: make -C desktopexamples run EXAMPLE=mytwodgame
run: $(BUILD)/$(EXAMPLE)
	cd $(ROOT) && ./build/$(EXAMPLE)

clean:
	rm -f $(addprefix $(BUILD)/,$(addsuffix .o,$(EXAMPLES))) $(BINS)
