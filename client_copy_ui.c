#include "client_copy_ui.h"
#include "client_copy_message.h"
#include <gtk/gtk.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct {
    int row, col;
    gboolean cancel;
} Move;

typedef struct {
    GtkApplication *application;
    GtkWidget *window, *address, *name, *password, *connect_button;
    GtkWidget *lobby, *games_label, *game_id_entry, *match_button, *watch_button, *refresh_button;
    GtkWidget *bet_box, *bet_amount, *bet_side, *bet_button, *odds_label, *coins_label;
    GtkWidget *return_button;
    GtkWidget *board, *score, *player, *turn, *status;
    ClientCopyView view;
    GAsyncQueue *updates, *moves;
    GThread *worker;
    GMutex socket_lock;
    int fd;
    gint closing;
    gboolean can_move;
    guint timer;
    char *server_address, *username, *password_text;
    const char *initial_address;
} ClientUi;

static void receive_view(const ClientCopyView *view, void *data)
{
    ClientUi *ui = data;
    ClientCopyView *copy = g_new(ClientCopyView, 1);
    *copy = *view;
    g_async_queue_push(ui->updates, copy);
}

static int next_command(ClientCopyCommand *cmd, void *data)
{
    ClientUi *ui = data;
    ClientCopyCommand *item = g_async_queue_try_pop(ui->moves);
    if (!item) return 0;
    *cmd = *item;
    g_free(item);
    return !g_atomic_int_get(&ui->closing);
}
static void queue_command(ClientUi *ui, int type, int a, int b)
{
    ClientCopyCommand *cmd = g_new0(ClientCopyCommand, 1);
    cmd->type=type;cmd->a=a;cmd->b=b;
    g_async_queue_push(ui->moves,cmd);
}
static void start_match(GtkButton *button, gpointer data)
{
    (void)button;
    ClientUi *ui=data;
    if (ui->view.state != CLIENT_COPY_LOBBY || ui->view.games_loading) return;
    queue_command(ui,1,0,0);
    gtk_widget_set_sensitive(ui->match_button,FALSE);
    gtk_widget_set_sensitive(ui->watch_button,FALSE);
    gtk_widget_set_sensitive(ui->refresh_button,FALSE);
}
static void start_watch(GtkButton *button, gpointer data)
{
    (void)button;
    ClientUi *ui=data;
    if (ui->view.state != CLIENT_COPY_LOBBY || ui->view.games_loading) return;
    const char *text=gtk_editable_get_text(GTK_EDITABLE(ui->game_id_entry));
    char *end=NULL;long id=strtol(text,&end,10);
    if (!*text || *end || id<1 || id>2147483647L) {
        gtk_label_set_text(GTK_LABEL(ui->status),"請輸入有效的比賽編號");return;
    }
    queue_command(ui,2,(int)id,0);
    gtk_widget_set_sensitive(ui->match_button,FALSE);
    gtk_widget_set_sensitive(ui->watch_button,FALSE);
    gtk_widget_set_sensitive(ui->refresh_button,FALSE);
}
static void refresh_games(GtkButton *button, gpointer data)
{
    ClientUi *ui = data;
    if (ui->view.state != CLIENT_COPY_LOBBY || ui->view.games_loading ||
        !gtk_widget_get_sensitive(GTK_WIDGET(button))) return;
    ui->view.games_loading = 1;
    gtk_widget_set_sensitive(ui->refresh_button, FALSE);
    gtk_widget_set_sensitive(ui->match_button, FALSE);
    gtk_widget_set_sensitive(ui->watch_button, FALSE);
    gtk_label_set_text(GTK_LABEL(ui->status), "正在刷新房間清單");
    queue_command(ui, 5, 0, 0);
}
static void place_bet(GtkButton *button, gpointer data)
{
    (void)button;
    ClientUi *ui=data;
    const char *text=gtk_editable_get_text(GTK_EDITABLE(ui->bet_amount));
    char *end=NULL;long amount=strtol(text,&end,10);
    if(!*text||*end||amount<=0||amount>2147483647L){
        gtk_label_set_text(GTK_LABEL(ui->status),"下注金額必須是正整數");return;
    }
    if (ui->view.coins < 0) {
        gtk_label_set_text(GTK_LABEL(ui->status), "尚未取得目前籌碼，請稍後再下注");
        return;
    }
    if (amount > ui->view.coins) {
        gtk_label_set_text(GTK_LABEL(ui->status), "籌碼不足");
        return;
    }
    int side=gtk_drop_down_get_selected(GTK_DROP_DOWN(ui->bet_side))==0?-1:1;
    queue_command(ui,4,side,(int)amount);
    gtk_widget_set_sensitive(ui->bet_button,FALSE);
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
        client_copy_message_session(fd, ui->username, ui->password_text, receive_view, next_command, ui);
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

static gboolean refresh(gpointer data);

static void return_to_lobby(GtkButton *button, gpointer data)
{
    (void)button;
    ClientUi *ui=data;
    if (ui->view.state != CLIENT_COPY_FINISHED && ui->view.state != CLIENT_COPY_ERROR) return;
    gboolean retry_login = ui->view.state == CLIENT_COPY_ERROR;
    /* The server closes the old TCP connection at game end. Reconnect and
       authenticate again to obtain a fresh game list and lobby session. */
    if (ui->worker) {g_thread_join(ui->worker);ui->worker=NULL;}
    gpointer stale;
    while ((stale = g_async_queue_try_pop(ui->updates)))
        g_free(stale);
    while (g_async_queue_length(ui->moves)>0) {
        gpointer old=g_async_queue_try_pop(ui->moves);
        if (!old) break;
        g_free(old);
    }
    memset(&ui->view,0,sizeof(ui->view));
    ui->view.coins = -1;
    ui->view.board[3][3]=ui->view.board[4][4]=CLIENT_COPY_WHITE;
    ui->view.board[3][4]=ui->view.board[4][3]=CLIENT_COPY_BLACK;
    ui->can_move=FALSE;
    gtk_widget_set_visible(ui->return_button,FALSE);
    gtk_widget_set_visible(ui->lobby,FALSE);
    gtk_widget_set_visible(ui->bet_box,FALSE);
    if (retry_login) {
        g_clear_pointer(&ui->server_address, g_free);
        g_clear_pointer(&ui->username, g_free);
        g_clear_pointer(&ui->password_text, g_free);
        gtk_widget_set_sensitive(ui->address, TRUE);
        gtk_widget_set_sensitive(ui->name, TRUE);
        gtk_widget_set_sensitive(ui->password, TRUE);
        gtk_widget_set_sensitive(ui->connect_button, TRUE);
        gtk_button_set_label(GTK_BUTTON(ui->connect_button), "連線");
        g_snprintf(ui->view.status, sizeof(ui->view.status), "請修改帳號密碼或連線位址後重新登入");
        receive_view(&ui->view, ui);
        refresh(ui);
        gtk_widget_grab_focus(ui->password);
        return;
    }
    gtk_label_set_text(GTK_LABEL(ui->status),"正在重新登入並返回大廳");
    gtk_widget_queue_draw(ui->board);
    ui->worker=g_thread_new("client-network",run_game,ui);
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
    gtk_widget_set_visible(ui->return_button,
        ui->view.state==CLIENT_COPY_FINISHED || ui->view.state==CLIENT_COPY_ERROR);
    gboolean lobby=ui->view.state==CLIENT_COPY_LOBBY;
    gtk_widget_set_visible(ui->lobby,lobby);
    gtk_label_set_text(GTK_LABEL(ui->games_label),ui->view.games[0]?ui->view.games:"目前沒有進行中的比賽");
    gboolean can_choose = lobby && !ui->view.games_loading;
    gtk_widget_set_sensitive(ui->match_button,can_choose);
    gtk_widget_set_sensitive(ui->watch_button,can_choose);
    gtk_widget_set_sensitive(ui->refresh_button,can_choose);
    gboolean spectator=ui->view.state==CLIENT_COPY_SPECTATING;
    gtk_widget_set_visible(ui->bet_box,spectator);
    gtk_widget_set_sensitive(ui->bet_button,spectator && ui->view.betting_open && !ui->view.has_bet);
    char coins[80];
    if (ui->view.coins >= 0)
        g_snprintf(coins, sizeof(coins), "目前籌碼：%d", ui->view.coins);
    else
        g_snprintf(coins, sizeof(coins), "目前籌碼：尚未取得");
    gtk_label_set_text(GTK_LABEL(ui->coins_label), coins);
    char odds[200];
    g_snprintf(odds,sizeof(odds),"黑方 %.2f 倍 (彩池 %lld)    白方 %.2f 倍 (彩池 %lld)",
        ui->view.black_odds,ui->view.black_pool,ui->view.white_odds,ui->view.white_pool);
    gtk_label_set_text(GTK_LABEL(ui->odds_label),odds);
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
                       "黑棋" : ui->view.player == CLIENT_COPY_WHITE ? "白棋" : ui->view.state==CLIENT_COPY_SPECTATING ? "觀戰中" : "尚未配對");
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
    queue_command(ui,3,row,col);
}

