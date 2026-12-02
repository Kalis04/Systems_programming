# Peer-to-peer chat in C on Linux
#
#   make          builds ./chat, and ./chat-gui if GTK 3 is installed
#   make gui      builds ./chat-gui (needs: sudo apt install libgtk-3-dev)
#   make debug    builds ./chat with AddressSanitizer
#   make clean

CC      ?= cc
CFLAGS  ?= -Wall -Wextra -std=c17 -O2 -g
CPPFLAGS += -D_DEFAULT_SOURCE

CORE_SRC = src/frame.c src/discovery.c src/peers.c src/filexfer.c src/chat.c
HEADERS  = $(wildcard src/*.h)

HAVE_GTK := $(shell pkg-config --exists gtk+-3.0 2>/dev/null && echo yes)

ifeq ($(HAVE_GTK),yes)
all: chat chat-gui
else
all: chat
	@echo "note: GTK 3 not found, only ./chat was built."
	@echo "      For the window version: sudo apt install libgtk-3-dev && make"
endif

chat: $(CORE_SRC) src/main_tui.c $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(CORE_SRC) src/main_tui.c

chat-gui: $(CORE_SRC) src/main_gui.c $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) $$(pkg-config --cflags gtk+-3.0) -o $@ \
	    $(CORE_SRC) src/main_gui.c $$(pkg-config --libs gtk+-3.0) -pthread

gui: chat-gui

debug: CFLAGS = -Wall -Wextra -std=c17 -O0 -g -fsanitize=address,undefined
debug: clean chat

clean:
	rm -f chat chat-gui

.PHONY: all gui debug clean
