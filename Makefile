CC ?= gcc
AR ?= ar
CFLAGS ?= -Wall -Wextra -O2 -I.
ARFLAGS ?= rcs

LIB_NAME = libnvm_kv.a
TEST_BIN = nvm_kv_test

LIB_SRCS = nvm_kv.c nvm_kv_utils.c nvm_kv_stubs.c
LIB_OBJS = $(LIB_SRCS:.c=.o)

all: $(LIB_NAME) $(TEST_BIN)

$(LIB_NAME): $(LIB_OBJS)
	$(AR) $(ARFLAGS) $@ $^

%.o: %.c nvm_kv.h
	$(CC) $(CFLAGS) -c $< -o $@

$(TEST_BIN): main.o $(LIB_NAME)
	$(CC) $(CFLAGS) -o $@ main.o -L. -lnvm_kv

main.o: main.c nvm_kv.h
	$(CC) $(CFLAGS) -c $< -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -f $(LIB_OBJS) main.o $(LIB_NAME) $(TEST_BIN)

.PHONY: all test clean
