#include "client_copy_ui.h"
#include "client_copy_message.h"
#include <gtk/gtk.h>
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct {
    int row, col;
    gboolean cancel;
} Move;

typedef struct {
    GtkApplication *application;
    GtkWidget *window, *address, *name, *connect_button;
    GtkWidget *board, *score, *player, *turn, *status;
    ClientCopyView view;
    GAsyncQueue *updates, *moves;
    GThread *worker;
    GMutex socket_lock;
    int fd;
    gint closing;
    gboolean can_move;
    guint timer;
    char *server_address, *username;
    const char *initial_address;
} ClientUi;

static void receive_view(const ClientCopyView *view, void *data)
{
    ClientUi *ui = data;
    ClientCopyView *copy = g_new(ClientCopyView, 1);
    *copy = *view;
    g_async_queue_push(ui->updates, copy);
}

static int receive_move(int *row, int *col, void *data)
{
    ClientUi *ui = data;
    Move *move = g_async_queue_pop(ui->moves);
    int ready = !move->cancel && !g_atomic_int_get(&ui->closing);
    *row = move->row;
    *col = move->col;
    g_free(move);
    return ready;
}

static gpointer run_game(gpointer data)
{
    ClientUi *ui = data;
    int fd = client_copy_message_connect(ui->server_address);
    if (fd < 0) {
        ClientCopyView error = { .state = CLIENT_COPY_ERROR };
        g_snprintf(error.status, sizeof(error.status), "連線失敗：%s", g_strerror(errno));
        receive_view(&error, ui);
        return NULL;
    }
    g_mutex_lock(&ui->socket_lock);
    ui->fd = fd;
    gboolean closing = g_atomic_int_get(&ui->closing);
    g_mutex_unlock(&ui->socket_lock);
    if (!closing)
        client_copy_message_play(fd, ui->username, receive_view, receive_move, ui);
    g_mutex_lock(&ui->socket_lock);
    ui->fd = -1;
    close(fd);
    g_mutex_unlock(&ui->socket_lock);
    return NULL;
}

static void set_color(cairo_t *cr, double r, double g, double b)
{
    cairo_set_source_rgb(cr, r, g, b);
}

static double board_geometry(int width, int height, double *left, double *top)
{
    double size = MAX(8, MIN(width, height) - 48);
    *left = (width - size) / 2.0;
    *top = (height - size) / 2.0;
    return size / 8.0;
}

static void draw_board(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer data)
{
    (void)area;
    ClientUi *ui = data;
    double left, top;
    double cell = board_geometry(width, height, &left, &top);
    cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 12);
    for (int i = 0; i < 8; i++) {
        char number[2] = { '0' + i, '\0' };
        set_color(cr, .36, .42, .39);
        cairo_move_to(cr, left + (i + .5) * cell - 4, top - 9);
        cairo_show_text(cr, number);
        cairo_move_to(cr, left - 17, top + (i + .5) * cell + 4);
        cairo_show_text(cr, number);
    }
    for (int r = 0; r < 8; r++) {
        for (int c = 0; c < 8; c++) {
            double x = left + c * cell, y = top + r * cell;
            if ((r + c) % 2)
                set_color(cr, .14, .43, .31);
            else
                set_color(cr, .16, .47, .34);
            cairo_rectangle(cr, x, y, cell, cell);
            cairo_fill(cr);
            cairo_set_source_rgba(cr, .05, .22, .15, .65);
            cairo_set_line_width(cr, 1);
            cairo_rectangle(cr, x + .5, y + .5, cell - 1, cell - 1);
            cairo_stroke(cr);
            int disk = ui->view.board[r][c];
            if (disk) {
                cairo_set_source_rgba(cr, 0, 0, 0, .24);
                cairo_arc(cr, x + cell * .51, y + cell * .54, cell * .37, 0, 2 * G_PI);
                cairo_fill(cr);
                if (disk == CLIENT_COPY_BLACK)
                    set_color(cr, .09, .11, .12);
                else
                    set_color(cr, .96, .96, .91);
                cairo_arc(cr, x + cell / 2, y + cell / 2, cell * .37, 0, 2 * G_PI);
                cairo_fill(cr);
                cairo_set_source_rgba(cr, 1, 1, 1, disk == CLIENT_COPY_BLACK ? .16 : .6);
                cairo_set_line_width(cr, 1.5);
                cairo_arc(cr, x + cell / 2, y + cell / 2, cell * .33, G_PI * 1.1, G_PI * 1.8);
                cairo_stroke(cr);
            } else if (ui->can_move && client_copy_valid_move(ui->view.board, ui->view.player, r, c)) {
                cairo_set_source_rgba(cr, .85, .95, .76, .65);
                cairo_arc(cr, x + cell / 2, y + cell / 2, cell * .09, 0, 2 * G_PI);
                cairo_fill(cr);
            }
        }
    }
}

