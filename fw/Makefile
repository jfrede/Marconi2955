CC ?= cc
CFLAGS ?= -O2 -g -std=c11 -Wall -Wextra
BUILD := build
EMU := ../emu
SRC := afcounter.c hal_common.c regmenu.c app.c bargraph.c control.c format.c gpib.c help.c keys.c leds.c level.c meter.c modulation.c overload.c params.c readings.c rfcounter.c scope.c screen.c selftest.c service.c settings.c synth.c tones.c tx.c $(EMU)/machine.c $(EMU)/cpu8085.c
HDR := level_table.h afcounter.h app.h bargraph.h control.h format.h gpib.h hal.h help.h keys.h leds.h level.h meter.h modulation.h overload.h params.h regs.h readings.h regmenu.h rfcounter.h scope.h screen.h selftest.h service.h settings.h synth.h tones.h tx.h

$(BUILD)/test_fw: $(SRC) host/test_fw.c $(HDR) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(SRC) host/test_fw.c -lm

# The front panel in a web browser.
panel: $(BUILD)/panel

$(BUILD)/panel: $(SRC) host/panel.c $(HDR) | $(BUILD)
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200809L -DPANEL_PAGE='"$(CURDIR)/host/panel.html"' -o $@ $(SRC) host/panel.c -lm

$(BUILD):
	mkdir -p $@

clean:
	rm -rf $(BUILD) generated

.PHONY: clean panel
