#include "unp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <signal.h>

#define EMPTY 0
#define MARK_O 1
#define MARK_X -1

char board[8][8];
int dx[8]={-1,-1,-1,0,0,1,1,1};
int dy[8]={-1,0,1,-1,1,-1,0,1};
void send_ack(int fd,int code)
{
    char buf[64];

    sprintf(buf,"9 %d\n",code);

    Writen(fd,buf,strlen(buf));
}

int handle_login(int fd, char *username)
{
    char buf[1024];

    if(Readline(fd, buf, sizeof(buf)) <= 0)
        return -1;

    int cmd;

    if(sscanf(buf, "%d %63s", &cmd, username) != 2)
    {
        send_ack(fd, 5);
        return -1;
    }

    if(cmd != 0)
    {
        send_ack(fd, 5);
        return -1;
    }

    printf("User Login: %s\n", username);

    send_ack(fd, 0);

    return 0;
}
void init_board()
{
    memset(board,0,sizeof(board));

    board[3][3]=MARK_O;
    board[3][4]=MARK_X;
    board[4][3]=MARK_X;
    board[4][4]=MARK_O;
}
void broadcast_board(int p1, int p2)
{
    char buf[512];
    int len = 0;

    len += sprintf(buf + len, "BOARD\n");

    for(int i = 0; i < 8; i++)
    {
        for(int j = 0; j < 8; j++)
        {
            len += sprintf(buf + len, "%d ",
                           board[i][j]);
        }
        len += sprintf(buf + len, "\n");
    }

    Writen(p1, buf, len);
    Writen(p2, buf, len);
}
int valid_move(int turn,int r,int c)
{
    if(r<0||r>=8||c<0||c>=8)
        return 0;

    if(board[r][c]!=EMPTY)
        return 0;

    int opp=-turn;

    for(int dir=0;dir<8;dir++)
    {
        int x=r+dx[dir];
        int y=c+dy[dir];

        int cnt=0;

        while(x>=0&&x<8&&y>=0&&y<8 &&
              board[x][y]==opp)
        {
            cnt++;
            x+=dx[dir];
            y+=dy[dir];
        }

        if(cnt>0 &&
           x>=0&&x<8&&y>=0&&y<8 &&
           board[x][y]==turn)
            return 1;
    }

    return 0;
}

int can_move(int turn)
{
    for(int i=0;i<8;i++)
    {
        for(int j=0;j<8;j++)
        {
            if(valid_move(turn,i,j))
                return 1;
        }
    }

    return 0;
}

void flip_disk(int turn,int r,int c)
{
    int opp=-turn;

    board[r][c]=turn;

    for(int dir=0;dir<8;dir++)
    {
        int x=r+dx[dir];
        int y=c+dy[dir];

        int cnt=0;

        while(x>=0&&x<8&&y>=0&&y<8 &&
              board[x][y]==opp)
        {
            cnt++;
            x+=dx[dir];
            y+=dy[dir];
        }

        if(cnt>0 &&
           x>=0&&x<8&&y>=0&&y<8 &&
           board[x][y]==turn)
        {
            x=r+dx[dir];
            y=c+dy[dir];

            while(board[x][y]==opp)
            {
                board[x][y]=turn;

                x+=dx[dir];
                y+=dy[dir];
            }
        }
    }
}

void send_pass(int fd)
{
    Writen(fd,"3\n",2);
}

void count_piece(int *black,int *white)
{
    *black=0;
    *white=0;

    for(int i=0;i<8;i++)
    {
        for(int j=0;j<8;j++)
        {
            if(board[i][j]==MARK_X)
                (*black)++;

            else if(board[i][j]==MARK_O)
                (*white)++;
        }
    }
}

void send_game_over(int fd,
                    int black,
                    int white)
{
    char buf[64];

    sprintf(buf,
            "7 %d %d\n",
            black,
            white);

    Writen(fd,
           buf,
           strlen(buf));
}

