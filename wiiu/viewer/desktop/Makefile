# Mac preview of the viewer: the same source built with desktop SDL2 (brew install sdl2 sdl2_ttf), reading
# recordings from ../../../dist/rec instead of the SD card.  make -C wiiu/viewer/desktop run
REC   ?= $(abspath ../../../dist/rec)
CFLAGS = -O1 -g -Wall -Iinclude -I../../../codec/include $(shell sdl2-config --cflags) -DROOT='"$(REC)"' \
         -Dmemalign\(a,n\)=aligned_alloc\(a,n\)
LIBS   = $(shell sdl2-config --libs) -lSDL2_ttf -lSDL2_image
viewer-preview: ../source/main.c ../source/library.c ../source/ui.c ../source/player.c ../source/codec_impl.c ../source/icons.c stubs.c ../source/viewer.h ../source/icon_assets.h
	cc $(CFLAGS) -o $@ $(filter %.c,$^) $(LIBS)
run: viewer-preview
	./viewer-preview
# Rebuilds ../source/icon_assets.h from ../assets/icons/*.svg
icons: make_icons.c
	cc -O1 $(shell sdl2-config --cflags) -o make-icons make_icons.c $(shell sdl2-config --libs) -lSDL2_image
	./make-icons
# Brand images (icon + splash). FONT: the Wii U system font, copied from the console (see docs).
FONT ?= ../../../dist/sysdump/fonts/CafeStd.ttf
brand: make_brand.c
	cc -O1 $(shell sdl2-config --cflags) -o make-brand make_brand.c $(shell sdl2-config --libs) -lSDL2_image -lSDL2_ttf
	./make-brand $(FONT)
clean:
	rm -f viewer-preview
.PHONY: run clean icons
