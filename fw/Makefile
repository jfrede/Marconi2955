CC ?= cc
CFLAGS ?= -O2 -g -std=c11 -Wall -Wextra
BUILD := build
EMU := ../emu
SRC := adc.c afcounter.c ar488.c hal_common.c regmenu.c app.c bargraph.c control.c format.c gpib.c ham.c help.c keys.c leds.c level.c meter.c modulation.c overload.c params.c readings.c rfcounter.c scope.c screen.c selftest.c sensitivity.c service.c settings.c synth.c tones.c tx.c $(EMU)/machine.c $(EMU)/realtime.c $(EMU)/cpu8085.c
HDR := level_table.h adc.h afcounter.h app.h ar488.h bargraph.h control.h format.h gpib.h hal.h ham.h help.h keys.h leds.h level.h meter.h modulation.h overload.h params.h regs.h readings.h regmenu.h rfcounter.h scope.h screen.h selftest.h sensitivity.h service.h settings.h synth.h tones.h tx.h $(EMU)/machine.h $(EMU)/machine_internal.h $(EMU)/realtime.h $(EMU)/cpu8085.h

.DEFAULT_GOAL := $(BUILD)/test_fw

# The version on the HELP page. version.sh leaves the file alone while the version stays the same.
VERSION_H := $(BUILD)/version.h
CFLAGS_ALL = $(CFLAGS) -I$(BUILD)

$(VERSION_H): FORCE | $(BUILD)
	@sh version.sh $(CURDIR)/$@

FORCE:

$(BUILD)/test_fw: $(SRC) host/test_fw.c $(EMU)/script.c $(HDR) $(VERSION_H) $(EMU)/script.h | $(BUILD)
	$(CC) $(CFLAGS_ALL) -o $@ $(SRC) $(EMU)/script.c host/test_fw.c -lm

# The front panel in a web browser. PANEL_PAGE is where the program finds its page.
PANEL_PAGE ?= $(CURDIR)/host/panel.html

panel: $(BUILD)/panel

$(BUILD)/panel: $(SRC) host/panel.c $(HDR) $(VERSION_H) | $(BUILD)
	$(CC) $(CFLAGS_ALL) -D_POSIX_C_SOURCE=200809L -DPANEL_PAGE='"$(PANEL_PAGE)"' -o $@ $(SRC) host/panel.c $(LDFLAGS) -lm

$(BUILD):
	mkdir -p $@

clean:
	rm -rf $(BUILD) generated

.PHONY: clean panel FORCE
