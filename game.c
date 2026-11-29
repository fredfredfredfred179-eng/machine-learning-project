#define EMPTY 0
#define BLACK -1
#define WHITE 1

typedef struct {
    int board[8][8];

    int turn;

    int p1_fd;
    int p2_fd;

    int black_cnt;
    int white_cnt;

} game_t;

void init_board(game_t *g)
{
    memset(g->board,0,sizeof(g->board));

    g->board[3][3]=WHITE;
    g->board[3][4]=BLACK;
    g->board[4][3]=BLACK;
    g->board[4][4]=WHITE;

    g->black_cnt=2;
    g->white_cnt=2;
}

int valid_move(
    game_t *g,
    int color,
    int row,
    int col);
void apply_move(
    game_t *g,
    int color,
    int row,
    int col);