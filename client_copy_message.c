#include "unp.h"
#include "client_copy_message.h"
#include<string.h>

#define BLACK CLIENT_COPY_BLACK
#define WHITE CLIENT_COPY_WHITE
#define EMPTY CLIENT_COPY_EMPTY

/* The original blocking login / START / BOARD / move / ACK flow lives here.
 * GTK only replaces scanf/printf through these two callbacks. */
static int confd;
static int curtutn;
static int board[8][8];
static const int dx[8] = {-1,-1,-1,0,0,1,1,1};
static const int dy[8] = {-1,0,1,-1,1,-1,0,1};
static ClientCopyView view;
static ClientCopyUpdate update_view;
static ClientCopyGetMove read_move;
static void *callback_data;

static void publish(ClientCopyState state, const char *status)
{
    memcpy(view.board, board, sizeof(board));
    view.turn = curtutn;
    view.state = state;
    snprintf(view.status, sizeof(view.status), "%s", status);
    update_view(&view, callback_data);
}

int client_copy_message_connect(const char *address)
{
    struct sockaddr_in servaddr;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    bzero(&servaddr, sizeof(servaddr));
    servaddr.sin_family = AF_INET;
    servaddr.sin_port = htons(SERV_PORT + 10);
    if (inet_pton(AF_INET, address, &servaddr.sin_addr) != 1) {
        close(fd);
        errno = EINVAL;
        return -1;
    }

    /* Bound connection time so closing the window also works when the server
     * is unreachable. This changes no application messages. */
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        goto failed;
    if (connect(fd, (SA *)&servaddr, sizeof(servaddr)) < 0) {
        if (errno != EINPROGRESS)
            goto failed;
        struct pollfd pending = { .fd = fd, .events = POLLOUT };
        int ready;
        do {
            ready = poll(&pending, 1, 5000);
        } while (ready < 0 && errno == EINTR);
        if (ready <= 0) {
            if (ready == 0)
                errno = ETIMEDOUT;
            goto failed;
        }
        int error = 0;
        socklen_t length = sizeof(error);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0)
            goto failed;
        if (error) {
            errno = error;
            goto failed;
        }
    }
    if (fcntl(fd, F_SETFL, flags) < 0)
        goto failed;
    return fd;
failed: {
    int error = errno;
    close(fd);
    errno = error;
    return -1;
}
}

static int login(const char *name)
{
    char buf[70] = {0};
    sprintf(buf,"%d %s\n",0,name);
    if (writen(confd,buf,strlen(buf)) < 0 ||
        readline(confd,buf,sizeof(buf)-1) <= 0)
        return -1;
    return strcmp(buf,"9 0\n");
}

static int wait_to_start(int *bow)
{
    char buf[64] = {0};
    if (readline(confd,buf,sizeof(buf)-1) <= 0)
        return -1;
    if (!strcmp(buf,"Waiting for opponent...\n")) {
        publish(CLIENT_COPY_WAITING, "Waiting for opponent");
        if (readline(confd,buf,sizeof(buf)-1) <= 0)
            return -1;
    }
    if (sscanf(buf,"START %d",bow) != 1 || (*bow != BLACK && *bow != WHITE))
        return -1;
    return 0;
}

static void board_init(void)
{
    memset(board, 0, sizeof(board));
    board[3][3]=WHITE;
    board[4][4]=WHITE;
    board[3][4]=BLACK;
    board[4][3]=BLACK;
}

int client_copy_valid_move(const int position[8][8], int turn, int r, int c)
{
    if (r<0 || r>=8 || c<0 || c>=8 || position[r][c]!=EMPTY)
        return 0;
    int opp=-turn;
    for (int dir=0; dir<8; dir++) {
        int x=r+dx[dir], y=c+dy[dir], cnt=0;
        while (x>=0 && x<8 && y>=0 && y<8 && position[x][y]==opp) {
            cnt++;
            x+=dx[dir];
            y+=dy[dir];
        }
        if (cnt>0 && x>=0 && x<8 && y>=0 && y<8 && position[x][y]==turn)
            return 1;
    }
    return 0;
}

static void flip_disk(int turn,int r,int c)
{
    int opp=-turn;
    board[r][c]=turn;
    for (int dir=0;dir<8;dir++) {
        int x=r+dx[dir], y=c+dy[dir], cnt=0;
        while (x>=0 && x<8 && y>=0 && y<8 && board[x][y]==opp) {
            cnt++;
            x+=dx[dir];
            y+=dy[dir];
        }
        if (cnt>0 && x>=0 && x<8 && y>=0 && y<8 && board[x][y]==turn) {
            x=r+dx[dir];
            y=c+dy[dir];
            while (board[x][y]==opp) {
                board[x][y]=turn;
                x+=dx[dir];
                y+=dy[dir];
            }
        }
    }
}

