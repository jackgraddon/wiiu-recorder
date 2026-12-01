# Mac preview of the viewer: the same source built with desktop SDL2 (brew install sdl2 sdl2_ttf), reading
# recordings from ../../../dist/rec instead of the SD card.  make -C wiiu/viewer/desktop run
REC   ?= $(abspath ../../../dist/rec)
CFLAGS = -O1 -g -Wall -Iinclude -I../../../codec/include $(shell sdl2-config --cflags) -DROOT='"$(REC)"' \
         -Dmemalign\(a,n\)=aligned_alloc\(a,n\)
LIBS   = $(shell sdl2-config --libs) -lSDL2_ttf
viewer-preview: ../source/main.c ../source/library.c ../source/ui.c ../source/player.c ../source/codec_impl.c stubs.c ../source/viewer.h
	cc $(CFLAGS) -o $@ $(filter %.c,$^) $(LIBS)
run: viewer-preview
	./viewer-preview
clean:
	rm -f viewer-preview
.PHONY: run clean
