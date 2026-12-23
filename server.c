#include "unp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <fcntl.h>
#include <mysql/mysql.h>

#define EMPTY 0
#define MARK_O 1
#define MARK_X -1
#define MAX_GAMES 64
#define MAX_SPECTATORS 64
#define MAX_PENDING_CLIENTS 128
#define CLIENT_BUFFER_SIZE 2048
#define BET_BLACK MARK_X
#define BET_WHITE MARK_O

#define ACK_OK 0
#define ACK_BAD_REQUEST 5
#define ACK_NOT_YOUR_TURN 6
#define ACK_NO_COINS 7
#define ACK_BET_CLOSED 8

/* Client protocol after login:
 * 10 0                 join player queue
 * 10 1 <game_id>       watch a running game
 * 2 <row> <col>        player move
 * 6                     quit
 * 20 <side> <amount>   spectator bet, side -1 black, 1 white
 * Server messages:
 * 11 <game_id> <black> <white>    game list item
 * 12                              end of game list
 * 13 <game_id> <black> <white>    spectator joined
 * 21 <black_odds> <white_odds> <black_pool> <white_pool>
 * 22 <payout> <coins>             bet settlement
 * 23 <coins>                      current spectator balance (-1 if unavailable)
 * 24                              betting closed
 */

typedef struct {
    int fd;
    char username[64];
} Player;

typedef struct {
    Player player;
    int target;
    int amount;
    int payout;
    int has_bet;
} Spectator;

typedef struct {
    int game_id;
    pid_t pid;
    int ipc_fd;
    char black[64];
    char white[64];
    int active;
} ActiveGame;

typedef struct {
    int game_id;
    Player black;
    Player white;
    Spectator spectators[MAX_SPECTATORS];
    int spectator_count;
    long long black_pool;
    long long white_pool;
    int betting_open;
    char board[8][8];
    int turn;
    int pass_count;
} Game;

typedef struct {
    char username[64];
} IpcSpectatorInfo;

typedef enum {
    CLIENT_UNUSED = 0,
    CLIENT_WAIT_LOGIN,
    CLIENT_WAIT_MODE
} ClientState;

typedef struct {
    int fd;
    ClientState state;
    char username[64];
    char input[CLIENT_BUFFER_SIZE];
    size_t input_len;
} PendingClient;

static const int dx[8] = {-1,-1,-1,0,0,1,1,1};
static const int dy[8] = {-1,0,1,-1,1,-1,0,1};
static MYSQL *conn = NULL;

static void db_close(void)
{
    if (conn != NULL) {
        mysql_close(conn);
        conn = NULL;
    }
}

int compare(Player p1,Player p2){
    return p1.fd==p2.fd&&(strcmp(p1.username,p2.username)==0);
}
static int db_init(void)
{
    db_close();
    conn = mysql_init(NULL);
    if (conn == NULL) return -1;
    if(mysql_real_connect(
        conn,
        "localhost",
        "othello_user",
        "othello123",
        "othello",
        0,
        NULL,
        0) == NULL)
    {
        fprintf(
            stderr,
            "mysql connect: %s\n",
            mysql_error(conn)
        );

        mysql_close(conn);
        conn = NULL;

        return -1;
    }
    return 0;
}

