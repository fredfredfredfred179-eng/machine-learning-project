#include "unp.h"
#include <pthread.h>
#include <semaphore.h>

#define debug 
#define BLACK -1
#define WHITE 1
#define EMPTY 0
#define MODE_ERROR     -1
#define MODE_PLAYER     0
#define MODE_SPECTATOR  1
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
    char password[64];
    char buf[128]={0};

    printf("Username: ");
    scanf("%63s",name);

    printf("Password: ");
    scanf("%63s",password);

    sprintf(buf,"0 %s %s\n",name,password);

    writen(confd,buf,strlen(buf));

    readline(confd,buf,sizeof(buf)-1);

    return strcmp(buf,"9 0\n");
}


static int read_lobby_games(void)
{
    char line[512], black[64], white[64];
    int id, count = 0;
    printf("Available games:\n");
    for (;;) {
        if (readline(confd, line, sizeof(line)) <= 0) return -1;
        if (!strcmp(line, "12\n")) break;
        if (sscanf(line, "11 %d %63s %63s", &id, black, white) != 3) return -1;
        printf("  %d: %s (black) vs %s (white)\n", id, black, white);
        count++;
    }
    if (!count) printf("  No active games.\n");
    return 0;
}

int enter_lobby(int *watch_game_id)
{
    char buf[128];

    printf("Login success\n");
    if (read_lobby_games() < 0) return MODE_ERROR;
    printf("\nAvailable commands:\n");
    printf("  10 0          Join matchmaking queue\n");
    printf("  10 1 game_id  Watch a running game\n");
    printf("  10 2          Refresh available games\n");

    while(1)
    {
        int cmd;
        int mode;
        int game_id;
        int fields;

        printf("> ");
        fflush(stdout);

        if(fgets(buf, sizeof(buf), stdin) == NULL)
        {
            return MODE_ERROR;
        }

        /*
         * 玩家模式輸入兩個欄位：
         * 10 0
         *
         * 觀戰模式輸入三個欄位：
         * 10 1 game_id
         */
        fields = sscanf(
            buf,
            "%d %d %d",
            &cmd,
            &mode,
            &game_id
        );

        if(fields < 2 || cmd != 10)
        {
            printf(
                "Invalid command.\n"
                "Use '10 0' to play or "
                "'10 1 game_id' to watch.\n"
            );

            continue;
        }

        if (mode == 2) {
            if (fields != 2) {
                printf("Correct format: 10 2\n");
                continue;
            }
            if (writen(confd, "10 2\n", 5) != 5 || read_lobby_games() < 0)
                return MODE_ERROR;
            continue;
        }

        /*
         * 加入玩家配對佇列。
         */
        if(mode == MODE_PLAYER)
        {
            if(fields != 2)
            {
                printf(
                    "Invalid matchmaking command.\n"
                    "Correct format: 10 0\n"
                );

                continue;
            }

            if(writen(
                    confd,
                    "10 0\n",
                    strlen("10 0\n")) !=
               (ssize_t)strlen("10 0\n"))
            {
                perror("writen");
                return MODE_ERROR;
            }

            printf(
                "Joined matchmaking queue.\n"
                "Waiting for another player...\n"
            );

            return MODE_PLAYER;
        }

        /*
         * 加入指定比賽觀戰。
         */
        if(mode == MODE_SPECTATOR)
        {
            char request[64];
            int length;

            if(fields != 3 || game_id <= 0)
            {
                printf(
                    "Invalid spectator command.\n"
                    "Correct format: 10 1 game_id\n"
                    "Example: 10 1 3\n"
                );

                continue;
            }

            length = snprintf(
                request,
                sizeof(request),
                "10 1 %d\n",
                game_id
            );

            if(length < 0 ||
               length >= (int)sizeof(request))
            {
                printf("Failed to build request.\n");
                return MODE_ERROR;
            }

            if(writen(
                    confd,
                    request,
                    (size_t)length) != length)
            {
                perror("writen");
                return MODE_ERROR;
            }

            /*
             * 將選擇的 game_id 傳回 main()。
             */
            if(watch_game_id != NULL)
            {
                *watch_game_id = game_id;
            }

            printf(
                "Joining game %d as spectator...\n",
                game_id
            );

            return MODE_SPECTATOR;
        }

        printf(
            "Unknown mode: %d\n"
            "Use '10 0' to play or "
            "'10 1 game_id' to watch.\n",
            mode
        );
    }
}
int wait_to_start(void)
{
    char buf[256];

    while(1)
    {
        int cmd;

        memset(buf, 0, sizeof(buf));

        if(readline(
                confd,
                buf,
                sizeof(buf) - 1) <= 0)
        {
            printf("Server disconnected while matching.\n");
            return EMPTY;
        }

#ifdef debug
        printf("recv:%s", buf);
#endif

        /*
         * 處理數字開頭的指令。
         */
        if(sscanf(buf, "%d", &cmd) == 1)
        {
            /*
             * 11：進行中的比賽資料。
             * 玩家模式可以先略過。
             */
            if(cmd == 11)
            {
                continue;
            }

            /*
             * 12：比賽清單傳送完成。
             * 不是配對失敗，繼續等待 14 或 START。
             */
            if(cmd == 12)
            {
                continue;
            }

            /*
             * 14 0：正在等待配對。
             * 14 1 game_id color opponent：配對成功。
             */
            if(cmd == 14)
            {
                int status;

                if(sscanf(buf,"%d %d",&cmd,&status) != 2)
                {
                    continue;
                }

                if(status == 0)
                {
                    printf("Waiting for opponent...\n");
                    continue;
                }

                if(status == 1)
                {
                    int game_id;
                    int color;
                    char opponent[64];

                    if(sscanf(buf,"%d %d %d %d %63s",&cmd,&status,&game_id,&color,opponent) == 5)
                    {
                        printf("Match found: game=%d, ""opponent=%s, color=%s\n",game_id,opponent,
                            color == BLACK? "BLACK": "WHITE");
                    }

                    /*
                     * 配對成功後仍要等待 START。
                     */
                    continue;
                }
            }

            /*
             * Server 拒絕配對要求。
             */
            if(cmd == 9)
            {
                int code;

                if(sscanf(buf,"%d %d",&cmd,&code) == 2 &&code != 0)
                {
                    printf(
                        "Matchmaking request rejected, "
                        "code=%d\n",
                        code
                    );

                    return EMPTY;
                }

                continue;
            }
        }

        /*
         * Server 的遊戲開始格式：
         *
         * START color game_id
         */
        if(strncmp(buf, "START ", 6) == 0)
        {
            int color;
            int game_id;

            if(sscanf(buf,"START %d %d",&color,&game_id) == 2 &&(color == BLACK ||color == WHITE))
            {
                printf("Game %d started. You are %s.\n",game_id,color == BLACK? "BLACK": "WHITE"
                );

                return color;
            }
        }
    }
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

        if(cnt>0 &&x>=0&&x<8&&y>=0&&y<8 &&board[x][y]==turn)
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

        while(x>=0&&x<8&&y>=0&&y<8 &&board[x][y]==opp)
        {
            cnt++;
            x+=dx[dir];
            y+=dy[dir];
        }

        if(cnt>0 &&x>=0&&x<8&&y>=0&&y<8 &&board[x][y]==turn)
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
void print_board(void)
{
    int black_count = 0;
    int white_count = 0;

    sem_wait(&board_mux);

    printf("\n      0   1   2   3   4   5   6   7\n");
    printf("    +---+---+---+---+---+---+---+---+\n");

    for(int i = 0; i < 8; i++)
    {
        printf(" %d  |", i);

        for(int j = 0; j < 8; j++)
        {
            char piece;

            if(board[i][j] == BLACK)
            {
                piece = 'X';
                black_count++;
            }
            else if(board[i][j] == WHITE)
            {
                piece = 'O';
                white_count++;
            }
            else
            {
                piece = '.';
            }

            printf(" %c |", piece);
        }

        printf("\n");
        printf("    +---+---+---+---+---+---+---+---+\n");
    }

    printf("Black(X): %d  White(O): %d  Turn: %s\n\n",
           black_count,
           white_count,
           curtutn == BLACK ? "BLACK" : "WHITE");

    fflush(stdout);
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
        if(strncmp(buf, "BOARD ", 6) == 0){
            read_board();
            print_board();
            ;
        }else if(strncmp(buf, "3 ", 2) == 0){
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
void spectator_loop(int expected_game_id)
{
    char buf[512];

    while(1)
    {
        int cmd;

        memset(buf, 0, sizeof(buf));

        if(readline(
                confd,
                buf,
                sizeof(buf) - 1) <= 0)
        {
            printf("Server disconnected.\n");
            return;
        }

        printf("recv:%s", buf);

        /*
         * 先解析訊息的 cmd。
         */
        if(sscanf(buf, "%d", &cmd) != 1)
        {
            /*
             * BOARD 不是數字開頭，所以另外處理。
             */
            if(strncmp(buf, "BOARD ", 6) == 0)
            {
                /*
                 * Server 在 BOARD game_id 後，
                 * 會繼續送出八行棋盤資料。
                 */
                read_board();
                print_board();
            }
            else
            {
                printf(
                    "Unknown server message: %s",
                    buf
                );
            }

            continue;
        }

        /*
         * 加入觀戰成功：
         *
         * 13 game_id black white
         */
        if(cmd == 13)
        {
            int game_id;
            char black[64];
            char white[64];

            if(sscanf(
                    buf,
                    "%d %d %63s %63s",
                    &cmd,
                    &game_id,
                    black,
                    white) != 4)
            {
                printf(
                    "Invalid spectator confirmation: %s",
                    buf
                );

                continue;
            }

            if(game_id != expected_game_id)
            {
                printf(
                    "Unexpected game ID: %d, expected: %d\n",
                    game_id,
                    expected_game_id
                );

                continue;
            }

            printf(
                "Watching game %d: "
                "%s (black) vs %s (white)\n",
                game_id,
                black,
                white
            );

            continue;
        }

        /*
         * 操作結果：
         *
         * 9 code
         */
        if(cmd == 9)
        {
            int code;

            if(sscanf(
                    buf,
                    "%d %d",
                    &cmd,
                    &code) != 2)
            {
                printf("Invalid ACK message\n");
                continue;
            }

            if(code == 0)
            {
                printf("Bet accepted.\n");
            }
            else if(code == 5)
            {
                printf(
                    "Invalid bet or you have already bet.\n"
                );
            }
            else if(code == 7)
            {
                printf(
                    "Not enough coins or database error.\n"
                );
            }
            else if(code == 8)
            {
                printf("Betting is closed.\n");
            }
            else
            {
                printf(
                    "Server returned error code: %d\n",
                    code
                );
            }

            continue;
        }

        /*
         * 賠率更新：
         *
         * 21 black_odds white_odds
         *    black_pool white_pool
         *
         * 範例：
         * 21 3.00 1.50 1000 2000
         */
        if(cmd == 21)
        {
            double black_odds;
            double white_odds;

            long long black_pool;
            long long white_pool;

            if(sscanf(
                    buf,
                    "%d %lf %lf %lld %lld",
                    &cmd,
                    &black_odds,
                    &white_odds,
                    &black_pool,
                    &white_pool) != 5)
            {
                printf(
                    "Invalid odds message: %s",
                    buf
                );

                continue;
            }

            printf(
                "Black odds: %.2f, pool: %lld\n"
                "White odds: %.2f, pool: %lld\n",
                black_odds,
                black_pool,
                white_odds,
                white_pool
            );

            continue;
        }

        if(cmd == 23)
        {
            int coins;
            if(sscanf(buf, "%*d %d", &coins) != 1)
            {
                printf("Invalid balance message: %s", buf);
                continue;
            }
            if(coins >= 0)
                printf("Current coins: %d\n", coins);
            else
                printf("Current coins unavailable.\n");
            continue;
        }

        /*
         * 下注結算：
         *
         * 22 payout coins
         *
         * payout：這次獲得的籌碼
         * coins：結算後持有的籌碼
         */
        if(cmd == 22)
        {
            int payout;
            int coins;

            if(sscanf(
                    buf,
                    "%d %d %d",
                    &cmd,
                    &payout,
                    &coins) != 3)
            {
                printf(
                    "Invalid settlement message: %s",
                    buf
                );

                continue;
            }

            printf(
                "Bet settlement: payout=%d, "
                "current coins=%d\n",
                payout,
                coins
            );

            continue;
        }

        /*
         * 停止下注：
         *
         * 24
         */
        if(cmd == 24)
        {
            printf("Betting is closed.\n");
            continue;
        }

        /*
         * 遊戲結束：
         *
         * 7 black_count white_count
         */
        if(cmd == 7)
        {
            int black_count;
            int white_count;

            if(sscanf(
                    buf,
                    "%d %d %d",
                    &cmd,
                    &black_count,
                    &white_count) != 3)
            {
                printf(
                    "Invalid game-over message: %s",
                    buf
                );

                return;
            }

            printf(
                "Game over: black=%d, white=%d\n",
                black_count,
                white_count
            );

            if(black_count > white_count)
            {
                printf("Black wins.\n");
            }
            else if(white_count > black_count)
            {
                printf("White wins.\n");
            }
            else
            {
                printf("Draw.\n");
            }

            return;
        }

        /*
         * 無法辨識的數字指令。
         */
        printf(
            "Unknown command %d: %s",
            cmd,
            buf
        );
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
    int watch_game_id = -1;

    int mode = enter_lobby(
        &watch_game_id
    );
    int res;
    if(mode == MODE_ERROR)
    {
        printf("Failed to enter lobby.\n");
        close(confd);
        exit(1);
    }

    if(mode == MODE_PLAYER)
    {
        /*
        * 玩家配對流程：
        * 等待 14 0、14 1 和 START。
        */
        int color = wait_to_start();

        if(color != BLACK &&
        color != WHITE)
        {
            printf("Matching failed.\n");
            close(confd);
            exit(1);
        }

        int result = in_game(color);
        res=result;
        if(result == BLACK)
            printf("Black wins.\n");
        else if(result == WHITE)
            printf("White wins.\n");
        else
            printf("Draw.\n");
    }
    else if(mode == MODE_SPECTATOR)
    {
        printf(
            "Waiting for spectator confirmation "
            "for game %d...\n",
            watch_game_id
        );

        /*
        * 接下來進入觀戰流程。
        */
        spectator_loop(watch_game_id);
    }
    if(res==BLACK){
        printf("black win\n");
    }else if(res==WHITE){
        printf("white win\n");
    }else {
        printf("draw\n");
    }
}
