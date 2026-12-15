# powerprofile
# See LICENSE file for copyright and license details.

VERSION  ?= 0.3.0
CC       ?= cc

CFLAGS ?= -Os
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic -Wpointer-arith -Wshadow -Wstrict-prototypes \
	-Wmissing-prototypes -Wold-style-definition -Wformat=2 -Wconversion -Wsign-conversion

CPPFLAGS += -MMD -MP -DVERSION=\"${VERSION}\"

PKG_CONFIG ?= pkg-config

# The X11 backend of `watch`: auto builds it when libX11 and libXrandr are
# found, X11=1 requires them, X11=0 leaves it out. Run `make clean` after
# changing it.
X11 ?= auto
ifeq ($(X11),auto)
X11 := $(shell $(PKG_CONFIG) --exists x11 xrandr 2>/dev/null && echo 1 || echo 0)
endif
ifeq ($(X11),1)
CPPFLAGS += -DWITH_X11 $(shell $(PKG_CONFIG) --cflags x11 xrandr 2>/dev/null)
X_LIBS   := $(shell $(PKG_CONFIG) --libs x11 xrandr 2>/dev/null)
ifeq ($(X_LIBS),)
X_LIBS := -lX11 -lXrandr
endif
endif

# NVML is loaded at run time, so the NVIDIA driver is not a build dependency.
LIBS := -ldl $(X_LIBS)

DEBUG_CFLAGS  := -g3 -O0 -fsanitize=address,undefined -fno-omit-frame-pointer
DEBUG_LDFLAGS := -fsanitize=address,leak,undefined

# -fanalyzer is GCC-only; enable it only when CC is gcc so `make debug`
# still works under clang.
ifneq (,$(findstring gcc,$(shell $(CC) --version 2>/dev/null)))
DEBUG_CFLAGS += -fanalyzer
endif

PREFIX      ?= /usr/local
MANPREFIX   ?= ${PREFIX}/share/man
SYSCONFDIR  ?= /etc
SYSTEMDDIR  ?= ${PREFIX}/lib/systemd/system
USERUNITDIR ?= ${PREFIX}/lib/systemd/user
UDEVDIR     ?= ${PREFIX}/lib/udev/rules.d
BASHCOMPDIR ?= ${PREFIX}/share/bash-completion/completions
ZSHCOMPDIR  ?= ${PREFIX}/share/zsh/site-functions
FISHCOMPDIR ?= ${PREFIX}/share/fish/vendor_completions.d
LIBEXECDIR  ?= ${PREFIX}/libexec

# who may change profiles without root, through powerprofile.socket
SOCKETGROUP ?= wheel

CPPFLAGS += -DLIBEXECDIR=\"$(LIBEXECDIR)\"

SRCDIR   := src
BUILDDIR := build
BINDIR   := $(BUILDDIR)/bin
OBJDIR   := $(BUILDDIR)/obj
DOCDIR   := docs

BIN := powerprofile

SRCS := powerprofile.c serve.c watch.c x11.c ec.c gpu.c ini.c utils.c
OBJS := $(SRCS:%.c=$(OBJDIR)/%.o)
DEPS := $(OBJS:.o=.d)

TARGET := $(BINDIR)/$(BIN)

COLOR  ?= 1
PRINTF ?= printf