static int safe_name(const char *s)
{
    size_t i, n = strlen(s);
    if (n == 0 || n >= 64) return 0;
    for (i = 0; i < n; ++i) {
        if (!((s[i] >= 'a' && s[i] <= 'z') ||
              (s[i] >= 'A' && s[i] <= 'Z') ||
              (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) return 0;
    }
    return 1;
}

static int db_login(const char *username, const char *password)
{
    char eu[129], ep[129], sql[512];
    MYSQL_RES *res;
    int ok;
    if(conn == NULL || mysql_ping(conn) != 0)
    db_init();
    if (!safe_name(username) || strlen(password) >= 64) return 0;
    mysql_real_escape_string(conn, eu, username, strlen(username));
    mysql_real_escape_string(conn, ep, password, strlen(password));
    snprintf(sql, sizeof(sql),
             "SELECT 1 FROM players WHERE username='%s' AND password='%s' LIMIT 1",
             eu, ep);
    if (mysql_query(conn, sql) != 0) return 0;
    res = mysql_store_result(conn);
    if (res == NULL) return 0;
    ok = mysql_num_rows(res) == 1;
    mysql_free_result(res);
    return ok;
}

static int db_get_coins(const char *username)
{
    if ((conn == NULL || mysql_ping(conn) != 0) && db_init() != 0)
        return -1;
    char sql[256];
    MYSQL_RES *res;
    MYSQL_ROW row;
    int coins = -1;
    snprintf(sql, sizeof(sql), "SELECT coins FROM players WHERE username='%s'", username);
    if (mysql_query(conn, sql) != 0) return -1;
    res = mysql_store_result(conn);
    if (res != NULL && (row = mysql_fetch_row(res)) != NULL) coins = atoi(row[0]);
    if (res != NULL) mysql_free_result(res);
    return coins;
}

/* Create the parent row before any bet_history INSERT. */
static int db_create_game(const char *black, const char *white)
{
    char sql[512];
    if ((conn == NULL || mysql_ping(conn) != 0) && db_init() != 0)
        return -1;
    if (!safe_name(black) || !safe_name(white)) return -1;
    snprintf(sql, sizeof(sql),
             "INSERT INTO game_history(black_player,white_player) VALUES('%s','%s')",
             black, white);
    if (mysql_query(conn, sql) != 0) {
        fprintf(stderr, "[GAME-DB] create game: %s\n", mysql_error(conn));
        return -1;
    }
    unsigned long long id = mysql_insert_id(conn);
    if (id == 0 || id > 2147483647ULL) return -1;
    return (int)id;
}

static int db_finish_game(int game_id, int black, int white, int winner_side)
{
    char sql[512];
    const char *winner = winner_side == BET_BLACK ? "black" :
                         winner_side == BET_WHITE ? "white" : "draw";
    if ((conn == NULL || mysql_ping(conn) != 0) && db_init() != 0)
        return -1;
    snprintf(sql, sizeof(sql),
             "UPDATE game_history SET black_score=%d,white_score=%d,"
             "winner='%s',finished_at=CURRENT_TIMESTAMP WHERE game_id=%d",
             black, white, winner, game_id);
    if (mysql_query(conn, sql) != 0) {
        fprintf(stderr, "[GAME-DB] finish game: %s\n", mysql_error(conn));
        return -1;
    }
    return mysql_affected_rows(conn) == 1 ? 0 : -1;
}

static int db_take_bet(int game_id, const char *bettor, int target, int amount)
{
    if(conn == NULL || mysql_ping(conn) != 0)
    db_init();
    char sql[512];
    const char *side = target == BET_BLACK ? "black" : "white";
    if (mysql_query(conn, "START TRANSACTION") != 0) return -1;
    snprintf(sql, sizeof(sql),
             "UPDATE players SET coins=coins-%d WHERE username='%s' AND coins>=%d",
             amount, bettor, amount);
    if (mysql_query(conn, sql) != 0 || mysql_affected_rows(conn) != 1) {
        mysql_query(conn, "ROLLBACK");
        return -1;
    }
    snprintf(sql, sizeof(sql),
             "INSERT INTO bet_history(game_id,bettor,target,bet_amount,payout) "
             "VALUES(%d,'%s','%s',%d,0)", game_id, bettor, side, amount);
    if (mysql_query(conn, sql) != 0) {
        mysql_query(conn, "ROLLBACK");
        return -1;
    }
    if (mysql_query(conn, "COMMIT") != 0) {
        mysql_query(conn, "ROLLBACK");
        return -1;
    }
    return 0;
}

static int db_pay_bet(int game_id, const char *bettor, int payout)
{
    if(conn == NULL || mysql_ping(conn) != 0)
    db_init();
    char sql[512];
    if (mysql_query(conn, "START TRANSACTION") != 0) return -1;
    snprintf(sql, sizeof(sql),
             "UPDATE players SET coins=coins+%d WHERE username='%s'", payout, bettor);
    if (mysql_query(conn, sql) != 0) goto fail;
    snprintf(sql, sizeof(sql),
             "UPDATE bet_history SET payout=%d WHERE game_id=%d AND bettor='%s'",
             payout, game_id, bettor);
    if (mysql_query(conn, sql) != 0) goto fail;
    if (mysql_query(conn, "COMMIT") != 0) goto fail;
    return 0;
fail:
    mysql_query(conn, "ROLLBACK");
    return -1;
}

static void db_result(const char *winner, const char *loser)
{
    if(conn == NULL || mysql_ping(conn) != 0)
    db_init();
    char sql[512];
    snprintf(sql, sizeof(sql),
             "UPDATE players SET wins=wins+1,coins=coins+50 WHERE username='%s'", winner);
    mysql_query(conn, sql);
    snprintf(sql, sizeof(sql),
             "UPDATE players SET losses=losses+1,coins=coins+10 WHERE username='%s'", loser);
    mysql_query(conn, sql);
}

static void send_ack(int fd, int code)
{
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "9 %d\n", code);
    Writen(fd, buf, (size_t)n);
}

/* Pass an accepted TCP descriptor from parent to a game child. */
static int send_fd_with_user(int sock, int fd, const char *username)
{
    struct msghdr msg;
    struct iovec iov;
    IpcSpectatorInfo info;
    char control[CMSG_SPACE(sizeof(int))];
    struct cmsghdr *cmsg;
    memset(&msg, 0, sizeof(msg));
    memset(control, 0, sizeof(control));
    memset(&info, 0, sizeof(info));
    snprintf(info.username, sizeof(info.username), "%s", username);
    iov.iov_base = &info;
    iov.iov_len = sizeof(info);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);
    cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cmsg), &fd, sizeof(int));
    return sendmsg(sock, &msg, 0);
}

