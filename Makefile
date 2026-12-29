# term_chat — portable hardened build for macOS, Linux and Windows (WSL)
#
#   make              release build -> ./chat
#   make DEBUG=1      -O0 -g with AddressSanitizer + UBSan
#   make CC=clang     pick a compiler (default: cc)
#   make test         crypto test vectors + end-to-end test (needs python3)
#   make DEBUG=1 test the same, under the sanitizers
#   make clean

CC      ?= cc
UNAME_S := $(shell uname -s 2>/dev/null || echo Unknown)

TARGET    := chat
SRC_DIR   := src
INC_DIR   := include
# Monocypher 4.0.3, unmodified: https://monocypher.org
LIB_DIR   := third_party/monocypher

# Separate object dirs so switching DEBUG=1 <-> release never links
# sanitizer objects into a release binary (or the reverse).
ifeq ($(DEBUG),1)
    BUILD_DIR := build/debug
else
    BUILD_DIR := build/release
endif

SRCS := $(wildcard $(SRC_DIR)/*.c)
LIBS := $(wildcard $(LIB_DIR)/*.c)
LIB_OBJS := $(LIBS:$(LIB_DIR)/%.c=$(BUILD_DIR)/%.o)
OBJS := $(SRCS:$(SRC_DIR)/%.c=$(BUILD_DIR)/%.o) $(LIB_OBJS)
DEPS := $(OBJS:.o=.d)

WARNINGS := -Wall -Wextra -Wconversion -Wshadow -Wformat=2 -Wformat-security \
            -Wnull-dereference -Wstrict-prototypes

ifeq ($(DEBUG),1)
    OPT      := -O0 -g3 -fno-omit-frame-pointer -fsanitize=address,undefined
    LDOPT    := -fsanitize=address,undefined
    FORTIFY  :=
else
    OPT      := -O2
    LDOPT    :=
    # Some distros (Ubuntu, Fedora) predefine _FORTIFY_SOURCE: undefine first
    # to avoid a redefinition warning.
    FORTIFY  := -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2
endif

# ---- per-platform settings ---------------------------------------------------
ifeq ($(UNAME_S),Darwin)
    # macOS (Apple clang + ld64). The GNU -z linker flags do not exist here
    # and PIE is already the default.
    PLATFORM_CPPFLAGS := -D_DARWIN_C_SOURCE
    PLATFORM_LDFLAGS  :=
else ifeq ($(UNAME_S),Linux)
    # Linux and WSL (WSL reports "Linux"). GCC or clang with GNU ld / lld.
    PLATFORM_CPPFLAGS := -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
    PLATFORM_LDFLAGS  := -Wl,-z,relro,-z,now -Wl,-z,noexecstack
else ifneq (,$(findstring MINGW,$(UNAME_S))$(findstring MSYS,$(UNAME_S)))
    $(error Native Windows is not supported (needs termios and POSIX sockets). Build inside WSL - see README.md)
else
    # Other POSIX systems (FreeBSD, Cygwin, ...): best effort.
    PLATFORM_CPPFLAGS := -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
    PLATFORM_LDFLAGS  :=
endif

ALL_CPPFLAGS := -I$(INC_DIR) -I$(LIB_DIR) $(PLATFORM_CPPFLAGS) $(FORTIFY) -MMD -MP $(CPPFLAGS)
ALL_CFLAGS   := -std=c11 $(OPT) $(WARNINGS) -pthread -fstack-protector-strong $(CFLAGS)
ALL_LDFLAGS  := -pthread $(LDOPT) $(PLATFORM_LDFLAGS) $(LDFLAGS)

# ---- rules -------------------------------------------------------------------
all: $(TARGET)

# A per-configuration stamp: switching DEBUG deletes the other stamp and
# creates this one, which is then newer than ./chat and forces a relink.
STAMP := $(BUILD_DIR)/.config

$(TARGET): $(OBJS) $(STAMP)
	$(CC) $(ALL_CFLAGS) $(OBJS) -o $@ $(ALL_LDFLAGS)

$(STAMP): | $(BUILD_DIR)
	rm -f build/*/.config
	touch $@

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(ALL_CPPFLAGS) $(ALL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: $(LIB_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(ALL_CPPFLAGS) $(ALL_CFLAGS) -c $< -o $@

$(BUILD_DIR):
	mkdir -p $@

$(BUILD_DIR)/crypto_test: tests/crypto_test.c $(BUILD_DIR)/cpace.o $(LIB_OBJS)
	$(CC) $(ALL_CPPFLAGS) $(ALL_CFLAGS) $^ -o $@ $(ALL_LDFLAGS)

test: $(TARGET) $(BUILD_DIR)/crypto_test
	$(BUILD_DIR)/crypto_test
	python3 tests/e2e_test.py ./$(TARGET)

clean:
	rm -rf build $(TARGET)

.PHONY: all test clean

-include $(DEPS)
