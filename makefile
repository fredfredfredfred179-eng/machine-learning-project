include ../Make.defines

CPPFLAGS += -I../lib

PROGS = server client

PKG_CONFIG ?= pkg-config

MYSQL_CFLAGS := $(shell $(PKG_CONFIG) --cflags mysqlclient 2>/dev/null)
MYSQL_LIBS := $(shell $(PKG_CONFIG) --libs mysqlclient 2>/dev/null)

GTK_CFLAGS := $(shell $(PKG_CONFIG) --cflags gtk4)
GTK_LIBS := $(shell $(PKG_CONFIG) --libs gtk4)
GLIB_CFLAGS := $(shell $(PKG_CONFIG) --cflags glib-2.0)
GLIB_LIBS := $(shell $(PKG_CONFIG) --libs glib-2.0)

CLIENT_COPY_SOURCES = client_copy.c client_copy_ui.c client_copy_message.c
CLIENT_COPY_HEADERS = client_copy_ui.h client_copy_message.h
REGRESSION_TESTS = tests/server_result_test tests/client_copy_result_test tests/client_copy_login_test tests/client_lobby_test

.PHONY: all clean check-gtk test-regressions

all: $(PROGS) client_copy

server: server.o
	$(CC) $(CFLAGS) -o $@ server.o ../libunp.a $(MYSQL_LIBS) -lpthread

server.o: server.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(MYSQL_CFLAGS) -c server.c

client: client.o
	$(CC) $(CFLAGS) -o $@ client.o ../libunp.a -lpthread

client.o: client.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c client.c

check-gtk:
	@$(PKG_CONFIG) --exists 'gtk4 >= 4.0' || { echo "Install libgtk-4-dev"; exit 1; }

client_copy: $(CLIENT_COPY_SOURCES) $(CLIENT_COPY_HEADERS) | check-gtk
	$(CC) $(CPPFLAGS) $(CFLAGS) $(GTK_CFLAGS) -o $@ $(CLIENT_COPY_SOURCES) ../libunp.a $(GTK_LIBS) -lpthread

tests/server_result_test: tests/server_result_test.c server.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(GLIB_CFLAGS) $(MYSQL_CFLAGS) -o $@ $< ../libunp.a $(GLIB_LIBS) $(MYSQL_LIBS) -lpthread -Wl,--wrap=mysql_init,--wrap=mysql_real_connect,--wrap=mysql_ping,--wrap=mysql_close,--wrap=mysql_query,--wrap=mysql_affected_rows,--wrap=mysql_store_result,--wrap=mysql_fetch_row,--wrap=mysql_free_result,--wrap=mysql_real_escape_string,--wrap=mysql_num_rows,--wrap=Bind

tests/client_copy_result_test: tests/client_copy_result_test.c client_copy_message.c client_copy_message.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(GLIB_CFLAGS) -o $@ tests/client_copy_result_test.c client_copy_message.c ../libunp.a $(GLIB_LIBS) -lpthread

tests/client_copy_login_test: tests/client_copy_login_test.c client_copy_ui.c client_copy_message.c $(CLIENT_COPY_HEADERS) | check-gtk
	$(CC) $(CPPFLAGS) $(CFLAGS) $(GTK_CFLAGS) -o $@ tests/client_copy_login_test.c client_copy_message.c ../libunp.a $(GTK_LIBS) -lpthread -Wl,--wrap=client_copy_message_connect

tests/client_lobby_test: tests/client_lobby_test.c client.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(GLIB_CFLAGS) -o $@ $< ../libunp.a $(GLIB_LIBS) -lpthread

test-regressions: $(REGRESSION_TESTS)
	./tests/server_result_test
	./tests/client_copy_result_test
	./tests/client_copy_login_test
	./tests/client_lobby_test

clean:
	rm -f server client client_copy *.o $(REGRESSION_TESTS)