static int recv_fd_with_user(int sock, Player *player)
{
    struct msghdr msg;
    struct iovec iov;
    IpcSpectatorInfo info;
    char control[CMSG_SPACE(sizeof(int))];
    struct cmsghdr *cmsg;
    int fd = -1;
    memset(&msg, 0, sizeof(msg));
    memset(&info, 0, sizeof(info));
    iov.iov_base = &info;
    iov.iov_len = sizeof(info);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);
    if (recvmsg(sock, &msg, 0) <= 0) return -1;
    cmsg = CMSG_FIRSTHDR(&msg);
    if (cmsg == NULL || cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS)
        return -1;
    memcpy(&fd, CMSG_DATA(cmsg), sizeof(int));
    player->fd = fd;
    snprintf(player->username, sizeof(player->username), "%s", info.username);
    return 0;
}

static void init_game(Game *g, int id, Player black, Player white)
{
    memset(g, 0, sizeof(*g));
    g->game_id = id;
    g->black = black;
    g->white = white;
    g->betting_open = 1;
    g->turn = MARK_X;
    g->board[3][3] = MARK_O;
    g->board[3][4] = MARK_X;
    g->board[4][3] = MARK_X;
    g->board[4][4] = MARK_O;
}

static int valid_move(Game *g, int turn, int r, int c)
{
    int dir;
    if (r < 0 || r >= 8 || c < 0 || c >= 8 || g->board[r][c] != EMPTY) return 0;
    for (dir = 0; dir < 8; ++dir) {
        int x = r + dx[dir], y = c + dy[dir], cnt = 0;
        while (x >= 0 && x < 8 && y >= 0 && y < 8 && g->board[x][y] == -turn) {
            ++cnt; x += dx[dir]; y += dy[dir];
        }
        if (cnt > 0 && x >= 0 && x < 8 && y >= 0 && y < 8 && g->board[x][y] == turn)
            return 1;
    }
    return 0;
}

static int can_move(Game *g, int turn)
{
    int r, c;
    for (r = 0; r < 8; ++r)
        for (c = 0; c < 8; ++c)
            if (valid_move(g, turn, r, c)) return 1;
    return 0;
}

static void flip_disk(Game *g, int turn, int r, int c)
{
    int dir;
    g->board[r][c] = (char)turn;
    for (dir = 0; dir < 8; ++dir) {
        int x = r + dx[dir], y = c + dy[dir], cnt = 0;
        while (x >= 0 && x < 8 && y >= 0 && y < 8 && g->board[x][y] == -turn) {
            ++cnt; x += dx[dir]; y += dy[dir];
        }
        if (cnt > 0 && x >= 0 && x < 8 && y >= 0 && y < 8 && g->board[x][y] == turn) {
            x = r + dx[dir]; y = c + dy[dir];
            while (g->board[x][y] == -turn) {
                g->board[x][y] = (char)turn;
                x += dx[dir]; y += dy[dir];
            }
        }
    }
}

static void count_piece(Game *g, int *black, int *white)
{
    int r, c;
    *black = *white = 0;
    for (r = 0; r < 8; ++r)
        for (c = 0; c < 8; ++c) {
            if (g->board[r][c] == MARK_X) ++*black;
            else if (g->board[r][c] == MARK_O) ++*white;
        }
}