static gboolean refresh(gpointer data)
{
    ClientUi *ui = data;
    ClientCopyView *next;
    gboolean changed = FALSE;
    while ((next = g_async_queue_try_pop(ui->updates))) {
        ui->view = *next;
        g_free(next);
        changed = TRUE;
    }
    if (!changed)
        return G_SOURCE_CONTINUE;
    ui->can_move = ui->view.state == CLIENT_COPY_YOUR_TURN;
    gtk_label_set_text(GTK_LABEL(ui->status), ui->view.status);
    int black = 0, white = 0;
    for (int r = 0; r < 8; r++)
        for (int c = 0; c < 8; c++) {
            black += ui->view.board[r][c] == CLIENT_COPY_BLACK;
            white += ui->view.board[r][c] == CLIENT_COPY_WHITE;
        }
    char score[80];
    g_snprintf(score, sizeof(score), "黑  %d     白  %d", black, white);
    gtk_label_set_text(GTK_LABEL(ui->score), score);
    gtk_label_set_text(GTK_LABEL(ui->player), ui->view.player == CLIENT_COPY_BLACK ?
                       "黑棋" : ui->view.player == CLIENT_COPY_WHITE ? "白棋" : "尚未配對");
    const char *turn = "等待開始";
    if (ui->view.state == CLIENT_COPY_FINISHED)
        turn = "棋局結束";
    else if (ui->view.state == CLIENT_COPY_ERROR)
        turn = "連線結束";
    else if (ui->view.player)
        turn = ui->can_move ? "你的回合" : "等待對手";
    gtk_label_set_text(GTK_LABEL(ui->turn), turn);
    gtk_widget_set_cursor_from_name(ui->board, ui->can_move ? "pointer" : "default");
    gtk_widget_queue_draw(ui->board);
    return G_SOURCE_CONTINUE;
}

static void click_board(GtkGestureClick *gesture, int presses, double x, double y, gpointer data)
{
    (void)gesture;
    (void)presses;
    ClientUi *ui = data;
    if (!ui->can_move)
        return;
    double left, top;
    double cell = board_geometry(gtk_widget_get_width(ui->board), gtk_widget_get_height(ui->board), &left, &top);
    if (x < left || y < top || x >= left + 8 * cell || y >= top + 8 * cell)
        return;
    int row = (int)((y - top) / cell), col = (int)((x - left) / cell);
    if (!client_copy_valid_move(ui->view.board, ui->view.player, row, col)) {
        gtk_label_set_text(GTK_LABEL(ui->status), "無效位置");
        return;
    }
    /* Disable synchronously: double clicks must not queue a future move. */
    ui->can_move = FALSE;
    gtk_label_set_text(GTK_LABEL(ui->status), "正在送出落子…");
    gtk_widget_queue_draw(ui->board);
    Move *move = g_new0(Move, 1);
    move->row = row;
    move->col = col;
    g_async_queue_push(ui->moves, move);
}

static void connect_game(GtkWidget *widget, gpointer data)
{
    (void)widget;
    ClientUi *ui = data;
    if (ui->worker)
        return;
    const char *address = gtk_editable_get_text(GTK_EDITABLE(ui->address));
    const char *name = gtk_editable_get_text(GTK_EDITABLE(ui->name));
    GInetAddress *ip = g_inet_address_new_from_string(address);
    gboolean valid_ip = ip && g_inet_address_get_family(ip) == G_SOCKET_FAMILY_IPV4;
    g_clear_object(&ip);
    if (!valid_ip) {
        gtk_label_set_text(GTK_LABEL(ui->status), "無效 IPv4 位址。");
        return;
    }
    if (!*name || strlen(name) > 63 || strpbrk(name, " \t\r\n\v\f")) {
        gtk_label_set_text(GTK_LABEL(ui->status), "玩家名稱需為 1–63 bytes不能包含空白");
        return;
    }
    ui->server_address = g_strdup(address);
    ui->username = g_strdup(name);
    gtk_widget_set_sensitive(ui->address, FALSE);
    gtk_widget_set_sensitive(ui->name, FALSE);
    gtk_widget_set_sensitive(ui->connect_button, FALSE);
    gtk_button_set_label(GTK_BUTTON(ui->connect_button), "已開始連線");
    gtk_label_set_text(GTK_LABEL(ui->status), "正在連線");
    ui->worker = g_thread_new("client-network", run_game, ui);
}

static gboolean close_window(GtkWindow *window, gpointer data)
{
    (void)window;
    ClientUi *ui = data;
    g_atomic_int_set(&ui->closing, TRUE);
    g_mutex_lock(&ui->socket_lock);
    if (ui->fd >= 0)
        shutdown(ui->fd, SHUT_RDWR);
    g_mutex_unlock(&ui->socket_lock);
    Move *stop = g_new0(Move, 1);
    stop->cancel = TRUE;
    g_async_queue_push(ui->moves, stop);
    return FALSE;
}

static GtkWidget *make_label(const char *text, const char *css_class)
{
    GtkWidget *label = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    if (css_class)
        gtk_widget_add_css_class(label, css_class);
    return label;
}

