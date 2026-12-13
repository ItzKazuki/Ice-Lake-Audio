# CmlSOFAudio kext Makefile
# Cross-compile from arm64 (M1 Mac) to x86_64 (Hackintosh)

KEXT_NAME = CmlSOFAudio
KEXT_BUNDLE = $(KEXT_NAME).kext

# SDK and toolchain
SDKROOT = /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk
KERNEL_FW = $(SDKROOT)/System/Library/Frameworks/Kernel.framework

# Compiler settings
CC = clang
CXX = clang++
AS = clang
ARCH = x86_64
DEPLOYMENT_TARGET = 14.0

CXXFLAGS = \
	-arch $(ARCH) \
	-target $(ARCH)-apple-macos$(DEPLOYMENT_TARGET) \
	-isysroot $(SDKROOT) \
	-I$(KERNEL_FW)/Headers \
	-I$(KERNEL_FW)/Headers/IOKit \
	-I./$(KEXT_NAME) \
	-mkernel \
	-nostdlib \
	-std=c++17 \
	-fno-builtin \
	-fno-common \
	-fno-exceptions \
	-fno-rtti \
	-fno-stack-protector \
	-DKERNEL \
	-DKERNEL_PRIVATE \
	-DDRIVER_PRIVATE \
	-DAPPLE \
	-DNeXT \
	-D__MACOSX__ \
	-O2 \
	-Wall \
	-Wno-inconsistent-missing-override

ASFLAGS = \
	-arch $(ARCH) \
	-target $(ARCH)-apple-macos$(DEPLOYMENT_TARGET)

LDFLAGS = \
	-arch $(ARCH) \
	-target $(ARCH)-apple-macos$(DEPLOYMENT_TARGET) \
	-isysroot $(SDKROOT) \
	-Xlinker -kext \
	-nostdlib \
	-lcc_kext

# Source files
SRCDIR = $(KEXT_NAME)
SRCS = $(SRCDIR)/CmlSOFAudioDevice.cpp
OBJS = $(SRCS:.cpp=.o) $(SRCDIR)/sof_firmware_embed.o

# Ice Lake scaffold target. It reuses the same implementation with a
# different platform configuration, firmware asset, Info.plist, and IOKit
# class name. Audio/topology/ES8336 are not implemented yet.
ICL_NAME = IclSOFAudio
ICL_BUNDLE = $(ICL_NAME).kext
ICL_OBJDIR = build/icl
ICL_CXXFLAGS = $(CXXFLAGS) -DSOFAUDIO_PLATFORM_ICL
ICL_OBJS = $(ICL_OBJDIR)/CmlSOFAudioDevice.o $(ICL_OBJDIR)/sof_firmware_embed.o

# Build targets
all: $(KEXT_BUNDLE)

icl: $(ICL_BUNDLE)

$(KEXT_BUNDLE): $(OBJS)
	@echo "=== Linking $(KEXT_NAME) ==="
	mkdir -p $(KEXT_BUNDLE)/Contents/MacOS
	$(CXX) $(LDFLAGS) -o $(KEXT_BUNDLE)/Contents/MacOS/$(KEXT_NAME) $(OBJS)
	cp $(SRCDIR)/Info.plist $(KEXT_BUNDLE)/Contents/
	@echo "=== Build complete: $(KEXT_BUNDLE) ==="

$(ICL_BUNDLE): $(ICL_OBJS)
	@echo "=== Linking $(ICL_NAME) ==="
	mkdir -p $(ICL_BUNDLE)/Contents/MacOS
	$(CXX) $(LDFLAGS) -o $(ICL_BUNDLE)/Contents/MacOS/$(ICL_NAME) $(ICL_OBJS)
	cp IclSOFAudio/Info.plist $(ICL_BUNDLE)/Contents/
	@echo "=== Build complete: $(ICL_BUNDLE) (scaffold) ==="

%.o: %.cpp
	@echo "=== Compiling $< ==="
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(ICL_OBJDIR)/CmlSOFAudioDevice.o: $(SRCDIR)/CmlSOFAudioDevice.cpp \
		$(SRCDIR)/CmlSOFAudioDevice.hpp $(SRCDIR)/PlatformConfig.hpp
	@echo "=== Compiling $< (Ice Lake) ==="
	mkdir -p $(ICL_OBJDIR)
	$(CXX) $(ICL_CXXFLAGS) -c $< -o $@

$(SRCDIR)/sof_firmware_embed.o: $(SRCDIR)/sof_firmware_embed.s $(SRCDIR)/Firmware/sof-cml.ri
	@echo "=== Embedding firmware ==="
	$(AS) $(ASFLAGS) -c $< -o $@

$(ICL_OBJDIR)/sof_firmware_embed.o: IclSOFAudio/sof_firmware_embed.s IclSOFAudio/Firmware/sof-icl.ri
	@echo "=== Embedding Ice Lake firmware ==="
	mkdir -p $(ICL_OBJDIR)
	$(AS) $(ASFLAGS) -c $< -o $@

clean:
	rm -rf $(KEXT_BUNDLE) $(OBJS) $(ICL_BUNDLE) build

.PHONY: all icl clean