static void send_board_one(Game *g, int fd)
{
    char buf[512];
    int len = 0, r, c;
    len += snprintf(buf + len, sizeof(buf) - (size_t)len, "BOARD %d\n", g->game_id);
    for (r = 0; r < 8; ++r) {
        for (c = 0; c < 8; ++c)
            len += snprintf(buf + len, sizeof(buf) - (size_t)len, "%d ", g->board[r][c]);
        len += snprintf(buf + len, sizeof(buf) - (size_t)len, "\n");
    }
    Writen(fd, buf, (size_t)len);
}

static void broadcast_board(Game *g)
{
    int i;
    send_board_one(g, g->black.fd);
    send_board_one(g, g->white.fd);
    for (i = 0; i < g->spectator_count; ++i)
        if (g->spectators[i].player.fd >= 0) send_board_one(g, g->spectators[i].player.fd);
}

static double odds(Game *g, int target)
{
    long long total = g->black_pool + g->white_pool;
    long long pool = target == BET_BLACK ? g->black_pool : g->white_pool;
    return pool == 0 ? 0.0 : (double)total / (double)pool;
}

static void send_odds(Game *g, int fd)
{
    char buf[160];
    int n = snprintf(buf, sizeof(buf), "21 %.2f %.2f %lld %lld\n",
                     odds(g, BET_BLACK), odds(g, BET_WHITE),
                     g->black_pool, g->white_pool);
    Writen(fd, buf, (size_t)n);
}

static void send_coins(const Player *player)
{
    char msg[64];
    int n = snprintf(msg, sizeof(msg), "23 %d\n", db_get_coins(player->username));
    Writen(player->fd, msg, (size_t)n);
}

static void broadcast_odds(Game *g)
{
    int i;
    for (i = 0; i < g->spectator_count; ++i)
        if (g->spectators[i].player.fd >= 0) send_odds(g, g->spectators[i].player.fd);
}

static int add_spectator(Game *g, Player p)
{
    Spectator *s;
    char msg[256];
    int n;
    if (g->spectator_count >= MAX_SPECTATORS) return -1;
    s = &g->spectators[g->spectator_count++];
    memset(s, 0, sizeof(*s));
    s->player = p;
    n = snprintf(msg, sizeof(msg), "13 %d %s %s\n",
                 g->game_id, g->black.username, g->white.username);
    Writen(p.fd, msg, (size_t)n);
    send_board_one(g, p.fd);
    send_odds(g, p.fd);
    send_coins(&p);
    return 0;
}

static void close_spectator(Game *g, int index)
{
    close(g->spectators[index].player.fd);
    g->spectators[index].player.fd = -1;
}

static void handle_bet(Game *g, int index, const char *line)
{
    Spectator *s = &g->spectators[index];
    int cmd, target, amount;
    if (sscanf(line, "%d %d %d", &cmd, &target, &amount) != 3 || cmd != 20 ||
        (target != BET_BLACK && target != BET_WHITE) || amount <= 0 || s->has_bet) {
        send_ack(s->player.fd, ACK_BAD_REQUEST);
        return;
    }
    if (!g->betting_open) {
        send_ack(s->player.fd, ACK_BET_CLOSED);
        return;
    }
    if (db_take_bet(g->game_id, s->player.username, target, amount) != 0) {
        send_ack(s->player.fd, ACK_NO_COINS);
        return;
    }
    s->target = target;
    s->amount = amount;
    s->has_bet = 1;
    if (target == BET_BLACK) g->black_pool += amount;
    else g->white_pool += amount;
    send_ack(s->player.fd, ACK_OK);
    send_coins(&s->player);
    broadcast_odds(g);
}

static void settle_bets(Game *g, int winner)
{
    int i;
    long long total = g->black_pool + g->white_pool;
    long long winner_pool = winner == BET_BLACK ? g->black_pool : g->white_pool;
    for (i = 0; i < g->spectator_count; ++i) {
        Spectator *s = &g->spectators[i];
        char msg[128];
        int coins, n;
        if (s->player.fd < 0 || !s->has_bet) continue;
        if (winner == 0) s->payout = s->amount;
        else if (s->target == winner && winner_pool > 0)
            s->payout = (int)(((long long)s->amount * total) / winner_pool);
        else s->payout = 0;
        if (s->payout > 0) db_pay_bet(g->game_id, s->player.username, s->payout);
        coins = db_get_coins(s->player.username);
        n = snprintf(msg, sizeof(msg), "22 %d %d\n", s->payout, coins);
        Writen(s->player.fd, msg, (size_t)n);
    }
}
void send_not_move(int fd,int turn){
    char msg[256]={0};
    sprintf(msg,"3 %d\n",turn);
    Writen(fd,msg,strlen(msg));
}

