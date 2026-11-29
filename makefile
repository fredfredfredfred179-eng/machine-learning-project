include ../Make.defines

PROGS =	server client
PKG_CONFIG ?= pkg-config
GTK_CFLAGS = $(shell $(PKG_CONFIG) --cflags gtk4)
GTK_LIBS = $(shell $(PKG_CONFIG) --libs gtk4)
CLIENT_COPY_SOURCES = client_copy.c client_copy_ui.c client_copy_message.c
CLIENT_COPY_HEADERS = client_copy_ui.h client_copy_message.h

.PHONY: all clean check-gtk test-client-copy test-client-copy-ui

all:	${PROGS}

server:	server.o
		${CC} ${CFLAGS} -o $@ server.o ${LIBS}
client: client.o
		${CC} ${CFLAGS} -o $@ client.o ${LIBS}

check-gtk:
	@$(PKG_CONFIG) --exists 'gtk4 >= 4.12' || { echo "Install libgtk-4-dev and pkg-config (GTK >= 4.12 required)."; exit 1; }

client_copy: $(CLIENT_COPY_SOURCES) $(CLIENT_COPY_HEADERS) | check-gtk
	$(CC) $(CFLAGS) $(GTK_CFLAGS) -o $@ $(CLIENT_COPY_SOURCES) $(GTK_LIBS) $(LIBS)


clean:
		rm -f ${PROGS} client_copy tests/client_copy_test tests/client_copy_ui_test ${CLEANFILES}
