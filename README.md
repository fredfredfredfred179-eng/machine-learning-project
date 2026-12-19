# Othello TCP 黑白棋系統

本專案以 C、TCP Socket、fork 與 MySQL 實作多人黑白棋，提供終端機 Client 與 GTK 4 圖形介面 Client。GTK 版目前提供完整的登入、對弈、觀戰及下注操作；終端機版提供登入、對弈與觀戰訊息接收。以下依目前原始碼整理功能、流程與通訊協定；實作限制列於最後。

套件安裝、UNP 目錄配置與資料庫準備請參閱 [環境與套件需求](requirements.md)。

程式對照：[訊息與 ACK](#messages) · [mode、狀態與命令編號](#modes) · [function 用途與呼叫關係](#functions)。

## 1. 已實現功能

| 類別 | 目前功能 |
| --- | --- |
| 登入 | 以 MySQL `players` 驗證帳號密碼，成功後傳送進行中的比賽清單 |
| 連線與大廳 | Parent Server 以 `select()` 處理多個待登入／待選模式的連線；登入後、尚未加入配對或觀戰時可刷新房間清單 |
| 配對 | 第一位玩家等待下一位玩家，前者執黑、後者執白；通知比賽編號、棋色與對手 |
| 多場對局 | 每場建立獨立 Child Process，Parent 持續接受其他連線與配對；最多登錄 64 場進行中比賽 |
| 黑白棋規則 | 8 × 8 棋盤、黑棋先手、八方向合法落子與翻棋、回合檢查、無合法位置時自動 Pass 並通知玩家、雙方皆無合法落子時終局 |
| 勝負判定 | 正常終局比較棋數；偵測到玩家斷線或當前玩家送出離開指令時，判對手獲勝；結果訊息、戰績、派彩與對局紀錄使用同一個勝方 |
| 觀戰 | 可在對局途中指定比賽編號加入，接收目前棋盤與後續更新、賠率、彩池及該帳號籌碼；每場最多配置 64 個觀戰者項目 |
| 下注 | GTK 觀戰者選黑方或白方、輸入正整數金額；超過目前籌碼時顯示「籌碼不足」並阻止送出，餘額未知時先阻擋下注；同一觀戰連線限成功下注一次 |
| 籌碼驗證與更新 | Server 以資料庫交易扣款及新增下注紀錄；資料庫餘額不足仍會拒絕。加入觀戰與成功下注後傳送目前餘額，派彩時再次更新 |
| 彩池與派彩 | 下注成功後廣播雙方賠率與彩池；終局停止下注、計算派彩並回報剩餘籌碼 |
| 戰績與紀錄 | 建局時新增 `game_history`，結束時寫入棋數、勝方與結束時間；有勝負時更新玩家勝敗及獎勵籌碼 |
| GTK 圖形介面 | 帳密登入、大廳配對／觀戰、點擊落子、合法位置提示、棋數與回合狀態、籌碼／下注／派彩顯示；棋局結束後重連大廳，登入錯誤後可返回修改帳密再登入 |

## 2. 程式分工與資料流

| 檔案 | 職責 |
| --- | --- |
| `server.c` | 目前 Server 主程式，包含 MySQL、大廳、配對、Parent／Child IPC、棋局、觀戰及下注結算 |
| `client.c` | 終端機 Client，提供登入、配對、對弈，及棋盤／賠率／籌碼／派彩等觀戰訊息接收；尚無觀戰下注輸入流程 |
| `client_copy.c` | GTK Client 入口；可指定 Server IPv4，預設為 `127.0.0.1` |
| `client_copy_ui.c`、`client_copy_ui.h` | GTK 視窗、棋盤繪製、輸入驗證、操作事件及背景網路執行緒管理 |
| `client_copy_message.c`、`client_copy_message.h` | TCP 連線、逐行收發、協定解析、Client 狀態與本地合法落子判斷 |
| `othello.sql` | 建立 `players`、`game_history`、`bet_history` 與測試帳號 |
| `server_backup.c`、`ox_cli.c`、`game.c`、`network.c` | 備份或其他實作片段，目前主要建置流程未使用 |

```mermaid
flowchart TD
    C[CLI 或 GTK Client] -->|TCP：登入、選擇模式| P[Parent Server]
    P -->|帳號驗證、建立對局紀錄| DB[(MySQL)]
    P -->|兩人配對後 fork| G[Game Child]
    P -->|Unix Domain Socket 與 SCM_RIGHTS 傳送觀戰者 fd| G
    C <-->|TCP：落子、棋盤、觀戰、下注、結果| G
    G -->|扣款、派彩、戰績與對局結果| DB
```

Parent 保留大廳與進行中比賽資訊；Game Child 接管雙方玩家的 TCP 連線。觀戰者登入後，Parent 透過 `socketpair(AF_UNIX, SOCK_DGRAM, ...)` 與 `SCM_RIGHTS` 將其 TCP fd 及帳號交給指定 Child。Child 結束時關閉連線，Parent 透過 `waitpid(..., WNOHANG)` 回收並移除該場比賽。

GTK Client 由背景執行緒進行網路通訊，透過 `GAsyncQueue` 交換操作命令與 `ClientCopyView` 快照，再由 GTK 主執行緒更新畫面。落子前先檢查本地合法性，送出後等待 ACK，避免重複送出。

主要函式的分工如下：

| 層次 | 主要函式 | 邏輯 |
| --- | --- | --- |
| Parent Server | `main()`、`pending_read_line()`、`send_game_list()` | 接受 TCP 連線、累積完整文字行、驗證登入、傳送比賽清單、處理模式選擇與配對 |
| 對局程序 | `game_process()`、`process_player_line()` | 以 `select()` 處理玩家、觀戰者與 IPC；驗證落子、更新棋盤、處理 Pass 及終局 |
| 棋規 | `valid_move()`、`flip_disk()`、`can_move()`、`count_piece()` | 檢查八方向夾棋、翻棋、判斷是否可落子及計算棋數 |
| 觀戰與下注 | `add_spectator()`、`handle_bet()`、`settle_bets()` | 加入觀戰、傳送初始資料、驗證下注與扣款、更新彩池、終局派彩 |
| GTK 操作 | `connect_game()`、`refresh_games()`、`click_board()`、`place_bet()`、`return_to_lobby()` | 驗證輸入、排入操作命令、刷新房間清單、管理登入與重新連線 |
| GTK 通訊 | `run_game()`、`client_copy_message_session()` | 背景連線、送出協定指令、解析 ACK／棋盤／籌碼／結果，發布狀態快照 |
| GTK 畫面 | `refresh()`、`draw_board()` | 約每 30 ms 檢查更新佇列，以最新快照更新文字、按鈕及棋盤 |

GTK 的資料流為「操作事件 → 命令佇列 → 網路執行緒 → Server → 狀態快照佇列 → GTK 主執行緒」。`ClientCopyView` 保存棋盤、棋色、回合、狀態、比賽資訊、清單載入狀態、賠率、彩池、餘額及派彩；`ClientCopyCommand` 分別表示配對、觀戰、落子、下注或刷新房間清單。

一般狀態路徑為 `WAITING → LOBBY → WAITING → PLAYING／YOUR_TURN` 或 `SPECTATING`，收到結果後進入 `FINISHED`；登入或通訊失敗進入 `ERROR`。Server 維護正式棋局與資料庫餘額，Client 的落子及籌碼檢查用於立即回饋，最終仍由 Server 驗證。

## 3. 啟動與測試帳號

Server 與 Client 皆使用 `SERV_PORT + 10`；本機 UNP 標頭將 `SERV_PORT` 定義為 `9877`，因此目前連接埠為 **9887**。

執行前需有 UNP 的 `unp.h`、`libunp.a`、MySQL 開發套件及可用的 MySQL 服務；GTK Client 另需 GTK 4 開發套件與圖形顯示環境。Server 的資料庫名稱為 `othello`，連線設定在 `server.c` 的 `db_init()`；需先建立對應 MySQL 使用者與權限，`othello.sql` 未建立資料庫使用者。

`othello.sql` 會先刪除並重建三張資料表，匯入前請確認可清除既有資料。初始化範例：

```sh
mysql -u root -p < othello.sql
```

| 帳號 | 密碼 | 初始籌碼 |
| --- | --- | --- |
| `p1` | `123456` | 1000 |
| `p2` | `123456` | 1000 |
| `p3` | `123456` | 5000 |
| `p4` | `123456` | 5000 |

目前資料表與登入流程使用明文密碼。

目前 `makefile` 已使用 `../Make.defines`、`../lib` 與 `../libunp.a`，依賴安裝完成後可在專案根目錄執行 `make`。若現有 Server 仍連結舊版 MySQL 函式庫，使用 `make -B server` 強制重新建置。也可依實際路徑直接編譯：

```sh
gcc -I../lib -g -O2 -D_REENTRANT -Wall -o server server.c ../libunp.a $(pkg-config --cflags --libs mysqlclient) -lpthread
gcc -I../lib -g -O2 -D_REENTRANT -Wall -o client client.c ../libunp.a -lpthread
gcc -I../lib -g -O2 -D_REENTRANT -Wall -o client_copy client_copy.c client_copy_ui.c client_copy_message.c ../libunp.a $(pkg-config --cflags --libs gtk4) -lpthread
```

先啟動 Server，再於不同終端機開啟 Client：

```sh
./server
./client_copy 127.0.0.1
# 使用終端機介面時：
./client 127.0.0.1
```

## 4. 操作與遊戲流程

### 4.1 登入與配對

1. Client 傳送帳號密碼；Server 驗證成功後回覆 `9 0`，傳送零筆或多筆 `11` 比賽資訊，最後以 `12` 結束清單。
   登入後尚未加入配對或觀戰時，GTK 可按「刷新房間清單」，CLI 可輸入 `10 2`。Server 回傳最新的 `11`／`12` 清單，Client 完整取代舊資料；沒有房間時清空清單。GTK 刷新期間暫停刷新、配對與觀戰操作，收到完整清單後恢復。刷新不會將玩家加入配對，也不需重新登入。
2. GTK 點選「開始配對」送出 `10 0`；CLI 於模式選擇時輸入 `10 0`。
3. 第一位玩家收到 `14 0` 等待通知；第二位加入後完成配對。Server 目前只有一個等待玩家欄位。
4. Server 新增 `game_history`，以資料庫產生的 ID 作為比賽編號，向雙方傳送 `14 1` 配對資訊。
5. Server 建立 Game Child，傳送 `START color game_id` 與初始 `BOARD`；黑棋先行。

### 4.2 落子與終局

1. 當前玩家送出 `2 row col`，列與欄皆為 `0`–`7`；GTK 可點擊棋盤上的合法提示位置。
2. Child 驗證回合與合法性；合法時翻棋、回覆 `9 0`、廣播完整棋盤並切換回合；非法落子回覆 `9 5`，非當前玩家送出指令回覆 `9 6`。
3. Server 發現當前棋色無合法位置時，向兩位玩家傳送 `3 color`，再自動切換回合；連續兩次無法落子時結束。
4. 正常終局比較黑白棋數，例如黑 42、白 22 判黑勝；玩家斷線或當前玩家送出 `6` 時，改判對手勝。有勝負時勝者增加 1 勝及 50 籌碼，敗者增加 1 敗及 10 籌碼；平手不更新這些獎勵與勝敗欄位。
5. Server 以同一勝方更新戰績、結算下注及寫入對局結果，再廣播 `7 black_count white_count winner` 並關閉該場連線。勝方為黑 `-1`、白 `1`、平手 `0`；GTK 使用明確的 `winner`，因此棄權結果可以不同於當下棋數優勢。
6. GTK 顯示結果；棋局結束後點選「返回主畫面（重新登入）」會以原帳密重連並重新取得比賽清單。若是登入或連線錯誤，該按鈕會恢復位址、帳號及密碼欄位供修改，再由使用者按「連線」。

### 4.3 觀戰與下注

1. 先用 `p1`、`p2` 配對開局，再用 `p3`、`p4` 登入，使登入時的比賽清單包含該場比賽。
2. GTK 輸入比賽編號並點選「加入觀戰」；CLI 輸入 `10 1 game_id`。Child 回傳 `13`、目前棋盤、`21` 賠率／彩池及 `23 coins`。籌碼從該觀戰帳號的資料庫餘額讀取，GTK 在下注區顯示「目前籌碼」，CLI 也會列印餘額。
3. GTK 觀戰者選黑方或白方並輸入正整數金額。`place_bet()` 先檢查格式、餘額是否已取得、金額是否超過餘額；超額顯示「籌碼不足」，不排入命令佇列，修改後可再試。合法操作才送出 `20 side amount`。Server 再檢查下注方、正金額、是否重複下注及是否封盤，並以 `coins >= amount` 的條件更新資料庫。扣款與新增 `bet_history` 在同一交易內完成，失敗時回滾；成功後回覆 `9 0`、`23 coins` 更新剩餘籌碼，並廣播最新彩池。終端機版目前只接收觀戰資料，尚未提供送出下注的輸入介面。
4. 賠率為「總彩池 ÷ 該方彩池」；該方彩池為零時顯示 `0.00`。下注持續開放至遊戲結束，沒有另外設定提早封盤回合。
5. 終局先送出 `24` 停止下注；仍連線且已下注的觀戰者收到 `22 payout coins`，接著收到 `7` 比賽結果。

勝方投注者派彩為 `下注金額 × 總彩池 ÷ 勝方彩池`，採整數除法且包含本金；敗方派彩為 0，平手退還原下注金額。例如黑方彩池 100、白方 300，黑勝時黑方下注 100 的派彩為 400。

<a id="messages"></a>

## 5. TCP 通訊協定

所有訊息皆為以 `\n` 結尾的文字行，欄位以空白分隔。表中的 `username`、`game_id` 等是欄位名稱，實際傳送時要換成值，例如 `10 1 8\n`。TCP 一次讀取不一定得到完整一行，也可能得到多行，因此 Server 使用 `pending_read_line()` 累積大廳訊息，GTK 使用 `line()` 逐行讀取。

### 5.1 Client → Server：操作請求

| 訊息 | 用意與欄位 | 何時使用／Server 處理 | 範例 |
| --- | --- | --- | --- |
| `0 username password` | 登入既有帳號；不會建立新帳號 | 新 TCP 連線的 `CLIENT_WAIT_LOGIN`；`main()` 呼叫 `db_login()`。成功回 `9 0` 與清單，失敗回 `9 5` 並關閉連線 | `0 p3 123456` |
| `10 0` | 選擇玩家模式，加入配對 | 大廳 `CLIENT_WAIT_MODE`；`main()` 將第一位玩家存入等待欄位，第二位加入時建立對局與 Child | `10 0` |
| `10 1 game_id` | 選擇觀戰模式；`game_id` 是正在進行的比賽編號 | 大廳；`main()` 以 `find_game()` 找 Child，再由 `send_fd_with_user()` 交付連線；無效比賽回 `9 5`，仍留在大廳 | `10 1 8` |
| `10 2` | 手動刷新可觀戰房間，仍留在大廳 | 尚未加入配對或觀戰時；`main()` 回收已結束 Child，再以 `send_game_list()` 回傳清單，不加入配對 | `10 2` |
| `2 row col` | 在第 `row` 列、第 `col` 欄落子，兩者皆為 `0`–`7` | 對局中；`game_process()` 檢查送出者是否為當前玩家，再交給 `process_player_line()` 驗證與翻棋。成功回 `9 0` 及棋盤 | `2 2 3` |
| `20 side amount` | 觀戰者押注 `side` 棋色、金額 `amount`；黑 `-1`、白 `1`，金額須為正整數 | 觀戰中；`handle_bet()` 驗證後呼叫 `db_take_bet()`。成功回 `9 0`、`23`，並廣播 `21` | `20 -1 250` |
| `6` | 當前玩家主動離開，判對手獲勝 | 對局中由 `process_player_line()` 回傳 `-1` 通知結束；非當前玩家送出仍回 `9 6`。GTK 目前沒有獨立送出此指令的按鈕 | `6` |

### 5.2 Server → Client：通知與資料

| 訊息 | 用意與欄位 | 發送時機／函式 | GTK 處理 |
| --- | --- | --- | --- |
| `9 code` | ACK：最近操作的成功或失敗結果；`code` 定義見下節 | 大廳由 `send_text()` 發送；Child 使用 `send_ack()` | 登入階段直接判斷；之後依 `ack` 及內部 `mode` 判斷是落子、下注還是觀戰失敗 |
| `11 game_id black white` | 一個可觀戰房間；`black`、`white` 是雙方帳號，不是棋數 | 登入或 `10 2`；`send_game_list()` 對每場有效比賽送一行 | `read_game_list()` 組成房間文字清單 |
| `12` | 本次房間清單已傳送完畢；沒有房間時只送這一行 | `send_game_list()` 的結尾 | 結束清單讀取、清除 `games_loading`；新清單取代舊清單 |
| `14 0` | 已加入玩家配對，正在等待對手；第二欄是配對狀態 | 第一位玩家送出 `10 0`；`send_match_waiting()` | 顯示等待對手，不能再刷新或加入觀戰 |
| `14 1 game_id color opponent` | 配對成功；第二欄 `1` 是配對狀態，`color` 才是自己的棋色，`opponent` 是對手帳號 | 兩人配對完成；`send_match_found()` | 保存比賽編號、自己的棋色與對手，繼續等待 `START` |
| `START color game_id` | 正式開始對局；黑方收到 `color=-1`，白方收到 `color=1` | Child 的 `game_process()` 初始化後分別送給雙方 | 進入對弈模式，設定黑先手，重設棋盤更新追蹤旗標 |
| `BOARD game_id`，後接 8 行棋盤 | 目前完整棋盤，每行 8 個 `-1`／`0`／`1`，不是只傳最後一手 | 開局、合法落子後、觀戰者加入時；`send_board_one()`／`broadcast_board()` | `board()` 讀取後續 8 行；對弈時更新回合，觀戰時更新棋盤 |
| `3 color` | 指定棋色無合法落子，必須自動 Pass；不是 Client 要回覆的請求 | `game_process()` 呼叫 `send_not_move()`，只送給兩位對弈玩家 | 必要時切換本地回合，顯示「自動 Pass」 |
| `13 game_id black white` | 已加入指定房間觀戰，雙方帳號隨訊息提供 | Child 的 `add_spectator()`；後續接棋盤、賠率與餘額 | 進入觀戰狀態，`player=0`，顯示下注區 |
| `21 black_odds white_odds black_pool white_pool` | 黑白兩方賠率與彩池；賠率以兩位小數傳送，彩池為整數 | 新觀戰者收到 `send_odds()`；成功下注後 `broadcast_odds()` 廣播給仍連線的觀戰者 | 更新兩方賠率及彩池，例如 `21 4.00 1.33 100 300` |
| `23 coins` | 該觀戰帳號目前可用籌碼，`0` 是真的零餘額，`-1` 表示查詢失敗或無法取得 | `send_coins()`；加入觀戰及成功下注後，僅送給該帳號的這條連線 | 更新「目前籌碼」；尚未取得有效餘額時阻擋下注 |
| `24` | 本場已停止下注 | `game_process()` 終局結算前送給觀戰者 | 設定 `betting_open=0`、停用下注按鈕 |
| `22 payout coins` | `payout` 是本次入帳金額，包含退回的本金；`coins` 是入帳後帳戶餘額 | `settle_bets()` 送給仍連線且已下注的觀戰者 | 保存派彩及餘額，發布派彩狀態，例如 `22 500 1500` |
| `7 black_count white_count winner` | 終局黑白棋數與正式勝方；黑勝 `-1`、白勝 `1`、平手 `0` | `game_process()` 完成結算及結果寫入後，送給玩家及仍連線的觀戰者 | 依 `winner` 顯示結果、進入 `FINISHED`、正常結束通訊；例如 `7 42 22 -1` |

`BOARD` 是多行訊息，看到標頭後必須接著讀完 8 行，才能繼續解析其他指令。`14 1` 只代表配對成功，真正的對局初始化仍以 `START` 為準。收到 `7` 後不應再等待下一行，因為 Server 隨後會關閉該場連線。

### 5.3 ACK 代碼

| ACK | Server 常數 | 意義與 Client 動作 |
| --- | --- | --- |
| `9 0` | `ACK_OK` | 登入、落子或下注成功。落子成功後等待棋盤；下注成功後標記 `has_bet=1`，等待餘額及賠率更新 |
| `9 5` | `ACK_BAD_REQUEST` | 帳密錯誤、無效比賽／指令、非法落子、下注格式錯誤或重複下注。登入失敗需重建連線；觀戰失敗仍可留在大廳；落子失敗恢復可落子狀態 |
| `9 6` | `ACK_NOT_YOUR_TURN` | 非當前回合玩家送出指令，該操作不執行 |
| `9 7` | `ACK_NO_COINS` | 下注餘額不足或資料庫扣款交易失敗；不標記下注成功 |
| `9 8` | `ACK_BET_CLOSED` | 已停止下注，該操作不執行 |

ACK 本身沒有附帶「原本是哪一個操作」的編號。GTK 在 `client_copy_message_session()` 內以 `ack=2` 追蹤落子、`ack=20` 追蹤下注；因此要結合通訊階段解讀 `9 code`，不能只看 `code`。

### 5.4 共用欄位與編碼

| 欄位 | 意義 |
| --- | --- |
| `game_id` | `game_history` 自動產生的正整數比賽編號，也是房間編號；不是 Child PID 或 Socket fd |
| `row`、`col` | 棋盤列、欄，皆從 `0` 開始，範圍為 `0`–`7` |
| `color`、`side` | 棋色：黑 `-1`、白 `1`；棋盤格子 `0` 表示空格 |
| `winner` | 正式結果：黑勝 `-1`、白勝 `1`、平手 `0`；退出判負時可能不同於棋數優勢 |
| `coins`、`amount`、`payout` | 帳戶餘額、下注扣款金額、結算入帳金額，三者用途不同；`coins=-1` 是無法取得餘額，不代表黑棋 |
| `black`、`white` | 在 `11`、`13` 中是帳號名稱；終局棋數則使用 `black_count`、`white_count` 欄位 |

### 5.5 訊息往返範例

下例是觀戰者從登入、刷新、加入房間到下注結算的流程；括號內容只作說明，不是實際封包。

```text
Client → Parent : 0 p3 123456
Parent → Client : 9 0
Parent → Client : 11 8 p1 p2
Parent → Client : 12
Client → Parent : 10 2
Parent → Client : 11 8 p1 p2
Parent → Client : 12
Client → Parent : 10 1 8
(Parent 透過 IPC 將這條連線交給 Game Child)
Child  → Client : 13 8 p1 p2
Child  → Client : BOARD 8
(接續 8 行棋盤)
Child  → Client : 21 0.00 0.00 0 0
Child  → Client : 23 5000
Client → Child  : 20 -1 250
Child  → Client : 9 0
Child  → Client : 23 4750
Child  → Client : 21 1.00 0.00 250 0
(其他觀戰者的下注可能繼續改變彩池)
Child  → Client : 24
Child  → Client : 22 500 5250
Child  → Client : 7 42 22 -1
```

其中 `22 500 5250` 示範黑方下注 250、黑白雙方最終各有 250 彩池，黑勝派彩 500。若中途沒有其他下注，黑方彩池仍為 250、總彩池 250，則派彩只會是 250。

Parent／Child 的 IPC 不是上述 TCP 文字協定：`send_fd_with_user()` 使用 Unix Domain Socket 的 `SCM_RIGHTS` 傳遞連線 fd，並在 `IpcSpectatorInfo` 附上觀戰者帳號；Child 使用 `recv_fd_with_user()` 接收，再呼叫 `add_spectator()`。

取消配對 `15`、獨立棄權指令 `16` 尚未實作。現有 `6` 僅由當前回合玩家送出時視為離開並判負。

<a id="modes"></a>

## 6. mode、狀態與內部命令

同一個數字在不同欄位有不同用途。`10 mode` 是傳給 Server 的操作選擇；GTK 通訊函式內的 `mode` 是本地流程階段；`ClientCopyState` 是顯示狀態；`ClientCopyCommand.type` 是執行緒間的命令。這些值不共用同一張對照表。

### 6.1 TCP 的 `10 mode` 與 CLI 回傳值

| `mode` | 對應請求 | 意義與後續 |
| --- | --- | --- |
| `0` | `10 0` | 加入玩家配對；不再留在可刷新清單的大廳 |
| `1` | `10 1 game_id` | 請求加入指定房間觀戰；失敗仍可留在大廳重選 |
| `2` | `10 2` | 刷新房間清單；收到 `11`／`12` 後仍可繼續配對、觀戰或再次刷新 |

`client.c` 的 `enter_lobby()` 另以回傳值通知 `main()` 要走哪一條流程：`MODE_PLAYER=0` 代表配對、`MODE_SPECTATOR=1` 代表觀戰、`MODE_ERROR=-1` 代表錯誤。刷新不會回傳一個新模式，而是繼續留在 `enter_lobby()` 的輸入迴圈。

### 6.2 GTK 通訊函式內部的 `mode`

以下變數只存在於 `client_copy_message_session()`，不會直接以這組數值傳給 Server。

| 內部 `mode` | 用意 | 如何進入／允許操作 |
| --- | --- | --- |
| `0` | 登入後的大廳流程 | 登入清單讀取完成，或觀戰請求被拒絕；可處理 type `1` 配對、type `2` 觀戰、type `5` 刷新 |
| `1` | 已送出配對、等待開局 | 送出 `10 0` 後設定；等待配對通知及 `START`，不能刷新 |
| `2` | 已送出觀戰請求、等待確認 | 送出 `10 1 game_id` 後設定；收到 `13` 轉為 `4`，收到拒絕 ACK 則回到 `0` |
| `3` | 對弈流程 | 收到 `START`；只有輪到自己、沒有等待 ACK 且位置合法時，才處理 type `3` 落子 |
| `4` | 觀戰流程 | 收到 `13`；未下注、尚未封盤且沒有等待 ACK 時，才處理 type `4` 下注 |

例如 TCP 的 `mode=2` 是「刷新」，但 GTK 內部的 `mode=2` 是「等待觀戰確認」；GTK 真正發送刷新時，內部仍維持 `mode=0`。

### 6.3 Server 大廳的 `ClientState`

`PendingClient.state` 決定 Parent 如何解析這條連線；玩家或觀戰者交由對局處理後，不再由此大廳項目管理。

| 狀態 | 值 | 用意 |
| --- | --- | --- |
| `CLIENT_UNUSED` | `0` | 待處理連線陣列中的空項目，或已交付給其他流程的項目 |
| `CLIENT_WAIT_LOGIN` | `1` | 新連線，等待 `0 username password` |
| `CLIENT_WAIT_MODE` | `2` | 已登入，接受 `10 0`、`10 1 game_id` 或 `10 2` |

### 6.4 GTK 畫面的 `ClientCopyState`

| 狀態 | enum 值 | 顯示與操作 |
| --- | --- | --- |
| `CLIENT_COPY_WAITING` | `0` | 登入中、配對等待中或觀戰請求等待中，依 `status` 區分原因 |
| `CLIENT_COPY_PLAYING` | `1` | 對弈中但尚不能落子，例如等待對手或自己的落子 ACK |
| `CLIENT_COPY_YOUR_TURN` | `2` | 輪到自己，可顯示合法落子提示並接受點擊 |
| `CLIENT_COPY_FINISHED` | `3` | 已收到正式終局訊息；顯示結果與返回按鈕 |
| `CLIENT_COPY_ERROR` | `4` | 登入或通訊失敗；返回按鈕可恢復登入欄位 |
| `CLIENT_COPY_LOBBY` | `5` | 顯示房間清單、配對、觀戰及刷新操作；`games_loading=1` 時暫停大廳操作 |
| `CLIENT_COPY_SPECTATING` | `6` | 顯示觀戰棋盤、籌碼、賠率與下注區 |

enum 值只用於本地狀態，不是 TCP 訊息編號。`refresh()` 依此狀態控制畫面；`client_copy_message_session()` 同時結合內部 `mode`、ACK 及旗標決定是否能送出命令。

### 6.5 `ClientCopyCommand.type`：GTK 主執行緒交給網路執行緒的操作

| type | `a`、`b` 的意義 | 來源 function | 轉成的 TCP 訊息 |
| --- | --- | --- | --- |
| `0` | 無參數，關閉時排入的本地佔位命令 | `close_window()` | 不轉成 TCP 訊息；關閉另由 `shutdown()` 中斷連線 |
| `1` | 無參數 | `start_match()` | `10 0` |
| `2` | `a=game_id` | `start_watch()` | `10 1 game_id` |
| `3` | `a=row`、`b=col` | `click_board()` | `2 row col` |
| `4` | `a=side`、`b=amount` | `place_bet()` | `20 side amount` |
| `5` | 無參數 | `refresh_games()` | `10 2` |

`type=3` 不等於線上的訊息 `3 color`：前者代表本地下棋操作，後者是 Server 的 Pass 通知。

### 6.6 流程旗標

| 變數 | 用意 |
| --- | --- |
| `ack=0 / 2 / 20` | GTK 通訊目前沒有等待 ACK／正在等待落子 ACK／正在等待下注 ACK；收到對應 `9 code` 後清回 `0` |
| `seen` | 是否已處理過本局的初始棋盤，用來區分初始 `BOARD` 與後續回合更新 |
| `own_board` | 自己的落子已由成功 ACK 切換過回合，下一次 `BOARD` 不應再切換一次 |
| `games_loading` | 登入清單或刷新清單尚未讀完；防止重複刷新及同時配對／觀戰 |
| `betting_open` | 是否仍允許下注；收到 `24` 後為 `0` |
| `has_bet` | 這條觀戰連線是否已成功下注；只有收到成功下注 ACK 後才設定 |
| `player`、`turn` | 自己的棋色、當前回合棋色；觀戰時 `player=0` |
| `coins=-1` | 餘額尚未取得或查詢失敗；不能當成零餘額，也不能送出下注 |
| `can_move` | GTK 是否允許點擊落子；點下合法位置時立即清除，避免連點重複排入命令 |
| `closing` | GTK 視窗正在關閉；網路命令取出時不再交付新操作 |
| Server `waiting` | 是否已有第一位玩家等待第二位；目前只有一個等待玩家欄位 |
| Server `discon` | 本場退出／斷線的玩家指標；為 `NULL` 時按棋數判勝負，非 `NULL` 時判另一方勝 |
| Server `pass_count` | 連續無法落子的次數；成功落子後歸零，達兩次時終局 |

<a id="functions"></a>

## 7. function 用途與呼叫關係

以下列出預設建置使用的 `server.c`、`client.c`、`client_copy.c`、`client_copy_message.c` 及 `client_copy_ui.c` 中定義的函式；備份／未編入的片段及外部函式庫另行註明。相同函式名稱若位於不同程式，仍有不同的資料來源與用途。

### 7.1 `server.c`：資料庫

| function | 用途與呼叫者 | 回傳值／主要效果 |
| --- | --- | --- |
| `db_init()` | Server 啟動、Child 初始化或資料庫連線失效時，建立 MySQL 連線 | 先關閉舊連線；成功 `0`、失敗 `-1` |
| `db_close()` | 關閉資料庫連線；由初始化及結束流程使用 | 釋放 `conn` 並設為 `NULL` |
| `safe_name(s)` | 驗證可用於帳號／建局 SQL 的名稱 | 只接受 1–63 bytes 的英文字母、數字或底線；合法 `1`、否則 `0` |
| `db_login(username, password)` | `main()` 驗證既有帳密 | 跳脫登入欄位後查詢 `players`；符合 `1`、不符或查詢失敗 `0` |
| `db_get_coins(username)` | `send_coins()`、`settle_bets()` 取得帳戶實際餘額 | 回傳籌碼數；查詢／連線失敗或無資料時 `-1` |
| `db_create_game(black, white)` | `main()` 配對完成後先新增對局，供後續下注外鍵使用 | 回傳新 `game_id`，失敗 `-1` |
| `db_finish_game(game_id, black, white, winner_side)` | `game_process()` 寫入終局棋數、正式勝方與結束時間 | 勝方使用傳入的 `winner_side`，不另以棋數重新判斷；成功 `0`、失敗 `-1` |
| `db_take_bet(game_id, bettor, target, amount)` | `handle_bet()` 執行下注扣款及新增下注紀錄 | 同一交易內條件扣款、INSERT、COMMIT；失敗 ROLLBACK，成功 `0`、失敗 `-1` |
| `db_pay_bet(game_id, bettor, payout)` | `settle_bets()` 將正派彩入帳並更新下注紀錄 | 以交易更新 `players.coins` 與 `bet_history.payout`；成功 `0`、失敗 `-1` |
| `db_result(winner, loser)` | `game_process()` 更新參賽玩家勝敗與獎勵 | 勝者勝場 `+1`、籌碼 `+50`；敗者敗場 `+1`、籌碼 `+10`；目前沒有回傳更新結果 |

### 7.2 `server.c`：連線、大廳與 IPC

| function | 用途與呼叫者 | 回傳值／主要效果 |
| --- | --- | --- |
| `main()` | Parent 入口，初始化 DB、監聽 TCP、執行 `select()` 大廳迴圈 | 驗證登入、刷新清單、配對、建立 Child、轉交觀戰連線及回收程序 |
| `set_nonblocking(fd, enabled)` | Parent 調整 Socket 的讀寫模式 | 大廳使用非阻塞；交給對局前恢復阻塞；回傳 `fcntl()` 結果，失敗 `-1` |
| `pending_add(clients, fd)` | 新連線到達時配置待處理項目 | 設為 `CLIENT_WAIT_LOGIN`，成功回傳陣列索引，已滿則 `-1` |
| `pending_close(c)` | 登入失敗、斷線或大廳通訊失敗時清除項目 | 關閉 fd、清空緩衝、設為 `CLIENT_UNUSED` |
| `pending_read_line(c, line, line_size)` | 從非阻塞連線緩衝取得一行，保留尚未處理的剩餘資料 | 完整一行 `1`、資料尚不足 `0`、斷線／過長／其他錯誤 `-1` |
| `send_text(fd, text)` | Parent 傳送 ACK、清單與配對通知的共用工具 | 處理部分寫入及 `EINTR`，使用 `MSG_NOSIGNAL`；成功 `0`、失敗 `-1` |
| `send_match_waiting(fd)` | 第一位玩家加入配對時通知等待 | 送出 `14 0`，回傳 `send_text()` 結果 |
| `send_match_found(fd, game_id, color, opponent)` | 配對完成時分別通知雙方 | 送出 `14 1 game_id color opponent`，成功 `0`、失敗 `-1` |
| `send_game_list(fd, games)` | 登入成功或 `10 2` 刷新時傳送房間快照 | 每場有效比賽送 `11`，最後送 `12`；成功 `0`、失敗 `-1` |
| `find_game(games, game_id)` | `main()` 處理觀戰請求時找對應 Child | 找到回傳 `ActiveGame *`，不存在或已失效回傳 `NULL` |
| `reap_games(games)` | Parent 迴圈及刷新清單前清理已結束 Child | 使用非阻塞 `waitpid()`、關閉 IPC fd、將對局登錄標為無效 |
| `send_fd_with_user(sock, fd, username)` | Parent 將已登入的觀戰連線交給指定 Child | 以 `SCM_RIGHTS` 傳 fd，附帶帳號；回傳 `sendmsg()` 結果，失敗 `-1` |
| `recv_fd_with_user(sock, player)` | `game_process()` 接收 Parent 轉交的新觀戰者 | 填入 `Player.fd` 及帳號；成功 `0`、失敗 `-1` |
| `compare(p1, p2)` | 比較兩個 `Player` 的 fd 與帳號是否相同 | 相同 `1`、不同 `0`；目前主流程沒有呼叫 |

### 7.3 `server.c`：棋局、觀戰與下注

| function | 用途與呼叫者 | 回傳值／主要效果 |
| --- | --- | --- |
| `game_process(ipc_fd, game_id, p1, p2)` | 每場 Game Child 的主迴圈 | 初始化、送 `START`／棋盤，監聽玩家／觀戰者／IPC，處理 Pass、勝負、結算；關閉連線後 `_exit(0)` |
| `init_game(g, id, black, white)` | 開局初始化 `Game` | 設定四顆起始棋、黑先手、雙方玩家、零彩池及開放下注 |
| `valid_move(g, turn, r, c)` | Server 判斷落子是否可夾住對方棋子 | 檢查界線、空格及八方向；合法 `1`、否則 `0` |
| `can_move(g, turn)` | `game_process()` 判斷該方是否需要 Pass | 掃描棋盤，至少一個合法位置回 `1`，否則 `0` |
| `flip_disk(g, turn, r, c)` | 合法落子後修改正式棋盤 | 放入自己的棋子，翻轉八方向被夾住的對方棋子 |
| `count_piece(g, black, white)` | 終局前計算黑白棋數 | 透過輸出參數填入兩方數量 |
| `process_player_line(g, current, line)` | `game_process()` 處理當前玩家的一行指令 | `6` 回傳 `-1`；落子成功送 ACK、廣播棋盤、切換回合；非法指令／落子送錯誤 ACK；繼續遊戲回 `0` |
| `send_ack(fd, code)` | Child 回覆落子及下注結果 | 組成 `9 code`，呼叫 UNP 的 `Writen()` |
| `send_board_one(g, fd)` | 開局、觀戰加入、棋盤更新時傳給一條連線 | 送出 `BOARD game_id` 及 8 行棋盤 |
| `broadcast_board(g)` | 初始棋盤及合法落子後廣播 | 傳給兩位玩家及仍連線的觀戰者 |
| `send_not_move(fd, turn)` | 無法落子時通知指定玩家連線 | 送出 `3 color`；`game_process()` 會分別對兩位玩家呼叫 |
| `add_spectator(g, p)` | IPC 收到觀戰者後加入本場 | 配置觀戰項目，依序送 `13`、棋盤、`21`、`23`；成功 `0`、已達上限 `-1` |
| `close_spectator(g, index)` | 觀戰者斷線時關閉連線 | 將該項目的 fd 設為 `-1`；目前不重用其名額 |
| `odds(g, target)` | 計算某一方目前賠率，供 `send_odds()` 使用 | 回傳總彩池除以該方彩池；該方彩池為零時回 `0.0` |
| `send_odds(g, fd)` | 向單一觀戰者傳送賠率與彩池 | 組成 `21 black_odds white_odds black_pool white_pool` |
| `send_coins(player)` | 加入觀戰及下注成功後傳送帳戶餘額 | 呼叫 `db_get_coins()`，送出 `23 coins`；資料庫查詢失敗時送 `23 -1` |
| `broadcast_odds(g)` | 成功下注後更新所有觀戰者的賠率 | 對仍連線的觀戰者呼叫 `send_odds()` |
| `handle_bet(g, index, line)` | 處理觀戰者 `20 side amount` | 驗證格式、重複下注及封盤，交易扣款；成功標記下注、增加彩池、送 ACK／餘額、廣播賠率 |
| `settle_bets(g, winner)` | 終局依正式勝方處理觀戰者派彩 | 勝方按彩池比例派彩、敗方零派彩、平手退款；送 `22 payout coins`，已斷線觀戰者略過 |

### 7.4 `client_copy_message.c`：GTK 通訊與協定解析

| function | 用途與呼叫者 | 回傳值／主要效果 |
| --- | --- | --- |
| `client_copy_message_connect(ip)` | `run_game()` 建立 TCP 連線 | 驗證 IPv4，使用非阻塞 connect 及最長 5 秒 `poll()` 等待，再恢復原旗標；成功回 fd、失敗 `-1` |
| `client_copy_message_session(fd, name, password, cb, next, ctx)` | GTK 網路工作執行緒的主要通訊流程 | 登入、讀清單、取操作命令、解析 Server 訊息並發布快照；正常收到終局回 `0`，登入／通訊失敗回 `-1` |
| `client_copy_valid_move(b, side, r, c)` | GTK 點擊驗證、合法位置提示及送出落子前檢查 | 使用 Client 棋盤檢查八方向；合法 `1`、否則 `0`，最終仍由 Server 驗證 |
| `sendmsg_line(fd, s)` | 將已組好的文字指令完整送出 | 使用 `writen()`；成功 `0`、失敗 `-1`；呼叫者負責提供結尾換行 |
| `line(fd, s, cap)` | 逐 byte 讀完一行，不預先讀入下一行資料 | 避免與 `poll()` 的可讀判斷失同步；成功 `0`，EOF／過長／讀取失敗 `-1` |
| `board(fd, v)` | 收到 `BOARD` 標頭後讀取棋盤內容 | 讀 8 行、解析 64 格並檢查棋值；成功 `0`、失敗 `-1` |
| `read_game_list(fd, view)` | 登入及刷新時共用的房間清單解析器 | 清除舊 `games`，收集 `11` 直到 `12`；受字串容量限制，成功 `0`、失敗 `-1` |
| `publish(v, cb, ctx, msg)` | 每次狀態變更後通知 UI 層 | 寫入 `v.status`，呼叫 `ClientCopyUpdate` callback 傳遞快照 |

### 7.5 `client_copy_ui.c`、`client_copy.c`：GTK 畫面與操作

| function | 用途與呼叫時機 | 主要效果 |
| --- | --- | --- |
| `client_copy.c: main()` | GTK 執行檔入口 | 解析可選的 Server IPv4、忽略 `SIGPIPE`，呼叫 `client_copy_ui_run()` |
| `client_copy_ui_run(address)` | 啟動 GTK 應用程式並管理整體生命週期 | 建立初始畫面資料、佇列、鎖與應用程式；主迴圈結束後等待工作執行緒並釋放資源 |
| `activate(application, data)` | GTK 應用程式啟用時 | 建立登入欄位、大廳、棋盤及下注區，綁定事件，設定每 30 ms 的 `refresh()` |
| `make_label(text, css_class)` | `activate()` 建立文字標籤的共用工具 | 回傳靠左顯示、可加 CSS class 的 `GtkLabel` |
| `connect_game(widget, data)` | 按「連線」或在帳號欄按 Enter | 驗證 IPv4、帳密長度及空白，保存輸入、鎖定登入欄位，建立 `run_game()` 執行緒 |
| `run_game(data)` | 背景網路工作執行緒 | connect 後呼叫 session；結束時關閉 fd。連線失敗則送出錯誤快照 |
| `receive_view(view, data)` | 通訊層的 `ClientCopyUpdate` callback | 複製狀態到 `updates` 佇列，讓網路執行緒不直接操作 GTK 控制項 |
| `refresh(data)` | 主執行緒的 30 ms 計時 callback | 取出更新、採用最新快照，調整文字、籌碼、按鈕、區塊顯示及棋盤；持續回傳 `G_SOURCE_CONTINUE` |
| `queue_command(ui, type, a, b)` | 各操作 callback 排入命令的共用工具 | 配置 `ClientCopyCommand` 並推入 `moves` 佇列 |
| `next_command(cmd, data)` | 通訊層的 `ClientCopyNextCommand` callback | 非阻塞取出命令並釋放佇列項目；有可交付命令回 `1`，無命令或關閉中回 `0` |
| `start_match(button, data)` | 按「開始配對」 | 大廳且清單未載入中時排入 type `1`，暫停配對／觀戰／刷新按鈕 |
| `start_watch(button, data)` | 按「加入觀戰」 | 驗證正整數房間編號，排入 type `2`，暫停大廳按鈕 |
| `refresh_games(button, data)` | 按「刷新房間清單」 | 限大廳使用，設定載入旗標、停用大廳操作並排入 type `5` |
| `place_bet(button, data)` | 按「下注」 | 驗證金額、已知餘額及是否足額；不足顯示「籌碼不足」且不入列，合法才排入 type `4` 並暫停下注按鈕 |
| `click_board(gesture, presses, x, y, data)` | 棋盤點擊事件 | 將畫面座標轉成列欄，檢查輪次與合法性，立即停用本地落子再排入 type `3` |
| `board_geometry(width, height, left, top)` | 繪製與點擊判定共用的幾何計算 | 計算置中棋盤的左上角及每一格尺寸，回傳格子邊長 |
| `draw_board(area, cr, width, height, data)` | GTK DrawingArea 重繪時 | 畫棋盤、座標、黑白棋與自己回合的合法落子提示 |
| `set_color(cr, r, g, b)` | `draw_board()` 的顏色設定工具 | 設定 Cairo RGB 繪圖顏色 |
| `return_to_lobby(button, data)` | 終局／錯誤後按返回按鈕 | 等待舊 worker 結束、清佇列及棋盤；終局以原帳密重連，錯誤則清除保存帳密並恢復輸入欄位 |
| `close_window(window, data)` | 視窗關閉事件 | 設定 `closing`、對連線執行 `shutdown()` 中斷讀取、排入 type `0`，回 `FALSE` 讓視窗繼續關閉 |

`ClientCopyUpdate` 與 `ClientCopyNextCommand` 是 callback 型別，實際函式為 `receive_view()` 與 `next_command()`。標頭中的舊 `ClientCopyGetMove` 型別目前沒有用在 session 流程；UI 中的舊 `Move` 結構也未使用。

### 7.6 `client.c`：終端機版

| function | 用途與呼叫者 | 回傳值／主要效果 |
| --- | --- | --- |
| `main(argc, argv)` | CLI 入口，要求提供 Server IPv4 | 初始化 semaphore、連線、登入、選模式，進入對弈或觀戰流程 |
| `con(addr)` | `main()` 建立 TCP 連線 | 使用 UNP Socket 包裝器連接 Server，保存全域 `confd` |
| `login(name)` | 讀入終端機帳密並送出登入請求 | 讀取 ACK；回傳與 `9 0` 的字串比較結果，因此 `0` 才是登入成功，與 `db_login()` 的成功值相反 |
| `read_lobby_games()` | 初次進大廳及刷新時讀取、列印房間清單 | 消耗 `11` 到 `12`，空清單列印無房間；成功 `0`、失敗 `-1` |
| `enter_lobby(watch_game_id)` | 選擇配對、觀戰或刷新 | 處理 `10 0`／`10 1 game_id`／`10 2`；配對回 `MODE_PLAYER`、觀戰回 `MODE_SPECTATOR` 並填入房間編號，錯誤回 `MODE_ERROR` |
| `wait_to_start()` | 玩家模式送出配對後等待開局 | 接收配對通知，收到 `START` 後回傳自己的黑 `-1`／白 `1`；失敗回 `EMPTY=0` |
| `board_init()` | `in_game()` 初始化本地起始四顆棋 | 透過 semaphore 保護棋盤寫入；其他格依全域陣列初值為空 |
| `valid_move(turn, r, c)` | `input()` 檢查終端機落子 | 使用全域 Client 棋盤檢查八方向，合法 `1`、否則 `0` |
| `flip_disk(turn, r, c)` | 終端機落子收到成功 ACK 後更新本地棋盤 | 放棋並翻轉被夾住的棋子；後續仍會接收 Server 完整棋盤 |
| `input()` | 讀入一組列欄、檢查合法性並送出 `2 row col` | 等待 ACK；成功本地翻棋，失敗要求重新輸入 |
| `in_turn()` | `in_game()` 發現輪到自己時 | 呼叫 `input()` |
| `not_turn()` | `in_game()` 發現不是自己回合時 | 目前是空函式，繼續等待 Server 訊息 |
| `read_board()` | 收到 `BOARD` 標頭後 | 透過 semaphore 更新 8 行棋盤，並反轉本地 `curtutn` 回合變數 |
| `print_board()` | 棋盤更新後輸出 | 列印座標、黑白棋符號與棋數 |
| `in_game(bow)` | 玩家對弈主迴圈；`bow` 是自己的棋色 | 處理棋盤與 Pass，再決定是否要求輸入；終局依棋數回傳黑／白／平手，目前未使用 Server 的正式 `winner` |
| `spectator_loop(expected_game_id)` | 觀戰模式接收主迴圈 | 驗證觀戰房間、列印棋盤、ACK、賠率、餘額、封盤、派彩及結果；目前不讀取終端機下注輸入 |

`client.c` 中的 `quit()` 目前只有宣告，沒有實作或呼叫；不要將它視為已完成的離開操作。

### 7.7 主要呼叫路徑

```text
GTK 啟動：
client_copy.c: main → client_copy_ui_run → activate → GTK 主迴圈

GTK 登入與收發：
connect_game → run_game → client_copy_message_connect
                       → client_copy_message_session → publish → receive_view
                                                               → updates 佇列 → refresh

GTK 送出操作：
start_match / start_watch / refresh_games / click_board / place_bet
  → queue_command → moves 佇列 → next_command
  → client_copy_message_session → sendmsg_line → Server

Server 配對：
main → db_login → send_game_list → 收到 10 0
     → 等待第二位玩家 → db_create_game → send_match_found → fork → game_process

Server 落子與結算：
game_process → process_player_line → valid_move → flip_disk → broadcast_board
             → can_move / send_not_move
             → count_piece → db_result → settle_bets → db_finish_game → 7 結果

Server 觀戰與下注：
main → find_game → send_fd_with_user
  → game_process → recv_fd_with_user → add_spectator
  → handle_bet → db_take_bet → send_ack / send_coins / broadcast_odds

CLI：
main → con → login → enter_lobby → wait_to_start → in_game
                               → spectator_loop（選觀戰時）
```

`Socket()`、`Bind()`、`Readline()`、`Writen()` 等大寫名稱來自專案上一層的 UNP 函式庫，並非本目錄另外定義的函式。`Writen()` 寫入失敗會走 `err_sys()` 結束程序；小寫 `writen()` 則回傳錯誤供呼叫者判斷。GTK／GLib、Cairo、MySQL 的函式則分別提供介面與佇列、繪圖、資料庫存取。

## 8. 資料庫分工

| 資料表 | 保存內容 | 更新時機 |
| --- | --- | --- |
| `players` | 帳號、密碼、籌碼、勝場與敗場 | 登入查詢；下注扣款；派彩入帳；勝敗獎勵 |
| `game_history` | 比賽編號、黑白玩家、終局棋數、勝方與開始／結束時間 | 配對開局時新增；終局時更新 |
| `bet_history` | 比賽、下注帳號、下注方、金額、派彩及狀態欄位 | 成功下注時新增；正派彩入帳時更新 `payout` |

下注扣款與下注紀錄使用同一筆交易；派彩入帳與下注紀錄的派彩更新另用一筆交易。整場戰績、所有觀戰者派彩與對局結束紀錄並不是單一整體交易。


## 9. 未完成項目與目前限制

- AI 模組整合、逐步棋譜儲存與覆盤尚未實作，目前只儲存對局參賽者與最終結果。
- 比賽清單會在登入及手動刷新時傳送，尚無 Server 自動推播更新；加入配對或觀戰後不能刷新。GTK 棋局結束後返回大廳仍使用重新連線登入。
- 終端機版尚無觀戰下注輸入流程；終局仍依棋數判勝方，未使用新增的 `winner` 欄位，棄權結果可能與 Server 不一致；觀戰結束後還有未初始化結果變數的問題。
- 取消配對、斷線恢復及重新加入既有對局尚未實作。對已斷線玩家寫入資料時，`Writen()` 的錯誤處理可能提早結束 Game Child，斷線收尾仍需完善。
- 已離線的觀戰者會被結算迴圈略過，尚未提供離線派彩補償。下注一次的限制依觀戰連線保存，未以帳號在資料庫層限制同場重複下注。
- `bet_history.status` 與 `settled_at` 雖已建欄位，目前結算程式只更新 `payout`，尚未同步狀態與時間。
- 每場觀戰者的 64 個項目目前不會重用已離線項目；同一場累計加入達上限後不能繼續加入。
- `tests/client_copy_test.c` 與 `tests/client_copy_ui_test.c` 是尚未對齊目前 API／介面的舊測試；不屬於 `make test-regressions`，不能以其既有執行檔代表目前版本驗證結果。
- 密碼目前以明文儲存與傳送；Server 的登入除錯輸出也包含完整登入訊息。部分資料庫操作的失敗處理仍待補齊。
