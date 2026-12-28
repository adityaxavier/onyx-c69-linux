# make LVGL=/path/to/lvgl           native build, for the simulator
# make LVGL=... CC='zig cc -target aarch64-linux-musl' AR='zig ar' O=build-arm64
# make check LVGL=... ENGINE=/path/to/chrome-headless-shell
# The display client, buttons, touch and fonts come from ../c69-ui.
LVGL ?= ../../lvgl
UI ?= ../c69-ui
O ?= build
CFLAGS ?= -O2 -g
AR ?= ar
ENGINE ?= /usr/bin/chromium-headless-shell
W = -Wall -Wextra -Wno-format-truncation -Wno-missing-field-initializers
INC = -Isrc -I$(O) -I$(UI)/include -I$(UI)/dashboard -I$(LVGL) -I$(LVGL)/src \
	-I$(LVGL)/include -Ithird_party/cjson -DLV_CONF_INCLUDE_SIMPLE

LV_OBJ := $(patsubst $(LVGL)/%.c,$(O)/lvgl/%.o,$(shell find $(LVGL)/src -name '*.c'))
OBJ := $(patsubst %.c,$(O)/%.o,$(wildcard src/*.c src/fonts/*.c) third_party/cjson/cJSON.c)
UI_OBJ := $(patsubst %,$(O)/ui/%.o,client/c69_epd dashboard/input \
	dashboard/fonts/font_small dashboard/fonts/font_body dashboard/fonts/font_title)

$(O)/c69-browser-ui: $(OBJ) $(UI_OBJ) $(O)/liblvgl.a
	$(CC) $(LDFLAGS) -o $@ $^ -lm
$(O)/liblvgl.a: $(LV_OBJ)
	@rm -f $@
	@$(AR) rcs $@ $^
$(O)/helper_js.h: src/helper.js
	@mkdir -p $(@D)
	(echo 'static const char helper_js[] ='; \
	 sed 's/\\/\\\\/g; s/"/\\"/g; s/^/"/; s/$$/\\n"/' $<; echo ';') > $@
$(O)/src/page.o: $(O)/helper_js.h
$(O)/lvgl/%.o: $(LVGL)/%.c src/lv_conf.h $(UI)/dashboard/lv_conf.h
	@mkdir -p $(@D)
	@$(CC) $(CFLAGS) -w -ffunction-sections $(INC) -c -o $@ $<
$(O)/ui/%.o: $(UI)/%.c src/lv_conf.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(W) $(INC) -c -o $@ $<
$(O)/%.o: %.c $(wildcard src/*.h $(UI)/include/*.h $(UI)/dashboard/input.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(W) $(INC) -c -o $@ $<

check: $(O)/c69-browser-ui
	python3 -I tests/run.py --app $(O)/c69-browser-ui --engine $(ENGINE)
clean:
	rm -rf $(O)
.PHONY: check clean
