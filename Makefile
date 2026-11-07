# term_chat — portable hardened build for macOS, Linux and Windows (WSL)
#
#   make              release build -> ./chat
#   make DEBUG=1      -O0 -g with AddressSanitizer + UBSan
#   make CC=clang     pick a compiler (default: cc)
#   make test         end-to-end test (needs python3)
#   make clean

CC      ?= cc
UNAME_S := $(shell uname -s 2>/dev/null || echo Unknown)

TARGET    := chat
SRC_DIR   := src
INC_DIR   := include
BUILD_DIR := build

SRCS := $(wildcard $(SRC_DIR)/*.c)
OBJS := $(SRCS:$(SRC_DIR)/%.c=$(BUILD_DIR)/%.o)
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

ALL_CPPFLAGS := -I$(INC_DIR) $(PLATFORM_CPPFLAGS) $(FORTIFY) -MMD -MP $(CPPFLAGS)
ALL_CFLAGS   := -std=c11 $(OPT) $(WARNINGS) -pthread -fstack-protector-strong $(CFLAGS)
ALL_LDFLAGS  := -pthread $(LDOPT) $(PLATFORM_LDFLAGS) $(LDFLAGS)

# ---- rules -------------------------------------------------------------------
all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(ALL_CFLAGS) $^ -o $@ $(ALL_LDFLAGS)

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(ALL_CPPFLAGS) $(ALL_CFLAGS) -c $< -o $@

$(BUILD_DIR):
	mkdir -p $@

test: $(TARGET)
	python3 tests/e2e_test.py ./$(TARGET)

clean:
	rm -rf $(BUILD_DIR) $(TARGET)

.PHONY: all test clean

-include $(DEPS)