static void connect_game(GtkWidget *widget, gpointer data)
{
    (void)widget;
    ClientUi *ui = data;
    if (ui->worker)
        return;
    const char *address = gtk_editable_get_text(GTK_EDITABLE(ui->address));
    const char *name = gtk_editable_get_text(GTK_EDITABLE(ui->name));
    const char *password = gtk_editable_get_text(GTK_EDITABLE(ui->password));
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
    if (!*password || strlen(password)>63 || strpbrk(password," \t\r\n\v\f")) {
        gtk_label_set_text(GTK_LABEL(ui->status),"密碼需為 1-63 bytes，不能包含空白");return;
    }
    ui->password_text=g_strdup(password);
    ui->server_address = g_strdup(address);
    ui->username = g_strdup(name);
    gtk_widget_set_sensitive(ui->address, FALSE);
    gtk_widget_set_sensitive(ui->name, FALSE);
    gtk_widget_set_sensitive(ui->password,FALSE);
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
    queue_command(ui,0,0,0);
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
    GtkWidget *fields[3];
    fields[0] = ui->address = gtk_entry_new();
    fields[1] = ui->name = gtk_entry_new();
    fields[2] = ui->password = gtk_password_entry_new();
    const char *titles[] = { "伺服器 IPv4", "帳號", "密碼" };
    for (int i = 0; i < 3; i++) {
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
    ui->lobby=gtk_box_new(GTK_ORIENTATION_VERTICAL,6);
    gtk_box_append(GTK_BOX(root),ui->lobby);
    GtkWidget *lobby_heading = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *games_title = make_label("進行中的比賽（編號：黑方 vs 白方）", NULL);
    gtk_widget_set_hexpand(games_title, TRUE);
    gtk_box_append(GTK_BOX(lobby_heading), games_title);
    ui->refresh_button = gtk_button_new_with_label("刷新房間清單");
    gtk_box_append(GTK_BOX(lobby_heading), ui->refresh_button);
    g_signal_connect(ui->refresh_button, "clicked", G_CALLBACK(refresh_games), ui);
    gtk_box_append(GTK_BOX(ui->lobby), lobby_heading);
    ui->games_label=make_label("目前沒有進行中的比賽",NULL);
    gtk_box_append(GTK_BOX(ui->lobby),ui->games_label);
    GtkWidget *actions=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    gtk_box_append(GTK_BOX(ui->lobby),actions);
    ui->match_button=gtk_button_new_with_label("開始配對");
    gtk_box_append(GTK_BOX(actions),ui->match_button);
    g_signal_connect(ui->match_button,"clicked",G_CALLBACK(start_match),ui);
    ui->game_id_entry=gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(ui->game_id_entry),"觀戰比賽編號");
    gtk_widget_set_hexpand(ui->game_id_entry,TRUE);
    gtk_box_append(GTK_BOX(actions),ui->game_id_entry);
    ui->watch_button=gtk_button_new_with_label("加入觀戰");
    gtk_box_append(GTK_BOX(actions),ui->watch_button);
    g_signal_connect(ui->watch_button,"clicked",G_CALLBACK(start_watch),ui);
    gtk_widget_set_visible(ui->lobby,FALSE);
    ui->bet_box=gtk_box_new(GTK_ORIENTATION_VERTICAL,6);
    gtk_box_append(GTK_BOX(root),ui->bet_box);
    ui->coins_label = make_label("目前籌碼：尚未取得", "heading");
    gtk_box_append(GTK_BOX(ui->bet_box), ui->coins_label);
    ui->odds_label=make_label("尚未收到賠率",NULL);
    gtk_box_append(GTK_BOX(ui->bet_box),ui->odds_label);
    GtkWidget *bet_row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    gtk_box_append(GTK_BOX(ui->bet_box),bet_row);
    const char *sides[]={"黑方","白方",NULL};
    ui->bet_side=gtk_drop_down_new_from_strings(sides);
    gtk_box_append(GTK_BOX(bet_row),ui->bet_side);
    ui->bet_amount=gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(ui->bet_amount),"下注籌碼");
    gtk_widget_set_hexpand(ui->bet_amount,TRUE);
    gtk_box_append(GTK_BOX(bet_row),ui->bet_amount);
    ui->bet_button=gtk_button_new_with_label("下注");
    gtk_box_append(GTK_BOX(bet_row),ui->bet_button);
    g_signal_connect(ui->bet_button,"clicked",G_CALLBACK(place_bet),ui);
    gtk_widget_set_visible(ui->bet_box,FALSE);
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
    ui->status = make_label("請輸入帳號密碼登入，再選擇配對或觀戰。", NULL);
    gtk_label_set_wrap(GTK_LABEL(ui->status), TRUE);
    gtk_label_set_lines(GTK_LABEL(ui->status), 2);
    gtk_box_append(GTK_BOX(root), ui->status);
    ui->return_button=gtk_button_new_with_label("返回主畫面（重新登入）");
    gtk_box_append(GTK_BOX(root),ui->return_button);
    g_signal_connect(ui->return_button,"clicked",G_CALLBACK(return_to_lobby),ui);
    gtk_widget_set_visible(ui->return_button,FALSE);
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
    g_free(ui.password_text);
    return result;
}
