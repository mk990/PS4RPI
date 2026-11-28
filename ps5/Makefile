PS5SDK ?= $(CURDIR)/.deps/PS5SDK
CLANG ?= clang
LLD ?= $(or $(shell command -v ld.lld),$(firstword $(wildcard /opt/rocm/lib/llvm/bin/ld.lld)),ld.lld)
TARGET := --target=x86_64-unknown-freebsd
INCLUDES := -isystem $(PS5SDK) -isystem $(PS5SDK)/include -Icompat -I../RPI
CFLAGS := $(TARGET) $(INCLUDES) -std=gnu11 -ffreestanding -fPIE -fno-stack-protector \
          -ffunction-sections -fdata-sections -D__BSD_VISIBLE=1 -O2 -MMD -MP
APP_OBJS := build/main.o build/appinst.o build/api.o build/power_api.o build/tiny-json.o build/sandbird.o
CRT_OBJS := $(addprefix build/crt-,crt0.o crt.o dlsym.o libc.o libkernel.o)

.PHONY: all check
all: RPI-PS5.elf

RPI-PS5.elf: $(APP_OBJS) $(CRT_OBJS)
	$(LLD) -pie --no-dynamic-linker --gc-sections -z max-page-size=16384 \
	    -z separate-code -z norelro -e _start -o $@ $^

build:
	mkdir -p $@

build/%.o: %.c | build
	$(CLANG) $(CFLAGS) -Wall -Wextra -c $< -o $@

build/%.o: ../RPI/%.c | build
	$(CLANG) $(CFLAGS) -include compat/sdk-libc.h -c $< -o $@

build/crt-%.o: $(PS5SDK)/crt/%.c | build
	$(CLANG) $(CFLAGS) -Wno-incompatible-library-redeclaration -Wno-deprecated-non-prototype -c $< -o $@

build/crt-crt0.o: $(PS5SDK)/crt/crt0.s | build
	$(CLANG) $(TARGET) -c $< -o $@

check:
	python3 tests/test_api.py

-include $(wildcard build/*.d)

$(APP_OBJS) $(CRT_OBJS): Makefile
$(APP_OBJS): | $(PS5SDK)/crt/crt.c

ifeq ($(PS5SDK),$(CURDIR)/.deps/PS5SDK)
$(PS5SDK)/crt/crt.c:
	sh fetch-sdk.sh

$(addprefix $(PS5SDK)/crt/,crt0.s dlsym.c libc.c libkernel.c): | $(PS5SDK)/crt/crt.c
	@test -f $@
endif
