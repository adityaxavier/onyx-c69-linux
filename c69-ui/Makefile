# make LVGL=/path/to/lvgl DBUS=/path/to/dbus           native build, for the simulator
# make LVGL=... CC='zig cc -target aarch64-linux-musl' AR='zig ar' O=build-arm64
# make check LVGL=...
LVGL ?= ../lvgl
# A configured and built dbus 1.14 tree, for libdbus.
DBUS ?= ../dbus
O ?= build
CFLAGS ?= -O2 -g
AR ?= ar
W = -Wall -Wextra -Wno-format-truncation -Wno-missing-field-initializers
INC = -Iinclude -Iepdd -Idashboard -I$(LVGL) -I$(LVGL)/include -DLV_CONF_INCLUDE_SIMPLE
DBUS_INC = -I$(DBUS) -I$(DBUS_SRC)
DBUS_SRC ?= $(DBUS)

LV_SRC := $(shell find $(LVGL)/src -name '*.c')
LV_OBJ := $(patsubst $(LVGL)/%.c,$(O)/lvgl/%.o,$(LV_SRC))
UI_OBJ := $(patsubst %.c,$(O)/%.o,$(wildcard dashboard/*.c dashboard/fonts/*.c) client/c69_epd.c)

all: $(O)/c69-epdd $(O)/c69-epdctl $(O)/libc69epd.so $(O)/c69-dashboard $(O)/c69-touch-test

$(O)/c69-epdd: $(patsubst %.c,$(O)/%.o,$(wildcard epdd/*.c))
	$(CC) $(LDFLAGS) -o $@ $^
$(O)/c69-epdctl: $(O)/client/epdctl.o $(O)/client/c69_epd.o
	$(CC) $(LDFLAGS) -o $@ $^
$(O)/c69-touch-test: $(O)/tools/touch-test.o
	$(CC) $(LDFLAGS) -o $@ $^
$(O)/libc69epd.so: client/c69_epd.c include/c69_epd.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(W) -Iinclude -fPIC -shared -Wl,-soname,libc69epd.so -o $@ $<
$(O)/c69-dashboard: $(UI_OBJ) $(O)/liblvgl.a
	$(CC) $(LDFLAGS) -o $@ $^ $(DBUS)/dbus/.libs/libdbus-1.a -lm -lpthread
$(O)/liblvgl.a: $(LV_OBJ)
	@rm -f $@
	@$(AR) rcs $@ $^
$(O)/test_scan: tests/test_scan.c epdd/scan.c tests/upstream_encode.inc
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(W) $(INC) -o $@ tests/test_scan.c epdd/scan.c

$(O)/lvgl/%.o: $(LVGL)/%.c dashboard/lv_conf.h
	@mkdir -p $(@D)
	@$(CC) $(CFLAGS) -w -ffunction-sections $(INC) -c -o $@ $<
$(O)/dashboard/bt.o: INC += $(DBUS_INC)
$(O)/%.o: %.c $(wildcard include/*.h epdd/*.h dashboard/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(W) $(INC) -c -o $@ $<

$(O)/mock_%.so: tests/mock_%.c
	$(CC) $(CFLAGS) $(W) -fPIC -shared -o $@ $< -ldl

check: all $(O)/test_scan $(O)/mock_kernel.so $(O)/mock_touch.so
	$(O)/test_scan
	python3 -I tests/test_epdd.py $(O)
	python3 -I tests/test_drm.py $(O)
	python3 -I tests/test_touch.py $(O)
	python3 -I tests/test_dashboard.py $(O)
	python3 -I tests/test_files.py $(O)
	python3 -I tests/test_storage.py $(O)
	python3 -I tests/test_bluetooth.py $(O)  # needs dbus-daemon and dbus-next
clean:
	rm -rf $(O)
.PHONY: all check clean
