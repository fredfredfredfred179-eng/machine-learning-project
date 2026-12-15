include ../../Make.defines

CPPFLAGS += -I../../lib

PROGS = server client

PKG_CONFIG ?= pkg-config

MYSQL_CFLAGS := $(shell $(PKG_CONFIG) --cflags mysqlclient 2>/dev/null)
MYSQL_LIBS := $(shell $(PKG_CONFIG) --libs mysqlclient 2>/dev/null)

GTK_CFLAGS := $(shell $(PKG_CONFIG) --cflags gtk4)
GTK_LIBS := $(shell $(PKG_CONFIG) --libs gtk4)

CLIENT_COPY_SOURCES = client_copy.c client_copy_ui.c client_copy_message.c
CLIENT_COPY_HEADERS = client_copy_ui.h client_copy_message.h

all: $(PROGS) client_copy

server: server.o
	$(CC) $(CFLAGS) -o $@ server.o ../../libunp.a $(MYSQL_LIBS) -lpthread

server.o: server.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(MYSQL_CFLAGS) -c server.c

client: client.o
	$(CC) $(CFLAGS) -o $@ client.o ../../libunp.a -lpthread

client.o: client.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c client.c

check-gtk:
	@$(PKG_CONFIG) --exists 'gtk4 >= 4.0' || { echo "Install libgtk-4-dev"; exit 1; }

client_copy: $(CLIENT_COPY_SOURCES) $(CLIENT_COPY_HEADERS) | check-gtk
	$(CC) $(CPPFLAGS) $(CFLAGS) $(GTK_CFLAGS) -o $@ $(CLIENT_COPY_SOURCES) ../../libunp.a $(GTK_LIBS) -lpthread

clean:
	rm -f server client client_copy *.o