int handle_move(
    int current_fd,
    int opponent_fd,
    int turn
)
{
    char buf[1024];

    while(1)
    {
        if(Readline(current_fd,buf,sizeof(buf)) <= 0)
            return -1;

        int cmd;

        sscanf(buf,"%d",&cmd);

        if(cmd == 2)
        {
            int r,c;

            sscanf(buf,"%d %d %d",
                    &cmd,
                    &r,
                    &c);

            if(!valid_move(turn,r,c))
            {
                send_ack(current_fd,5);
                continue;
            }

            flip_disk(turn,r,c);

            send_ack(current_fd,0);

            broadcast_board(current_fd,
                            opponent_fd);

            return 0;
        }

        else if(cmd == 3){
            if(can_move(turn))
            {
                send_ack(current_fd,5);
                continue;
            }

            send_ack(current_fd,0);

            Writen(opponent_fd,"3\n",2);

            return 0;
        }

        else if(cmd == 6)
        {
            Writen(opponent_fd,
                   "6\n",
                   2);

            return -1;
        }
        else if(cmd == 7)
        {
            int black;
            int white;

            sscanf(buf,
                "%d %d %d",
                &cmd,
                &black,
                &white);

            printf(
                "Game Over\n"
                "Black=%d White=%d\n",
                black,
                white
            );

            if(black > white)
                printf("Black Wins\n");
            else if(white > black)
                printf("White Wins\n");
            else
                printf("Draw\n");

            return 0;
        }
    }
}

void game_process(int p1, int p2)
{
    init_board();

    int turn = MARK_X;
    int pass_cnt = 0;
    Writen(p1, "START -1\n", 9);
    Writen(p2, "START 1\n", 8);

    broadcast_board(p1,p2);
    while(1)
    {
        if(!can_move(turn))
        {
            pass_cnt++;

            if(turn == MARK_X)
                send_pass(p2);
            else
                send_pass(p1);

            if(pass_cnt == 2)
                break;

            turn = -turn;
            continue;
        }

        pass_cnt = 0;

        if(turn == MARK_X)
        {
            if(handle_move(p1,p2,MARK_X) < 0)
                break;
        }
        else
        {
            if(handle_move(p2,p1,MARK_O) < 0)
                break;
        }

        turn = -turn;

        if(pass_cnt == 2)
            break;
    }

    int black;
    int white;

    count_piece(&black,
                &white);

    send_game_over(
        p1,
        black,
        white
    );

    send_game_over(
        p2,
        black,
        white
    );
}

void sig_chld(int signo)
{
    while(waitpid(-1, NULL, WNOHANG) > 0)
        ;
}

int main()
{
    int listenfd, connfd;
    pid_t pid;

    signal(SIGCHLD, sig_chld);

    listenfd = Socket(AF_INET, SOCK_STREAM, 0);

    struct sockaddr_in servaddr;
    memset(&servaddr, 0, sizeof(servaddr));

    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = htonl(INADDR_ANY);
    servaddr.sin_port = htons(SERV_PORT + 10);

    Bind(listenfd, (SA *)&servaddr, sizeof(servaddr));
    Listen(listenfd, 20);

    int waiting_fd = -1;

    while(1)
    {
        connfd = Accept(listenfd, NULL, NULL);

        char username[64];

        if(handle_login(connfd, username) < 0)
        {
            close(connfd);
            continue;
        }

        printf("%s waiting for game\n", username);

        if(waiting_fd == -1)
        {
            waiting_fd = connfd;

            char *msg = "Waiting for opponent...\n";

            Writen(connfd,
                msg,
                strlen(msg));
        }
        else
        {
            int p1 = waiting_fd;
            int p2 = connfd;

            waiting_fd = -1;

            pid_t pid = Fork();

            if(pid == 0)
            {
                close(listenfd);

                game_process(p1,p2);

                close(p1);
                close(p2);

                exit(0);
            }

            close(p1);
            close(p2);
        }
    }
}