static int input(void)
{
    for (;;) {
        int row, col;
        publish(CLIENT_COPY_YOUR_TURN, "輪到你了");
        if (!read_move(&row, &col, callback_data))
            return -1;
        if (!client_copy_valid_move(board,curtutn,row,col)) {
            publish(CLIENT_COPY_PLAYING, "無效落點");
            continue;
        }
        char buf[64]={0};
        sprintf(buf,"%d %d %d\n",2,row,col);
        if (writen(confd,buf,strlen(buf)) < 0 ||
            readline(confd,buf,sizeof(buf)-1) <= 0)
            return -1;
        int ctl,co;
        if (sscanf(buf,"%d %d",&ctl,&co) != 2 || ctl != 9)
            return -1;
        if (co==0) {
            flip_disk(curtutn,row,col);
            publish(CLIENT_COPY_PLAYING, "waiting");
            return 0;
        }else 
        publish(CLIENT_COPY_PLAYING, "rejected");
    }
}

static int read_board(void)
{
    char buf[64]={0};
    for (int i=0;i<8;i++) {
        if (readline(confd,buf,sizeof(buf)-1) <= 0)
            return -1;
        char *win=buf;
        for (int j=0;j<8;j++) {
            if (sscanf(win,"%d",&board[i][j]) != 1)
                return -1;
            if (j != 7) {
                win=strpbrk(win," ");
                if (win==NULL)
                    return -1;
                win++;
            }
        }
    }
    curtutn=-curtutn;
    return 0;
}

static int in_game(int plr)
{
    board_init();
    for (;;) {
        char buf[64]={0};
        if (readline(confd,buf,sizeof(buf)-1) <= 0)
            return -1;
        if (!strcmp(buf,"BOARD\n")) {
            if (read_board() < 0)
                return -1;
        } else if (!strcmp(buf,"3\n")) {
            curtutn=-curtutn;
        } else if (!strcmp(buf,"6\n")) {
            view.winner=plr;
            publish(CLIENT_COPY_FINISHED, "opponent leave");
            return 0;
        } else {
            int ctl,wc,bc;
            if (sscanf(buf,"%d %d %d",&ctl,&bc,&wc) != 3 || ctl != 7)
                return -1;
            view.winner = bc>wc ? BLACK : bc<wc ? WHITE : EMPTY;
            char status[160];
            snprintf(status, sizeof(status), "%s black %d:white %d",
                     view.winner==EMPTY ? "draw" : view.winner==plr ? "win" : "loss", bc, wc);
            publish(CLIENT_COPY_FINISHED, status);
            return 0;
        }
        publish(CLIENT_COPY_PLAYING, curtutn==plr ? "your turn" : "opponent's turn");
        if (curtutn==plr) {
            int can_move=0;
            for (int r=0; r<8 && !can_move; r++)
                for (int c=0; c<8 && !can_move; c++)
                    can_move=client_copy_valid_move(board,curtutn,r,c);
            /* The server handles passes itself. With no legal square, keep
             * receiving its pass/result rather than waiting for a GUI click. */
            if (can_move && input() < 0)
                return -1;
            if (!can_move) {
                curtutn=-curtutn;
                publish(CLIENT_COPY_PLAYING, "no avalible position");
            }
        }
    }
}

int client_copy_message_play(int fd, const char *name, ClientCopyUpdate update,
                             ClientCopyGetMove get_move, void *data)
{
    confd=fd;
    curtutn=WHITE;
    memset(board, 0, sizeof(board));
    memset(&view, 0, sizeof(view));
    update_view=update;
    read_move=get_move;
    callback_data=data;
    //publish(CLIENT_COPY_WAITING, "正在登入");
    if (login(name)) {
        publish(CLIENT_COPY_ERROR, "登入失敗");
        return -1;
    }
    publish(CLIENT_COPY_WAITING, "等待對手");
    int bow;
    if (wait_to_start(&bow) < 0) {
        publish(CLIENT_COPY_ERROR, "等待對手時連線已中斷");
        return -1;
    }
    view.player=bow;
    if (in_game(bow) < 0) {
        publish(CLIENT_COPY_ERROR, "連線已中斷或收到無效訊息");
        return -1;
    }
    return 0;
}
