#include "unp.h"
#include <pthread.h>
#include <semaphore.h>

#define debug 
#define BLACK -1
#define WHITE 1
#define EMPTY 0
int confd;
int curtutn=WHITE;
int board[8][8];
int dx[8]={-1,-1,-1,0,0,1,1,1};
int dy[8]={-1,0,1,-1,1,-1,0,1};
sem_t board_mux;
void con(char *addr){
    struct sockaddr_in	servaddr;
    confd = Socket(AF_INET, SOCK_STREAM, 0);

	bzero(&servaddr, sizeof(servaddr));
	servaddr.sin_family = AF_INET;
	servaddr.sin_port = htons(SERV_PORT + 10);
	Inet_pton(AF_INET, addr, &servaddr.sin_addr);

	Connect(confd, (SA *) &servaddr, sizeof(servaddr));
}
int login(char *name){
    char buf[70]={0};
    scanf("%63s",name);
    sprintf(buf,"%d %s\n",0,name);
    writen(confd,buf,strlen(buf));
    #ifdef debug
        printf("send:%s",buf);
    #endif
    
    readline(confd,buf,sizeof(buf)-1);
    #ifdef debug
        printf("recv:%s",buf);
    #endif
    return strcmp(buf,"9 0\n");
}

int wait_to_start(){
    char buf[64]={0};
    readline(confd,buf,sizeof(buf)-1);
    #ifdef debug
        printf("recv:%s",buf);
    #endif
    if(!strcmp(buf,"Waiting for opponent...\n")){
        readline(confd,buf,sizeof(buf)-1);
        #ifdef debug
            printf("recv:%s",buf);
        #endif
    }
    int bow;
    sscanf(buf,"START %d",&bow);
    return bow;
}
void board_init(){
    sem_wait(&board_mux);
    board[3][3]=WHITE;
    board[4][4]=WHITE;
    board[3][4]=BLACK;
    board[4][3]=BLACK;
    sem_post(&board_mux);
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

void input(){
    repeat:
    int row,col;
    //
    #ifdef debug
        printf("in input\n");
    #endif
    int rn=scanf("%d %d",&row,&col);
    if(rn==EOF||rn==0) exit(0);
    //
    if(!valid_move(curtutn,row,col)){
        printf("invalid_move\n");
        goto repeat;
    }
    #ifdef debug
        printf("input valid\n");
    #endif
    char buf[64]={0};
    sprintf(buf,"%d %d %d\n",2,row,col);
    writen(confd,buf,strlen(buf));
    #ifdef debug
        printf("send:%s",buf);
    #endif

    readline(confd,buf,sizeof(buf)-1);
    #ifdef debug
        printf("recv:%s",buf);
    #endif
    int ctl,co;
    sscanf(buf,"%d %d",&ctl,&co);
    if(ctl==9){
        if(co==0){
            flip_disk(curtutn,row,col);
        }else{
            printf("invalid_move\n");
            goto repeat;
        }
    }

}
void in_turn(){
    input();
    //curtutn=-curtutn;
}
void not_turn(){
    ;
}
int quit();
void read_board(){
    char buf[64]={0};
    #ifdef debug
        //int sv;
        //sem_getvalue(&board_mux,&sv);
        //printf("in read board,mux=%d\n",sv);
    #endif
    sem_wait(&board_mux);
    for(int i=0;i<8;i++){
        readline(confd,buf,sizeof(buf)-1);
        char *win=buf;
        #ifdef debug
            //printf("recv:%s",buf);
        #endif
        for(int j=0;j<8;j++){
            sscanf(win,"%d",&board[i][j]);
            win=strpbrk(win," ")+1;
        }
    }
    sem_post(&board_mux);
    curtutn=-curtutn;
}
void temp_output(){
    sem_wait(&board_mux);
    for(int i=0;i<8;i++){
        for(int j=0;j<8;j++){
            printf("%2d  ",board[i][j]);
        }
        printf("\n");
    }
    sem_post(&board_mux);
}
int in_game(int bow){
    int plr=bow;
    board_init();
    while(1){
        
        char buf[64]={0};
        readline(confd,buf,sizeof(buf)-1);
        #ifdef debug
            printf("recv:%s",buf);
        #endif
        if(!strcmp(buf,"BOARD\n")){
            read_board();
            temp_output();
            ;
        }else if(!strcmp(buf,"3\n")){
            curtutn=-curtutn;
        }else if(!strcmp(buf,"6\n")){
            return plr;
        }else{
            int ctl,wc,bc;
            sscanf(buf,"%d %d %d",&ctl,&bc,&wc);
            if(bc>wc){
                return BLACK;
            }else if(bc<wc){
                return WHITE;
            }else{
                return EMPTY;
            }
        }
        if(curtutn==plr){
            in_turn();
        }else{
            not_turn();
        }
    }
}
int main(int argc,char** argv){
    sem_init(&board_mux,0,1);
	if (argc != 2)
		err_quit("usage: tcpcli <IPaddress>");
    con(argv[1]);
	char name[64]={0};
    if (login(name)){
        printf("server not avalible\n");
        exit(0);
    }
    int bow=wait_to_start();
    int res=in_game(bow);
    if(res==BLACK){
        printf("black win\n");
    }else if(res==WHITE){
        printf("white win\n");
    }else {
        printf("draw\n");
    }
}