static int process_player_line(Game *g, Player *current, const char *line)
{
    int cmd, r, c;
    if (sscanf(line, "%d", &cmd) != 1) return 0;
    if (cmd == 6) return -1;
    if (cmd != 2 || sscanf(line, "%d %d %d", &cmd, &r, &c) != 3) {
        send_ack(current->fd, ACK_BAD_REQUEST);
        return 0;
    }
    if (!valid_move(g, g->turn, r, c)) {
        send_ack(current->fd, ACK_BAD_REQUEST);
        return 0;
    }
    flip_disk(g, g->turn, r, c);
    send_ack(current->fd, ACK_OK);
    broadcast_board(g);
    g->turn = -g->turn;
    g->pass_count = 0;
    return 0;
}

static void game_process(int ipc_fd, int game_id, Player p1, Player p2)
{
    Game g;
    Player *discon=NULL;
    int running = 1;
    init_game(&g, game_id, p1, p2);
    db_init(); 
    {
        char msg[128];
        int n = snprintf(msg, sizeof(msg), "START %d %d\n", MARK_X, game_id);
        Writen(p1.fd, msg, (size_t)n);
        n = snprintf(msg, sizeof(msg), "START %d %d\n", MARK_O, game_id);
        Writen(p2.fd, msg, (size_t)n);
    }
    broadcast_board(&g);

    while (running) {
        fd_set rfds;
        int maxfd = ipc_fd, i, rc;
        Player *current;
        FD_ZERO(&rfds);
        FD_SET(ipc_fd, &rfds);
        FD_SET(g.black.fd, &rfds);
        FD_SET(g.white.fd, &rfds);
        if (g.black.fd > maxfd) maxfd = g.black.fd;
        if (g.white.fd > maxfd) maxfd = g.white.fd;
        for (i = 0; i < g.spectator_count; ++i) {
            int fd = g.spectators[i].player.fd;
            if (fd >= 0) { FD_SET(fd, &rfds); if (fd > maxfd) maxfd = fd; }
        }
        rc = select(maxfd + 1, &rfds, NULL, NULL, NULL);
        if (rc < 0) { if (errno == EINTR) continue; break; }

        if (FD_ISSET(ipc_fd, &rfds)) {
            Player spectator;
            if (recv_fd_with_user(ipc_fd, &spectator) == 0) {
                if (add_spectator(&g, spectator) != 0) close(spectator.fd);
            }
        }

        for (i = 0; i < g.spectator_count; ++i) {
            int fd = g.spectators[i].player.fd;
            if (fd >= 0 && FD_ISSET(fd, &rfds)) {
                char line[256];
                if (Readline(fd, line, sizeof(line)) <= 0) close_spectator(&g, i);
                else handle_bet(&g, i, line);
            }
        }

        current = g.turn == MARK_X ? &g.black : &g.white;
        {
            Player *other = g.turn == MARK_X ? &g.white : &g.black;
            if (FD_ISSET(other->fd, &rfds)) {
                char line[256];
                if (Readline(other->fd, line, sizeof(line)) <= 0)  {running = 0;discon=other;}
                else send_ack(other->fd, ACK_NOT_YOUR_TURN);
            }
            if (running && FD_ISSET(current->fd, &rfds)) {
                char line[256];
                if (Readline(current->fd, line, sizeof(line)) <= 0 ||
                    process_player_line(&g, current, line) < 0) {running = 0;discon=current;}
            }
        }
        while (running && !can_move(&g, g.turn)) {
            ++g.pass_count;
            send_not_move(p1.fd,g.turn);
            send_not_move(p2.fd,g.turn);
            if (g.pass_count >= 2) { running = 0; break; }
            g.turn = -g.turn;
        }
        if (running && !can_move(&g, MARK_X) && !can_move(&g, MARK_O)) running = 0;
        
    }

    g.betting_open = 0;
    for (int i = 0; i < g.spectator_count; ++i)
        if (g.spectators[i].player.fd >= 0) Writen(g.spectators[i].player.fd, "24\n", 3);

    {
        int black, white, winner;
        char result[64];
        int n;
        count_piece(&g, &black, &white);
        if (discon == NULL)
            winner = black > white ? BET_BLACK : (white > black ? BET_WHITE : 0);
        else
            winner = discon == &g.black ? BET_WHITE : BET_BLACK;
        if (winner == BET_BLACK) 
            db_result(g.black.username, g.white.username);
        else if (winner == BET_WHITE) 
            db_result(g.white.username, g.black.username);
        settle_bets(&g, winner);
        if (db_finish_game(g.game_id, black, white, winner) != 0)
            fprintf(stderr, "[GAME-DB] failed to save result game=%d\n", g.game_id);
        n = snprintf(result, sizeof(result), "7 %d %d %d\n", black, white,winner);
        Writen(g.black.fd, result, (size_t)n);
        Writen(g.white.fd, result, (size_t)n);
        for (int i = 0; i < g.spectator_count; ++i)
            if (g.spectators[i].player.fd >= 0) Writen(g.spectators[i].player.fd, result, (size_t)n);
    }

    for (int i = 0; i < g.spectator_count; ++i)
        if (g.spectators[i].player.fd >= 0) close(g.spectators[i].player.fd);
    close(g.black.fd);
    close(g.white.fd);
    close(ipc_fd);
    db_close();
    _exit(0);
}

