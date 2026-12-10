# Host toolchain by default. Android targets are static glibc binaries for each
# ABI Android builds, produced with the system cross compiler, not an AOSP
# prebuilt. A static binary runs from /data/local/tmp without the device linker.

CXX ?= g++
OBJDIR ?= obj
BIN ?= proprietary-files-txt-generator
ARCH_CFLAGS ?=

CXXFLAGS := -std=c++20 -Os -Wall -Wextra -Werror -fno-exceptions -fno-rtti -Isrc $(ARCH_CFLAGS)
LDFLAGS := -static

SRCS := src/main.cc src/util.cc src/root.cc src/walk.cc src/rc.cc src/elf.cc src/trace.cc
OBJS := $(SRCS:src/%.cc=$(OBJDIR)/%.o)

# Names match AOSP TARGET_ARCH.
ANDROID_ARCHS := arm arm64 x86 x86_64 riscv64

arm_TRIPLE := arm-linux-gnueabihf
arm_CFLAGS := -march=armv7-a -mfpu=neon -mfloat-abi=hard
arm_UNAME := armv7l|armv8l
arm_PKGS := g++-arm-linux-gnueabihf libc6-dev-armhf-cross libstdc++-*-dev-armhf-cross

arm64_TRIPLE := aarch64-linux-gnu
arm64_CFLAGS := -march=armv8-a
arm64_UNAME := aarch64
arm64_PKGS := g++-aarch64-linux-gnu libc6-dev-arm64-cross libstdc++-*-dev-arm64-cross

x86_TRIPLE := i686-linux-gnu
x86_CFLAGS := -march=i686 -msse3
x86_UNAME := i686|i386
x86_PKGS := g++-i686-linux-gnu libc6-dev-i386-cross libstdc++-*-dev-i386-cross

x86_64_TRIPLE := x86_64-linux-gnu
x86_64_CFLAGS := -march=x86-64
x86_64_UNAME := x86_64
x86_64_PKGS := g++-x86-64-linux-gnu libc6-dev-amd64-cross libstdc++-*-dev-amd64-cross

riscv64_TRIPLE := riscv64-linux-gnu
riscv64_CFLAGS := -march=rv64gc -mabi=lp64d
riscv64_UNAME := riscv64
riscv64_PKGS := g++-riscv64-linux-gnu libc6-dev-riscv64-cross libstdc++-*-dev-riscv64-cross

.PHONY: all test clean android $(addprefix android-,$(ANDROID_ARCHS))

all: $(BIN)

$(BIN): $(OBJS)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $(OBJS)

$(OBJDIR)/%.o: src/%.cc
	mkdir -p $(OBJDIR)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

# One Android ABI. Uses the cross g++ when it is installed, and the host g++
# when this machine already is that ABI.
define ANDROID_RULE
android-$(1):
	@cxx='$($(1)_TRIPLE)-g++'; \
	if ! command -v "$$$$cxx" >/dev/null 2>&1; then \
		host=`uname -m`; \
		case "$$$$host" in \
			$($(1)_UNAME)) cxx='$(CXX)' ;; \
			*) echo "no C++ compiler for Android $(1) ($$$$cxx)."; \
			   echo "Debian: $($(1)_PKGS)"; \
			   exit 1 ;; \
		esac; \
	fi; \
	$(MAKE) CXX="$$$$cxx" ARCH_CFLAGS='$($(1)_CFLAGS)' OBJDIR='obj-android-$(1)' \
		BIN='proprietary-files-txt-generator.android-$(1)'
endef

$(foreach arch,$(ANDROID_ARCHS),$(eval $(call ANDROID_RULE,$(arch))))

android:
	@status=0; \
	for arch in $(ANDROID_ARCHS); do \
		$(MAKE) android-$$arch || status=1; \
	done; \
	exit $$status

test: $(BIN)
	tests/run_tests.sh ./$(BIN)

clean:
	rm -rf obj $(BIN) proprietary-files-txt-generator.android obj-android \
		$(foreach arch,$(ANDROID_ARCHS),obj-android-$(arch) proprietary-files-txt-generator.android-$(arch))