static void activate(GtkApplication *application, gpointer data)
{
    ClientUi *ui = data;
    if (ui->window) {
        gtk_window_present(GTK_WINDOW(ui->window));
        return;
    }
    ui->window = gtk_application_window_new(application);
    gtk_window_set_title(GTK_WINDOW(ui->window), "title");
    gtk_window_set_default_size(GTK_WINDOW(ui->window), 640, 790);
    g_signal_connect(ui->window, "close-request", G_CALLBACK(close_window), ui);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(root, 24);
    gtk_widget_set_margin_end(root, 24);
    gtk_widget_set_margin_top(root, 20);
    gtk_widget_set_margin_bottom(root, 20);
    gtk_window_set_child(GTK_WINDOW(ui->window), root);
    gtk_box_append(GTK_BOX(root), make_label("黑白棋", "title-1"));
    //gtk_box_append(GTK_BOX(root), make_label("連線對弈 · 點選棋盤落子", "dim-label"));
    GtkWidget *connection = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(root), connection);
    GtkWidget *fields[2];
    fields[0] = ui->address = gtk_entry_new();
    fields[1] = ui->name = gtk_entry_new();
    const char *titles[] = { "伺服器 IPv4", "玩家名稱" };
    for (int i = 0; i < 2; i++) {
        GtkWidget *field = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_set_hexpand(field, TRUE);
        gtk_box_append(GTK_BOX(field), make_label(titles[i], "dim-label"));
        gtk_box_append(GTK_BOX(field), fields[i]);
        gtk_box_append(GTK_BOX(connection), field);
    }
    gtk_editable_set_text(GTK_EDITABLE(ui->address), ui->initial_address);
    gtk_entry_set_placeholder_text(GTK_ENTRY(ui->name), "輸入名稱");
    gtk_entry_set_max_length(GTK_ENTRY(ui->name), 63);
    g_signal_connect(ui->name, "activate", G_CALLBACK(connect_game), ui);
    ui->connect_button = gtk_button_new_with_label("連線");
    gtk_widget_add_css_class(ui->connect_button, "suggested-action");
    gtk_widget_set_valign(ui->connect_button, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(connection), ui->connect_button);
    g_signal_connect(ui->connect_button, "clicked", G_CALLBACK(connect_game), ui);
    GtkWidget *summary = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    ui->score = make_label("黑 2     白 2", "heading");
    ui->player = make_label("尚未配對", "dim-label");
    ui->turn = make_label("等待開始", "heading");
    gtk_widget_set_hexpand(ui->player, TRUE);
    gtk_box_append(GTK_BOX(summary), ui->score);
    gtk_box_append(GTK_BOX(summary), ui->player);
    gtk_box_append(GTK_BOX(summary), ui->turn);
    gtk_box_append(GTK_BOX(root), summary);
    ui->board = gtk_drawing_area_new();
    gtk_widget_set_hexpand(ui->board, TRUE);
    gtk_widget_set_vexpand(ui->board, TRUE);
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(ui->board), 480);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(ui->board), 480);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(ui->board), draw_board, ui, NULL);
    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_PRIMARY);
    g_signal_connect(click, "released", G_CALLBACK(click_board), ui);
    gtk_widget_add_controller(ui->board, GTK_EVENT_CONTROLLER(click));
    gtk_box_append(GTK_BOX(root), ui->board);
    ui->status = make_label("輸入玩家名稱並連線，等待另一位玩家加入。", NULL);
    gtk_label_set_wrap(GTK_LABEL(ui->status), TRUE);
    gtk_label_set_lines(GTK_LABEL(ui->status), 2);
    gtk_box_append(GTK_BOX(root), ui->status);
    gtk_box_append(GTK_BOX(root), make_label("圓點表示可落子位置 ", "dim-label"));
    ui->timer = g_timeout_add(30, refresh, ui);
    gtk_window_present(GTK_WINDOW(ui->window));
}

int client_copy_ui_run(const char *address)
{
    ClientUi ui = { .fd = -1, .initial_address = address };
    ui.view.board[3][3] = ui.view.board[4][4] = CLIENT_COPY_WHITE;
    ui.view.board[3][4] = ui.view.board[4][3] = CLIENT_COPY_BLACK;
    ui.updates = g_async_queue_new_full(g_free);
    ui.moves = g_async_queue_new_full(g_free);
    g_mutex_init(&ui.socket_lock);
    ui.application = gtk_application_new("org.unpv13e.ClientCopy", G_APPLICATION_NON_UNIQUE);
    g_signal_connect(ui.application, "activate", G_CALLBACK(activate), &ui);
    int result = g_application_run(G_APPLICATION(ui.application), 0, NULL);
    if (ui.timer)
        g_source_remove(ui.timer);
    if (ui.worker)
        g_thread_join(ui.worker);
    g_object_unref(ui.application);
    g_async_queue_unref(ui.updates);
    g_async_queue_unref(ui.moves);
    g_mutex_clear(&ui.socket_lock);
    g_free(ui.server_address);
    g_free(ui.username);
    return result;
}
