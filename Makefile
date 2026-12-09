# gcremote for the GameCube: devkitPPC + libogc2 (https://github.com/extremscorner/libogc2)
.SUFFIXES:
ifeq ($(strip $(DEVKITPPC)),)
$(error "Please set DEVKITPPC in your environment. export DEVKITPPC=<path to>devkitPPC")
endif

include $(DEVKITPRO)/libogc2/gamecube_rules

TARGET   := gcremote
BUILD    := build
SOURCES  := source
WOLFSSL  := lib/wolfssl
WOLFSSH  := lib/wolfssh

DEFS     := -DWOLFSSL_USER_SETTINGS -DWOLFSSH_USER_SETTINGS
CFLAGS    = -g -O2 -Wall -Wno-format-truncation -fno-strict-aliasing $(MACHDEP) $(INCLUDE) $(DEFS)
LDFLAGS   = -g $(MACHDEP) -Wl,-Map,$(notdir $@).map,--wrap=smb2_process_ioctl_request_variable,--wrap=smb2_accept_connection_async
LIBS     := -L$(TOPDIR)/$(BUILD) -lgcssh -lsmb2 -lz -ldb -lbba -lfat -logc -lm

ifneq ($(BUILD),$(notdir $(CURDIR)))

export TOPDIR  := $(CURDIR)
export OUTPUT  := $(CURDIR)/$(TARGET)
export VPATH   := $(CURDIR)/$(SOURCES)
export DEPSDIR := $(CURDIR)/$(BUILD)
export LD      := $(CC)
export OFILES  := $(patsubst %.c,%.o,$(notdir $(wildcard $(SOURCES)/*.c))) $(patsubst %.S,%.o,$(notdir $(wildcard $(SOURCES)/*.S))) gba_mb.o gba_mb_sio.o gbdump.o config_example.o
export INCLUDE := -I$(CURDIR)/$(SOURCES) -I$(CURDIR)/$(WOLFSSL) -I$(CURDIR)/$(WOLFSSH) -I$(CURDIR)/$(BUILD) -I$(LIBOGC_INC) $(foreach dir,$(PORTLIBS),-I$(dir)/include)
export LIBPATHS := -L$(LIBOGC_LIB) $(foreach dir,$(PORTLIBS),-L$(dir)/lib)

# wolfCrypt + wolfSSH as one static library
WOLF_SKIP := misc evp benchmark
CRYPT_C   := $(filter-out $(addprefix $(WOLFSSL)/wolfcrypt/src/,$(addsuffix .c,$(WOLF_SKIP))) \
               $(wildcard $(WOLFSSL)/wolfcrypt/src/async*.c) $(wildcard $(WOLFSSL)/wolfcrypt/src/*_asm.c) \
               $(wildcard $(WOLFSSL)/wolfcrypt/src/*_test.c),$(wildcard $(WOLFSSL)/wolfcrypt/src/*.c))
SSH_C     := $(addprefix $(WOLFSSH)/src/,internal.c ssh.c io.c log.c port.c keygen.c ossh.c)
TLS_C     := $(addprefix $(WOLFSSL)/src/,internal.c wolfio.c keys.c ssl.c tls.c tls13.c)
WOLF_O    := $(patsubst $(WOLFSSL)/wolfcrypt/src/%.c,$(BUILD)/wolf/crypt_%.o,$(CRYPT_C)) \
             $(patsubst $(WOLFSSH)/src/%.c,$(BUILD)/wolf/ssh_%.o,$(SSH_C)) \
             $(patsubst $(WOLFSSL)/src/%.c,$(BUILD)/wolf/tls_%.o,$(TLS_C))
WOLF_FLAGS = -O2 -g $(MACHDEP) -ffunction-sections -fdata-sections $(DEFS) -I$(SOURCES) -I$(WOLFSSL) -I$(WOLFSSH) -I$(LIBOGC_INC) -Wno-cpp

.PHONY: all clean dist

# The version of the build (nothing in the sources holds a release number): tools/version.sh is the one place that decides it.
# GCREMOTE_VERSION is the nearest git tag without the leading v (0.0.0-unknown without git or tag, a zip of the sources), GIT_HASH the short commit,
# BUILD_MARK is empty for a release build (HEAD is exactly that tag and the tree is clean) and "+" for every other build.
# All three can be given from outside (local/build.sh and CI do: the chroot has no git).
# They go into build/buildinfo.h, which only changes when the text changes, so main.c is recompiled exactly when one of them changed.
ifeq ($(origin GCREMOTE_VERSION),undefined)
GCREMOTE_VERSION := $(shell tools/version.sh version)
endif
ifeq ($(origin GIT_HASH),undefined)
GIT_HASH := $(shell tools/version.sh hash)
endif
ifeq ($(origin BUILD_MARK),undefined)
BUILD_MARK := $(shell tools/version.sh mark)
endif

$(BUILD)/buildinfo.h: FORCE
	@mkdir -p $(BUILD)
	@printf '#define VERSION "%s"\n#define GIT_HASH "%s"\n#define BUILD_MARK "%s"\n' '$(GCREMOTE_VERSION)' '$(GIT_HASH)' '$(BUILD_MARK)' > $@.new
	@cmp -s $@.new $@ || mv $@.new $@
.PHONY: FORCE
FORCE:

all: $(BUILD)/libgcssh.a $(BUILD)/gba_mb.s $(BUILD)/gba_mb_sio.s $(BUILD)/gbdump.s $(BUILD)/config_example.s $(BUILD)/buildinfo.h
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

$(BUILD)/wolf/crypt_%.o: $(WOLFSSL)/wolfcrypt/src/%.c $(SOURCES)/user_settings.h
	@mkdir -p $(dir $@)
	@echo $(notdir $<)
	@$(CC) $(WOLF_FLAGS) -c $< -o $@

$(BUILD)/wolf/ssh_%.o: $(WOLFSSH)/src/%.c $(SOURCES)/user_settings.h
	@mkdir -p $(dir $@)
	@echo $(notdir $<)
	@$(CC) $(WOLF_FLAGS) -c $< -o $@

$(BUILD)/wolf/tls_%.o: $(WOLFSSL)/src/%.c $(SOURCES)/user_settings.h
	@mkdir -p $(dir $@)
	@echo $(notdir $<)
	@$(CC) $(WOLF_FLAGS) -c $< -o $@

$(BUILD)/libgcssh.a: $(WOLF_O)
	@rm -f $@
	@$(AR) rcs $@ $^

# the program sent to a GBA on the link cable (devkitARM)
ARMBIN := $(DEVKITPRO)/devkitARM/bin/arm-none-eabi-
# the programs sent to a GBA: over the link cable (main.c) and inside a Game Boy Player (sio.c)
GBA_SHARED := gba/cart.c gba/libsave.c
$(BUILD)/gba_mb.s $(BUILD)/gba_mb_sio.s: $(wildcard gba/*.c gba/*.h) source/gbpsio.h source/theme.h source/tvfont.h
	@mkdir -p $(BUILD)
	@echo $(notdir $@)
	@$(ARMBIN)gcc -mthumb -mthumb-interwork -mcpu=arm7tdmi -O2 -Wall -specs=gba_mb.specs \
		$(if $(findstring sio,$@),gba/sio.c,gba/main.c) $(GBA_SHARED) -o $(@:.s=.elf)
	@$(ARMBIN)objcopy -O binary $(@:.s=.elf) $(@:.s=.gba)
	@bin2s -a 32 $(@:.s=.gba) > $@

# the default config.ini (package/config-example.ini, also in the release zip), with a NUL behind it, as a C string
$(BUILD)/config_example.ini: package/config-example.ini
	@mkdir -p $(BUILD)
	@{ cat $<; printf '\0'; } > $@
$(BUILD)/config_example.s: $(BUILD)/config_example.ini
	@bin2s -a 32 $< > $@

# the Game Boy program for the Player (gb/gbdump.asm, assembled with RGBDS into gb/gbdump.bin)
$(BUILD)/gbdump.s: gb/gbdump.bin
	@mkdir -p $(BUILD)
	@echo $(notdir $@)
	@bin2s -a 32 $< > $@

# release files: gcremote-<version>.zip (apps/gcremote/default.dol + opening.bnr) and gcremote.dol for update
dist: all
	@rm -rf $(BUILD)/dist && mkdir -p $(BUILD)/dist/apps/$(TARGET)
	@cp $(TARGET).dol $(BUILD)/dist/apps/$(TARGET)/default.dol
	@cp package/opening.bnr package/config-example.ini $(BUILD)/dist/apps/$(TARGET)/
	@rm -f $(TARGET)-$(GCREMOTE_VERSION).zip
	@cd $(BUILD)/dist && zip -qr ../../$(TARGET)-$(GCREMOTE_VERSION).zip apps
	@echo $(TARGET)-$(GCREMOTE_VERSION).zip

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(OUTPUT).elf $(OUTPUT).dol

else

DEPENDS := $(OFILES:.o=.d)

$(OUTPUT).dol: $(OUTPUT).elf
$(OUTPUT).elf: $(OFILES) $(TOPDIR)/$(BUILD)/libgcssh.a

-include $(DEPENDS)

endif