static void reap_games(ActiveGame games[])
{
    int status, i;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (i = 0; i < MAX_GAMES; ++i) {
            if (games[i].active && games[i].pid == pid) {
                close(games[i].ipc_fd);
                games[i].active = 0;
                break;
            }
        }
    }
}

static ActiveGame *find_game(ActiveGame games[], int game_id)
{
    int i;
    for (i = 0; i < MAX_GAMES; ++i)
        if (games[i].active && games[i].game_id == game_id) return &games[i];
    return NULL;
}

static int send_text(int fd, const char *text)
{
    size_t left = strlen(text);
    const char *p = text;
    while (left > 0) {
        ssize_t n = send(fd, p, left, MSG_NOSIGNAL);
        if (n > 0) { p += n; left -= (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        return -1;
    }
    return 0;
}

static int set_nonblocking(int fd, int enabled)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    if (enabled) flags |= O_NONBLOCK;
    else flags &= ~O_NONBLOCK;
    return fcntl(fd, F_SETFL, flags);
}

static void pending_close(PendingClient *c)
{
    if (c->fd >= 0) close(c->fd);
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->state = CLIENT_UNUSED;
}

static int pending_add(PendingClient clients[], int fd)
{
    int i;
    for (i = 0; i < MAX_PENDING_CLIENTS; ++i) {
        if (clients[i].state == CLIENT_UNUSED) {
            memset(&clients[i], 0, sizeof(clients[i]));
            clients[i].fd = fd;
            clients[i].state = CLIENT_WAIT_LOGIN;
            return i;
        }
    }
    return -1;
}

/* Returns 1 with one complete line, 0 if no full line, -1 on disconnect/error. */
static int pending_read_line(PendingClient *c, char *line, size_t line_size)
{
    char *nl;
    size_t line_len, remain;

    nl = memchr(c->input, '\n', c->input_len);
    if (nl != NULL) {
        line_len = (size_t)(nl - c->input) + 1;
        if (line_len >= line_size) return -1;
        memcpy(line, c->input, line_len);
        line[line_len] = '\0';
        remain = c->input_len - line_len;
        memmove(c->input, c->input + line_len, remain);
        c->input_len = remain;
        return 1;
    }

    for (;;) {
        ssize_t n;
        if (c->input_len == sizeof(c->input)) return -1;
        n = recv(c->fd, c->input + c->input_len,
                 sizeof(c->input) - c->input_len, 0);
        if (n > 0) {
            c->input_len += (size_t)n;
            nl = memchr(c->input, '\n', c->input_len);
            if (nl == NULL) continue;
            line_len = (size_t)(nl - c->input) + 1;
            if (line_len >= line_size) return -1;
            memcpy(line, c->input, line_len);
            line[line_len] = '\0';
            remain = c->input_len - line_len;
            memmove(c->input, c->input + line_len, remain);
            c->input_len = remain;
            return 1;
        }
        if (n == 0) return -1;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        return -1;
    }
}

static int send_match_waiting(int fd)
{
    return send_text(fd, "14 0\n");
}

static int send_match_found(int fd, int game_id, int color,
                            const char *opponent)
{
    char msg[160];
    snprintf(msg, sizeof(msg), "14 1 %d %d %s\n",
             game_id, color, opponent);
    return send_text(fd, msg);
}

static int send_game_list(int fd, ActiveGame games[])
{
    int i;
    char buf[256];
    for (i = 0; i < MAX_GAMES; ++i) {
        if (games[i].active) {
            snprintf(buf, sizeof(buf), "11 %d %s %s\n",
                     games[i].game_id, games[i].black, games[i].white);
            if (send_text(fd, buf) < 0) return -1;
        }
    }
    return send_text(fd, "12\n");
}

int main(void)
{
    int listenfd;
    int waiting = 0;

    Player waiting_player;
    ActiveGame games[MAX_GAMES];
    PendingClient clients[MAX_PENDING_CLIENTS];
    struct sockaddr_in servaddr;
    int i;

    memset(games, 0, sizeof(games));
    memset(clients, 0, sizeof(clients));
    for (i = 0; i < MAX_PENDING_CLIENTS; ++i) clients[i].fd = -1;

    signal(SIGPIPE, SIG_IGN);
    if (db_init() != 0) return 1;

    listenfd = Socket(AF_INET, SOCK_STREAM, 0);
    memset(&servaddr, 0, sizeof(servaddr));
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = htonl(INADDR_ANY);
    servaddr.sin_port = htons(SERV_PORT + 10);
    Bind(listenfd, (SA *)&servaddr, sizeof(servaddr));
    Listen(listenfd, 64);

    printf("[SERVER] listening on port %d\n", SERV_PORT + 10);
    fflush(stdout);

    for (;;) {
        fd_set rfds;
        int maxfd = listenfd;
        int rc;

        reap_games(games);
        FD_ZERO(&rfds);
        FD_SET(listenfd, &rfds);

        for (i = 0; i < MAX_PENDING_CLIENTS; ++i) {
            if (clients[i].state != CLIENT_UNUSED) {
                FD_SET(clients[i].fd, &rfds);
                if (clients[i].fd > maxfd) maxfd = clients[i].fd;
            }
        }

        rc = select(maxfd + 1, &rfds, NULL, NULL, NULL);
        if (rc < 0) {
            if (errno == EINTR) continue;
            perror("select");
            break;
        }

        if (FD_ISSET(listenfd, &rfds)) {
            int connfd = Accept(listenfd, NULL, NULL);
            if (set_nonblocking(connfd, 1) < 0 ||
                pending_add(clients, connfd) < 0) {
                send_text(connfd, "9 5\n");
                close(connfd);
            } else {
                printf("[CONNECT] fd=%d\n", connfd);
                fflush(stdout);
            }
        }

        for (i = 0; i < MAX_PENDING_CLIENTS; ++i) {
            PendingClient *c = &clients[i];
            int keep_processing = 1;

            if (c->state == CLIENT_UNUSED) continue;
            if (!FD_ISSET(c->fd, &rfds) && c->input_len == 0) continue;

            while (keep_processing && c->state != CLIENT_UNUSED) {
                char line[512];
                int line_rc = pending_read_line(c, line, sizeof(line));
                if (line_rc < 0) {
                    printf("[DISCONNECT] fd=%d user=%s\n", c->fd, c->username);
                    pending_close(c);
                    break;
                }
                if (line_rc == 0) break;

                if (c->state == CLIENT_WAIT_LOGIN) {
                    int cmd;
                    char password[64];
                    printf("[LOGIN-TRY] fd=%d line='%s'\n",c->fd, line);fflush(stdout);
                    int ret = sscanf(line,"%d %63s %63s",&cmd,c->username,password);

                    if (ret != 3 || cmd != 0) {
                        printf("[PARSE FAIL]\n");
                        send_text(c->fd, "9 5\n");
                        pending_close(c);
                        break;
                    }

                    int ok = db_login(c->username, password);

                    printf("[DBLOGIN] user=%s result=%d\n",
                        c->username,
                        ok);
                    fflush(stdout);

                    if (!ok) {
                        printf("[MYSQL ERROR] %s\n",
                            mysql_error(conn));
                        fflush(stdout);

                        send_text(c->fd, "9 5\n");
                        pending_close(c);
                        break;
                    }

                    if (send_text(c->fd, "9 0\n") < 0 ||
                        send_game_list(c->fd, games) < 0) {
                        pending_close(c);
                        break;
                    }
                    c->state = CLIENT_WAIT_MODE;
                    printf("[LOGIN] %s fd=%d\n", c->username, c->fd);
                    fflush(stdout);
                    continue;
                }

                if (c->state == CLIENT_WAIT_MODE) {
                    int cmd, mode, game_id = 0;
                    int fields = sscanf(line, "%d %d %d", &cmd, &mode, &game_id);
                    Player player;

                    if (fields < 2 || cmd != 10) {
                        send_text(c->fd, "9 5\n");
                        continue;
                    }

                    player.fd = c->fd;
                    snprintf(player.username, sizeof(player.username), "%s", c->username);

                    if (mode == 1) {
                        ActiveGame *ag = fields == 3 ? find_game(games, game_id) : NULL;
                        if (ag == NULL) {
                            send_text(c->fd, "9 5\n");
                            continue;
                        }

                        set_nonblocking(c->fd, 0);
                        if (send_fd_with_user(ag->ipc_fd, c->fd, c->username) < 0) {
                            send_text(c->fd, "9 5\n");
                            pending_close(c);
                        } else {
                            close(c->fd);
                            c->fd = -1;
                            c->state = CLIENT_UNUSED;
                            c->input_len = 0;
                        }
                        break;
                    }
                    else if (mode == 2) {
                        if (fields != 2) {
                            send_text(c->fd, "9 5\n");
                        } else {
                            reap_games(games);
                            if (send_game_list(c->fd, games) < 0)
                                pending_close(c);
                        }
                        continue;
                    }

                    else if (mode != 0) {
                        send_text(c->fd, "9 5\n");
                        continue;
                    }

                    /* The game child uses Readline(), so restore blocking mode. */
                    set_nonblocking(c->fd, 0);
                    c->fd = -1;
                    c->state = CLIENT_UNUSED;
                    c->input_len = 0;

                    if (!waiting) {
                        waiting_player = player;
                        waiting = 1;
                        printf("[MATCH] %s waiting\n", player.username);
                        fflush(stdout);
                        if (send_match_waiting(player.fd) < 0) {
                            close(player.fd);
                            waiting = 0;
                        }
                    } else {
                        int sv[2], slot;
                        int this_game_id;
                        Player p1 = waiting_player;
                        Player p2 = player;
                        pid_t pid;
                        waiting = 0;

                        for (slot = 0;
                             slot < MAX_GAMES && games[slot].active;
                             ++slot) {}

                        if (slot == MAX_GAMES ||
                            socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) < 0) {
                            send_text(p1.fd, "9 5\n");
                            send_text(p2.fd, "9 5\n");
                            close(p1.fd);
                            close(p2.fd);
                            break;
                        }

                        this_game_id = db_create_game(p1.username, p2.username);
                        if (this_game_id < 0) {
                            fprintf(stderr, "[GAME-DB] could not create game record\n");
                            close(sv[0]); close(sv[1]);
                            send_text(p1.fd, "9 5\n");
                            send_text(p2.fd, "9 5\n");
                            close(p1.fd); close(p2.fd);
                            break;
                        }

                        if (send_match_found(p1.fd, this_game_id,
                                             MARK_X, p2.username) < 0 ||
                            send_match_found(p2.fd, this_game_id,
                                             MARK_O, p1.username) < 0) {
                            close(sv[0]); close(sv[1]);
                            close(p1.fd); close(p2.fd);
                            break;
                        }

                        pid = Fork();
                        if (pid == 0) {
                            int j;
                            close(sv[0]);
                            close(listenfd);
                            for (j = 0; j < MAX_PENDING_CLIENTS; ++j)
                                if (clients[j].state != CLIENT_UNUSED)
                                    close(clients[j].fd);
                            for (j = 0; j < MAX_GAMES; ++j)
                                if (games[j].active) close(games[j].ipc_fd);
                            conn = NULL;
                            game_process(sv[1], this_game_id, p1, p2);
                        }

                        close(sv[1]);
                        close(p1.fd);
                        close(p2.fd);
                        games[slot].active = 1;
                        games[slot].game_id = this_game_id;
                        games[slot].pid = pid;
                        games[slot].ipc_fd = sv[0];
                        snprintf(games[slot].black,
                                 sizeof(games[slot].black), "%s", p1.username);
                        snprintf(games[slot].white,
                                 sizeof(games[slot].white), "%s", p2.username);


                        printf("[MATCH] game=%d %s vs %s\n",
                               this_game_id, p1.username, p2.username);
                        fflush(stdout);
                    }
                    keep_processing = 0;
                }
            }
        }
    }

    close(listenfd);
    db_close();
    return 0;
}