ifeq ($(COLOR),0)
COLOR_RESET  :=
COLOR_GREEN  :=
COLOR_YELLOW :=
COLOR_BLUE   :=
COLOR_CYAN   :=
else
COLOR_RESET  := \033[0m
COLOR_GREEN  := \033[1;32m
COLOR_YELLOW := \033[1;33m
COLOR_BLUE   := \033[1;34m
COLOR_CYAN   := \033[1;36m
endif

all: $(TARGET)

debug: CFLAGS += $(DEBUG_CFLAGS)
debug: LDFLAGS += $(DEBUG_LDFLAGS)
debug: clean all

$(TARGET): $(OBJS) | $(BINDIR)
	@$(PRINTF) "$(COLOR_GREEN)Linking:$(COLOR_RESET) %s (x11: %s)\n" "$@" "$(X11)"
	@$(CC) $(LDFLAGS) -o $@ $(OBJS) $(LIBS)

$(OBJDIR)/%.o: $(SRCDIR)/%.c | $(OBJDIR)
	@$(PRINTF) "$(COLOR_BLUE)Compiling:$(COLOR_RESET) %s\n" "$@"
	@$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BINDIR) $(OBJDIR):
	@mkdir -p $@

clean:
	@$(PRINTF) "$(COLOR_YELLOW)Cleaning:$(COLOR_RESET) %s\n" "$(BUILDDIR)"
	@rm -rf $(BUILDDIR)

install: all
	@$(PRINTF) "$(COLOR_CYAN)Installing $(BIN) at:$(COLOR_RESET) %s\n" "$(DESTDIR)$(PREFIX)/bin"
	@install -Dm755 $(TARGET) $(DESTDIR)$(PREFIX)/bin/$(BIN)
	@install -Dm755 libexec/refresh-wlr $(DESTDIR)$(LIBEXECDIR)/$(BIN)/refresh-wlr
	@install -d $(DESTDIR)$(MANPREFIX)/man1 $(DESTDIR)$(MANPREFIX)/man5
	@sed -e "s/VERSION/$(VERSION)/g" -e "s|@LIBEXECDIR@|$(LIBEXECDIR)|g" < $(DOCDIR)/$(BIN).1 > $(DESTDIR)$(MANPREFIX)/man1/$(BIN).1
	@sed "s/VERSION/$(VERSION)/g" < $(DOCDIR)/$(BIN).conf.5 > $(DESTDIR)$(MANPREFIX)/man5/$(BIN).conf.5
	@chmod 644 $(DESTDIR)$(MANPREFIX)/man1/$(BIN).1 $(DESTDIR)$(MANPREFIX)/man5/$(BIN).conf.5
	@$(PRINTF) "$(COLOR_CYAN)Installing systemd units and udev rule at:$(COLOR_RESET) %s\n" "$(DESTDIR)$(SYSTEMDDIR)"
	@install -d $(DESTDIR)$(SYSTEMDDIR) $(DESTDIR)$(UDEVDIR)
	@sed "s|@BINDIR@|$(PREFIX)/bin|g" < systemd/$(BIN).service \
		> $(DESTDIR)$(SYSTEMDDIR)/$(BIN).service
	@sed -e "s|@BINDIR@|$(PREFIX)/bin|g" < systemd/$(BIN)@.service \
		> $(DESTDIR)$(SYSTEMDDIR)/$(BIN)@.service
	@sed -e "s|@SOCKETGROUP@|$(SOCKETGROUP)|g" < systemd/$(BIN).socket \
		> $(DESTDIR)$(SYSTEMDDIR)/$(BIN).socket
	@sed "s|@BINDIR@|$(PREFIX)/bin|g" < udev/99-$(BIN).rules \
		> $(DESTDIR)$(UDEVDIR)/99-$(BIN).rules
	@chmod 644 $(DESTDIR)$(SYSTEMDDIR)/$(BIN).service $(DESTDIR)$(SYSTEMDDIR)/$(BIN)@.service \
		$(DESTDIR)$(SYSTEMDDIR)/$(BIN).socket $(DESTDIR)$(UDEVDIR)/99-$(BIN).rules
	@$(PRINTF) "$(COLOR_CYAN)Installing systemd user unit at:$(COLOR_RESET) %s\n" "$(DESTDIR)$(USERUNITDIR)"
	@install -d $(DESTDIR)$(USERUNITDIR)
	@sed "s|@BINDIR@|$(PREFIX)/bin|g" < systemd/$(BIN)-watch.service \
		> $(DESTDIR)$(USERUNITDIR)/$(BIN)-watch.service
	@chmod 644 $(DESTDIR)$(USERUNITDIR)/$(BIN)-watch.service
	@$(PRINTF) "$(COLOR_CYAN)Installing config at:$(COLOR_RESET) %s\n" "$(DESTDIR)$(SYSCONFDIR)/$(BIN).conf"
	@test -e $(DESTDIR)$(SYSCONFDIR)/$(BIN).conf \
		|| install -Dm644 conf/$(BIN).conf $(DESTDIR)$(SYSCONFDIR)/$(BIN).conf
	@install -Dm644 completions/$(BIN).bash $(DESTDIR)$(BASHCOMPDIR)/$(BIN)
	@install -Dm644 completions/_$(BIN)     $(DESTDIR)$(ZSHCOMPDIR)/_$(BIN)
	@install -Dm644 completions/$(BIN).fish $(DESTDIR)$(FISHCOMPDIR)/$(BIN).fish
	@$(PRINTF) "\n$(COLOR_GREEN)Installed.$(COLOR_RESET) Now edit $(SYSCONFDIR)/$(BIN).conf and run:\n"
	@$(PRINTF) "    sudo systemctl daemon-reload\n"
	@$(PRINTF) "    sudo systemctl enable $(BIN) && sudo systemctl enable --now $(BIN).socket\n"
	@$(PRINTF) "    sudo udevadm control --reload\n"
	@$(PRINTF) "and, as yourself, in a graphical session:\n"
	@$(PRINTF) "    systemctl --user daemon-reload\n"
	@$(PRINTF) "    systemctl --user enable --now $(BIN)-watch\n"

# the config file is left in place
uninstall:
	@$(PRINTF) "$(COLOR_CYAN)Uninstalling $(BIN) from:$(COLOR_RESET) %s\n" "$(DESTDIR)$(PREFIX)/bin"
	@rm -f $(DESTDIR)$(PREFIX)/bin/$(BIN)
	@rm -rf $(DESTDIR)$(LIBEXECDIR)/$(BIN)
	@rm -f $(DESTDIR)$(MANPREFIX)/man1/$(BIN).1 $(DESTDIR)$(MANPREFIX)/man5/$(BIN).conf.5
	@rm -f $(DESTDIR)$(SYSTEMDDIR)/$(BIN).service $(DESTDIR)$(SYSTEMDDIR)/$(BIN)@.service \
	       $(DESTDIR)$(SYSTEMDDIR)/$(BIN).socket $(DESTDIR)$(UDEVDIR)/99-$(BIN).rules
	@rm -f $(DESTDIR)$(USERUNITDIR)/$(BIN)-watch.service
	@rm -f $(DESTDIR)$(BASHCOMPDIR)/$(BIN) $(DESTDIR)$(ZSHCOMPDIR)/_$(BIN) \
	       $(DESTDIR)$(FISHCOMPDIR)/$(BIN).fish

TESTSDIR := $(SRCDIR)/tests
TESTDIR  := $(BUILDDIR)/tests
TESTROOT := $(TESTDIR)/root
TESTSAN  := -g3 -O0 -fsanitize=address,undefined -fno-omit-frame-pointer
TESTCFLAGS := $(filter-out -Os,$(CFLAGS)) $(TESTSAN) $(DEBUG_LDFLAGS) -I$(SRCDIR)

TEST_EC     := $(TESTDIR)/test-ec
TEST_EC_SRC := $(TESTSDIR)/test-ec.c $(SRCDIR)/ec.c $(SRCDIR)/utils.c

# A synthetic sysfs tree, so the validation rules can be tested on any
# machine rather than only on a supported MSI laptop. Rebuilt on every run:
# the tests write to it, so a second run must not start from the first one's
# leftovers.
$(TESTROOT):
	@rm -rf $(TESTROOT)
	@mkdir -p $(TESTROOT)/platform/msi-ec/cpu $(TESTROOT)/platform/msi-ec/gpu \
		$(TESTROOT)/platform/msi-ec/leds/platform::mute \
		$(TESTROOT)/platform/msi-ec/leds/msiacpi::kbd_backlight \
		$(TESTROOT)/supply/BAT1
	@printf 'comfort\n'                     > $(TESTROOT)/platform/msi-ec/shift_mode
	@printf 'eco\ncomfort\nsport\nturbo\n'  > $(TESTROOT)/platform/msi-ec/available_shift_modes
	@printf 'auto\n'                        > $(TESTROOT)/platform/msi-ec/fan_mode
	@printf 'auto\nsilent\nadvanced\n'      > $(TESTROOT)/platform/msi-ec/available_fan_modes
	@printf 'off\n'                         > $(TESTROOT)/platform/msi-ec/cooler_boost
	@printf 'off\n'                         > $(TESTROOT)/platform/msi-ec/super_battery
	@printf 'left\n'                        > $(TESTROOT)/platform/msi-ec/fn_key
	@printf '55\n'                          > $(TESTROOT)/platform/msi-ec/cpu/realtime_temperature
	@printf '2200\n'                        > $(TESTROOT)/platform/msi-ec/cpu/realtime_fan_speed
	@printf '60\n'                          > $(TESTROOT)/platform/msi-ec/gpu/realtime_temperature
	@printf '0\n'                           > $(TESTROOT)/platform/msi-ec/gpu/realtime_fan_speed
	@printf '0\n'                           > $(TESTROOT)/platform/msi-ec/leds/platform::mute/brightness
	@printf '1\n'                           > $(TESTROOT)/platform/msi-ec/leds/platform::mute/max_brightness
	@printf '0\n'                           > $(TESTROOT)/platform/msi-ec/leds/msiacpi::kbd_backlight/brightness
	@printf '3\n'                           > $(TESTROOT)/platform/msi-ec/leds/msiacpi::kbd_backlight/max_brightness
	@printf '60\n'                          > $(TESTROOT)/supply/BAT1/charge_control_start_threshold
	@printf '100\n'                         > $(TESTROOT)/supply/BAT1/charge_control_end_threshold
	@printf '87\n'                          > $(TESTROOT)/supply/BAT1/capacity
	@printf 'Discharging\n'                 > $(TESTROOT)/supply/BAT1/status

test: $(TESTROOT)
	@$(PRINTF) "$(COLOR_BLUE)Testing:$(COLOR_RESET) %s\n" "$(TEST_EC)"
	@$(CC) $(TESTCFLAGS) \
		-DEC_PLATFORM_DIR='"$(TESTROOT)/platform/msi-ec"' \
		-DEC_SUPPLY_DIR='"$(TESTROOT)/supply"' \
		-DTESTROOT='"$(TESTROOT)"' \
		-o $(TEST_EC) $(TEST_EC_SRC)
	@$(TEST_EC)
	@$(PRINTF) "$(COLOR_BLUE)Testing:$(COLOR_RESET) %s\n" "$(TESTSDIR)/test-profile.sh"
	@CC="$(CC)" CFLAGS="$(TESTCFLAGS)" sh $(TESTSDIR)/test-profile.sh $(TESTDIR)
	@$(PRINTF) "$(COLOR_BLUE)Testing:$(COLOR_RESET) %s\n" "$(TESTSDIR)/test-refresh-wlr.sh"
	@sh $(TESTSDIR)/test-refresh-wlr.sh $(TESTDIR)

-include $(DEPS)

.PHONY: all debug clean install uninstall test $(TESTROOT)
