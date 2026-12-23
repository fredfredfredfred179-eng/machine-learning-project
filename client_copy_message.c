#include "unp.h"
#include "client_copy_message.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <arpa/inet.h>

static int dx[] = {-1, -1, -1, 0, 0, 1, 1, 1},
           dy[] = {-1, 0, 1, -1, 1, -1, 0, 1};

int client_copy_valid_move(const int b[8][8], int side, int r, int c)
{
    if ((side != 1 && side != -1) || r < 0 || r > 7 || c < 0 || c > 7 || b[r][c])
        return 0;

    for (int k = 0; k < 8; k++) {
        int x = r + dx[k], y = c + dy[k], n = 0;
        while (x >= 0 && x < 8 && y >= 0 && y < 8 && b[x][y] == -side) {
            x += dx[k];
            y += dy[k];
            n++;
        }
        if (n && x >= 0 && x < 8 && y >= 0 && y < 8 && b[x][y] == side)
            return 1;
    }
    return 0;
}

int client_copy_message_connect(const char *ip)
{
    struct sockaddr_in sa = {0};
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;

    sa.sin_family = AF_INET;
    sa.sin_port = htons(SERV_PORT + 10);
    if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1) {
        close(fd);
        errno = EINVAL;
        return -1;
    }

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return -1;
    }

    int rc = connect(fd, (SA *)&sa, sizeof(sa));
    if (rc < 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    if (rc < 0) {
        struct pollfd p = {.fd = fd, .events = POLLOUT};
        if (poll(&p, 1, 5000) <= 0) {
            close(fd);
            errno = ETIMEDOUT;
            return -1;
        }
        int err = 0;
        socklen_t len = sizeof(err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0 || err) {
            close(fd);
            errno = err ? err : ECONNREFUSED;
            return -1;
        }
    }
    fcntl(fd, F_SETFL, flags);
    return fd;
}

static int sendmsg_line(int fd, const char *s)
{
    size_t n = strlen(s);
    return writen(fd, (void *)s, n) == (ssize_t)n ? 0 : -1;
}

/* Read exactly one line without read-ahead, so poll() never misses buffered lines. */
static int line(int fd, char *s, size_t cap)
{
    size_t n = 0;
    char ch;
    while (n + 1 < cap) {
        ssize_t r = recv(fd, &ch, 1, 0);
        if (r <= 0) {
            if (r < 0 && errno == EINTR)
                continue;
            return -1;
        }
        s[n++] = ch;
        if (ch == '\n') {
            s[n] = 0;
            return 0;
        }
    }
    return -1;
}

static void publish(ClientCopyView *v, ClientCopyUpdate cb, void *ctx, const char *msg)
{
    snprintf(v->status, sizeof(v->status), "%s", msg);
    cb(v, ctx);
}

static int board(int fd, ClientCopyView *v)
{
    char s[512];
    for (int r = 0; r < 8; r++) {
        if (line(fd, s, sizeof(s)))
            return -1;
        char *p = s, *end;
        for (int c = 0; c < 8; c++) {
            long x = strtol(p, &end, 10);
            if (end == p || (x != -1 && x != 0 && x != 1))
                return -1;
            v->board[r][c] = x;
            p = end;
        }
    }
    return 0;
}

static int read_game_list(int fd, ClientCopyView *view)
{
    char text[512], black[64], white[64];
    int id;
    view->games[0] = 0;
    for (;;) {
        if (line(fd, text, sizeof(text))) return -1;
        if (!strcmp(text, "12\n")) return 0;
        if (sscanf(text, "11 %d %63s %63s", &id, black, white) != 3) return -1;
        size_t used = strlen(view->games);
        if (used + 140 < sizeof(view->games))
            snprintf(view->games + used, sizeof(view->games) - used,
                     "%d: %s vs %s\n", id, black, white);
    }
}

