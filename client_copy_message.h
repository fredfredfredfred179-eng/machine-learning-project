#ifndef CLIENT_COPY_MESSAGE_H
#define CLIENT_COPY_MESSAGE_H

#define CLIENT_COPY_BLACK (-1)
#define CLIENT_COPY_WHITE 1
#define CLIENT_COPY_EMPTY 0

typedef enum {
    CLIENT_COPY_WAITING,
    CLIENT_COPY_PLAYING,
    CLIENT_COPY_YOUR_TURN,
    CLIENT_COPY_FINISHED,
    CLIENT_COPY_ERROR
} ClientCopyState;

typedef struct {
    int board[8][8];
    int turn;
    int player;
    int winner;
    ClientCopyState state;
    char status[160];
} ClientCopyView;

/* Callbacks run on the caller's network thread. get_move blocks until the
 * user selects a square; return zero to close without sending a command.
 * Only one game may run at a time, as in the original client. */
typedef void (*ClientCopyUpdate)(const ClientCopyView *view, void *data);
typedef int (*ClientCopyGetMove)(int *row, int *col, void *data);

int client_copy_message_connect(const char *address);
int client_copy_message_play(int fd, const char *name, ClientCopyUpdate update,
                             ClientCopyGetMove get_move, void *data);
int client_copy_valid_move(const int position[8][8], int turn, int row, int col);

#endif
