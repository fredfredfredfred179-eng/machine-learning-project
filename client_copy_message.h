#ifndef CLIENT_COPY_MESSAGE_H
#define CLIENT_COPY_MESSAGE_H
#define CLIENT_COPY_BLACK (-1)
#define CLIENT_COPY_WHITE 1
#define CLIENT_COPY_EMPTY 0
typedef enum { CLIENT_COPY_WAITING, CLIENT_COPY_PLAYING, CLIENT_COPY_YOUR_TURN, CLIENT_COPY_FINISHED, CLIENT_COPY_ERROR, CLIENT_COPY_LOBBY, CLIENT_COPY_SPECTATING } ClientCopyState;
typedef struct {
    int board[8][8];
    int player, turn, winner, game_id;
    ClientCopyState state;
    char status[256];
    char games[2048];
    int games_loading;
    char opponent[64];
    double black_odds, white_odds;
    long long black_pool, white_pool;
    int betting_open, has_bet, payout, coins;
} ClientCopyView;
typedef void (*ClientCopyUpdate)(const ClientCopyView *, void *);
typedef int (*ClientCopyGetMove)(int *, int *, void *);
typedef struct { int type, a, b; } ClientCopyCommand;
/* type: 1 match, 2 spectate (a=game id), 3 move (a=row,b=col),
 * 4 bet (a=side,b=amount), 5 refresh lobby game list */
typedef int (*ClientCopyNextCommand)(ClientCopyCommand *, void *);
int client_copy_message_connect(const char *address);
int client_copy_valid_move(const int board[8][8], int turn, int row, int col);
int client_copy_message_session(int fd, const char *name, const char *password,
                                ClientCopyUpdate update, ClientCopyNextCommand command, void *data);
#endif
