# Convenience entry points.
.PHONY: all test wiiu-plugin wiiu-minimal clean

all: test

test:
	$(MAKE) -C wiiu/tests check

wiiu-plugin:
	$(MAKE) -C wiiu/plugin

wiiu-minimal:
	$(MAKE) -C wiiu/minimal

clean:
	$(MAKE) -C wiiu/tests clean
	$(MAKE) -C wiiu/plugin clean
	$(MAKE) -C wiiu/minimal clean