int client_copy_message_session(int fd, const char *name, const char *password,
                                ClientCopyUpdate cb, ClientCopyNextCommand next, void *ctx)
{
    ClientCopyView v = {0};
    char s[512], msg[512];
    int mode = 0, ack = 0, seen = 0, own_board = 0;

    v.betting_open = 1;
    v.coins = -1;
    v.state = CLIENT_COPY_WAITING;
    publish(&v, cb, ctx, "正在登入");
    int n = snprintf(msg, sizeof(msg), "0 %s %s\n", name, password);
    if (n < 0 || n >= (int)sizeof(msg) || sendmsg_line(fd, msg) || line(fd, s, sizeof(s)))
        goto fail;
    if (strcmp(s, "9 0\n")) {
        v.state = CLIENT_COPY_ERROR;
        publish(&v, cb, ctx, "登入失敗：帳號或密碼錯誤");
        return -1;
    }

    v.state = CLIENT_COPY_LOBBY;
    v.games_loading = 1;
    publish(&v, cb, ctx, "登入成功，正在讀取比賽清單");
    if (read_game_list(fd, &v)) goto fail;
    v.games_loading = 0;
    publish(&v, cb, ctx, "請選擇配對或觀戰");

    for (;;) {
        ClientCopyCommand cmd;
        while (next(&cmd, ctx)) {
            if (mode == 0 && cmd.type == 5) {
                v.games_loading = 1;
                publish(&v, cb, ctx, "正在刷新房間清單");
                if (sendmsg_line(fd, "10 2\n") || read_game_list(fd, &v))
                    goto fail;
                v.games_loading = 0;
                publish(&v, cb, ctx, "房間清單已更新");
            } else if (mode == 0 && cmd.type == 1) {
                if (sendmsg_line(fd, "10 0\n"))
                    goto fail;
                mode = 1;
                v.state = CLIENT_COPY_WAITING;
                publish(&v, cb, ctx, "已送出配對請求");
            } else if (mode == 0 && cmd.type == 2 && cmd.a > 0) {
                snprintf(msg, sizeof(msg), "10 1 %d\n", cmd.a);
                if (sendmsg_line(fd, msg))
                    goto fail;
                mode = 2;
                v.state = CLIENT_COPY_WAITING;
                publish(&v, cb, ctx, "正在加入觀戰");
            } else if (mode == 3 && cmd.type == 3 && v.state == CLIENT_COPY_YOUR_TURN &&
                     !ack && client_copy_valid_move(v.board, v.player, cmd.a, cmd.b)) {
                snprintf(msg, sizeof(msg), "2 %d %d\n", cmd.a, cmd.b);
                if (sendmsg_line(fd, msg))
                    goto fail;
                ack = 2;
                v.state = CLIENT_COPY_PLAYING;
                publish(&v, cb, ctx, "正在送出落子");
            } else if (mode == 4 && cmd.type == 4 && !ack && !v.has_bet && v.betting_open &&
                     (cmd.a == -1 || cmd.a == 1) && cmd.b > 0) {
                snprintf(msg, sizeof(msg), "20 %d %d\n", cmd.a, cmd.b);
                if (sendmsg_line(fd, msg))
                    goto fail;
                ack = 20;
                publish(&v, cb, ctx, "正在送出下注");
            }
        }

        struct pollfd p = {.fd = fd, .events = POLLIN};
        int rc = poll(&p, 1, 60);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            goto fail;
        }
        if (!rc)
            continue;
        if (line(fd, s, sizeof(s)))
            goto fail;

        int a, b, id, win;
        char black[64], white[64];
        if (sscanf(s, "9 %d", &a) == 1 && s[0] == '9') {
            if (ack == 2) {
                ack = 0;
                if (a == 0) {
                    v.turn = -v.player;
                    own_board = 1;
                    publish(&v, cb, ctx, "落子成功");
                } else {
                    v.state = CLIENT_COPY_YOUR_TURN;
                    publish(&v, cb, ctx, a == 6 ? "尚未輪到你" : "非法落子");
                }
            } else if (ack == 20) {
                ack = 0;
                if (a == 0) {
                    v.has_bet = 1;
                    publish(&v, cb, ctx, "下注成功");
                } else
                    publish(&v, cb, ctx, a == 7 ? "籌碼不足或資料庫錯誤" :
                            a == 8 ? "已停止下注" : "下注格式錯誤或重複下注");
            } else if (mode == 2) {
                mode = 0;
                v.state = CLIENT_COPY_LOBBY;
                publish(&v, cb, ctx, "無法加入指定比賽");
            }
            continue;
        }
        if (!strcmp(s, "14 0\n")) {
            publish(&v, cb, ctx, "已進入配對佇列，等待對手");
            continue;
        }
        if (sscanf(s, "14 1 %d %d %63s", &id, &a, black) == 3 && (a == -1 || a == 1)) {
            v.game_id = id;
            v.player = a;
            snprintf(v.opponent, sizeof(v.opponent), "%s", black);
            publish(&v, cb, ctx, "配對成功，等待遊戲開始");
            continue;
        }
        if (sscanf(s, "START %d %d", &a, &id) == 2 && (a == -1 || a == 1)) {
            mode = 3;
            v.game_id = id;
            v.player = a;
            v.turn = -1;
            seen = 0;
            own_board = 0;
            v.state = CLIENT_COPY_PLAYING;
            publish(&v, cb, ctx, "遊戲開始");
            continue;
        }
        if (sscanf(s, "13 %d %63s %63s", &id, black, white) == 3) {
            mode = 4;
            v.game_id = id;
            v.player = 0;
            v.state = CLIENT_COPY_SPECTATING;
            snprintf(v.opponent, sizeof(v.opponent), "%s vs %s", black, white);
            publish(&v, cb, ctx, "已加入觀戰");
            continue;
        }
        if (sscanf(s, "3 %d", &a) == 1 && s[0] == '3') {
            if (v.turn == a)
                v.turn = -a;
            v.state = v.turn == v.player ? CLIENT_COPY_YOUR_TURN : CLIENT_COPY_PLAYING;
            publish(&v, cb, ctx, "自動 Pass");
            continue;
        }
        if (sscanf(s, "21 %lf %lf %lld %lld", &v.black_odds, &v.white_odds,
                   &v.black_pool, &v.white_pool) == 4) {
            publish(&v, cb, ctx, "賠率及彩池已更新");
            continue;
        }
        if (!strcmp(s, "24\n")) {
            v.betting_open = 0;
            publish(&v, cb, ctx, "已停止下注");
            continue;
        }
        if (sscanf(s, "23 %d", &a) == 1 && a >= -1) {
            v.coins = a;
            publish(&v, cb, ctx, a < 0 ? "無法取得目前籌碼" : "籌碼已更新");
            continue;
        }
        if (sscanf(s, "22 %d %d", &v.payout, &v.coins) == 2) {
            snprintf(msg, sizeof(msg), "派彩 %d，剩餘籌碼 %d", v.payout, v.coins);
            publish(&v, cb, ctx, msg);
            continue;
        }
        if (sscanf(s, "7 %d %d %d", &a, &b, &win) == 3) {
            v.winner = win;
            v.state = CLIENT_COPY_FINISHED;
            snprintf(msg, sizeof(msg), "比賽結束：黑 %d 白 %d，%s", a, b,
                     v.winner == -1 ? "黑勝" : v.winner == 1 ? "白勝" : "平手");
            publish(&v, cb, ctx, msg);
            return 0;
        }
        if (!strncmp(s, "BOARD ", 6) && sscanf(s, "BOARD %d", &id) == 1) {
            if (board(fd, &v))
                goto fail;
            v.game_id = id;
            if (mode == 3) {
                if (own_board)
                    own_board = 0;
                else if (seen)
                    v.turn = -v.turn;
                seen = 1;
                v.state = v.turn == v.player ? CLIENT_COPY_YOUR_TURN : CLIENT_COPY_PLAYING;
                publish(&v, cb, ctx,
                        v.state == CLIENT_COPY_YOUR_TURN ? "輪到你落子" : "等待對手落子");
            } else {
                v.state = CLIENT_COPY_SPECTATING;
                publish(&v, cb, ctx, "觀戰棋盤已更新");
            }
            continue;
        }
        
    }

fail:
    v.state = CLIENT_COPY_ERROR;
    publish(&v, cb, ctx, "連線中斷或收到無效訊息");
    return -1;
}
