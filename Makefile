PREFIX  ?= /usr/local
CC      ?= clang
CFLAGS  ?= -O2
WARN     = -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers
LIBS     = -framework AudioToolbox -framework CoreAudio
THEMES   = bridge reactor droid void

blipterm: blipterm.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $(WARN) -o $@ blipterm.c $(LDFLAGS) $(LIBS)

build/blipterm-asan: blipterm.c
	mkdir -p build
	$(CC) -g -O1 -fsanitize=address,undefined $(WARN) -o $@ blipterm.c $(LIBS)

install: blipterm
	install -d "$(DESTDIR)$(PREFIX)/bin"
	install -m 755 blipterm "$(DESTDIR)$(PREFIX)/bin/blipterm"

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/bin/blipterm"

test: blipterm
	python3 tests/run.py ./blipterm

test-asan: build/blipterm-asan
	python3 tests/run.py build/blipterm-asan

# Sound previews linked from the README
previews: blipterm
	mkdir -p build docs
	for t in $(THEMES); do \
	  ./blipterm --theme $$t --volume 55 --render build/$$t.wav && \
	  afconvert -f m4af -d aac -b 128000 build/$$t.wav docs/$$t.m4a || exit 1; done

clean:
	rm -rf blipterm build

.PHONY: install uninstall test test-asan previews clean
