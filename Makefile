# =====================================================
# FlowTable Makefile
# Detects DPDK and ncurses using pkg-config
# =====================================================

# Executable name
APP = build/flowtable

# Compiler and standard flags
CC = gcc
CFLAGS = -O3 -g -Wall -Wextra -std=gnu11 -pthread -I./include -DALLOW_EXPERIMENTAL_API

# Query dependencies using pkg-config
DPDK_CFLAGS = $(shell pkg-config --cflags libdpdk)
DPDK_LIBS = $(shell pkg-config --libs libdpdk)

NCURSES_CFLAGS = $(shell pkg-config --cflags ncurses)
NCURSES_LIBS = $(shell pkg-config --libs ncurses)

# Combine flags
ALL_CFLAGS = $(CFLAGS) $(DPDK_CFLAGS) $(NCURSES_CFLAGS)
ALL_LIBS = $(DPDK_LIBS) $(NCURSES_LIBS)

# Sources and objects
SRCS = src/main.c \
       src/flow_table.c \
       src/dispatcher.c \
       src/worker.c \
       src/aging.c \
       src/spi_rules.c \
       src/app.c \
       src/app_args.c \
       src/utils.c \
       src/tui.c


OBJS = $(patsubst src/%.c, build/%.o, $(SRCS))

.PHONY: all clean tests directories

all: directories $(APP)

directories:
	@mkdir -p build

$(APP): $(OBJS)
	$(CC) $(OBJS) -o $(APP) $(ALL_LIBS)

build/%.o: src/%.c
	$(CC) $(ALL_CFLAGS) -c $< -o $@

# Tests building
tests: directories build/test_eal build/test_flow_table build/test_worker build/test_dispatcher build/test_spi_rules build/test_app_args
	@echo "Unit tests compiled successfully."

build/test_eal: tests/test_eal.c
	$(CC) $(ALL_CFLAGS) -DTEST_SUITE $^ -o $@ $(ALL_LIBS)

build/test_flow_table: tests/test_flow_table.c src/flow_table.c
	$(CC) $(ALL_CFLAGS) -DTEST_SUITE $^ -o $@ $(ALL_LIBS)

build/test_worker: tests/test_worker.c src/flow_table.c src/worker.c src/spi_rules.c
	$(CC) $(ALL_CFLAGS) -DTEST_SUITE $^ -o $@ $(ALL_LIBS)

build/test_dispatcher: tests/test_dispatcher.c src/flow_table.c src/dispatcher.c
	$(CC) $(ALL_CFLAGS) -DTEST_SUITE $^ -o $@ $(ALL_LIBS)

build/test_spi_rules: tests/test_spi_rules.c src/spi_rules.c
	$(CC) $(ALL_CFLAGS) -DTEST_SUITE $^ -o $@ $(ALL_LIBS)

build/test_app_args: tests/test_app_args.c src/app_args.c
	$(CC) $(ALL_CFLAGS) -DTEST_SUITE $^ -o $@ $(ALL_LIBS)


clean:
	rm -rf build
