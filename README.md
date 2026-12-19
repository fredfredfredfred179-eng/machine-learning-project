# Othello TCP 黑白棋系統

本專案以 C、TCP Socket、fork 與 MySQL 實作多人黑白棋，提供終端機 Client 與 GTK 4 圖形介面 Client。GTK 版目前提供完整的登入、對弈、觀戰及下注操作；終端機版提供登入、對弈與觀戰訊息接收。以下依目前原始碼整理功能、流程與通訊協定；實作限制列於最後。

套件安裝、UNP 目錄配置與資料庫準備請參閱 [環境與套件需求](requirements.md)。

## 1. 已實現功能

| 類別 | 目前功能 |
| --- | --- |
| 登入 | 以 MySQL `players` 驗證帳號密碼，成功後傳送進行中的比賽清單 |
| 連線與大廳 | Parent Server 以 `select()` 處理多個待登入／待選模式的連線 |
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
| GTK 操作 | `connect_game()`、`click_board()`、`place_bet()`、`return_to_lobby()` | 驗證輸入、排入操作命令、管理登入與重新連線 |
| GTK 通訊 | `run_game()`、`client_copy_message_session()` | 背景連線、送出協定指令、解析 ACK／棋盤／籌碼／結果，發布狀態快照 |
| GTK 畫面 | `refresh()`、`draw_board()` | 約每 30 ms 檢查更新佇列，以最新快照更新文字、按鈕及棋盤 |

GTK 的資料流為「操作事件 → 命令佇列 → 網路執行緒 → Server → 狀態快照佇列 → GTK 主執行緒」。`ClientCopyView` 保存棋盤、棋色、回合、狀態、比賽資訊、賠率、彩池、餘額及派彩；`ClientCopyCommand` 分別表示配對、觀戰、落子或下注。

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

## 5. TCP 通訊協定

所有訊息皆為以 `\n` 結尾的文字行。棋色／下注方：黑棋 `-1`、白棋 `1`；棋盤空格為 `0`。

| 方向 | 訊息 | 用途 |
| --- | --- | --- |
| Client → Server | `0 username password` | 登入 |
| Client → Server | `10 0` | 加入配對 |
| Client → Server | `10 1 game_id` | 加入指定比賽觀戰 |
| Client → Server | `2 row col` | 落子 |
| Client → Server | `20 side amount` | 觀戰下注 |
| Client → Server | `6` | 當前回合玩家離開；非當前玩家送出仍回覆 `9 6` |
| Server → Client | `9 code` | 操作結果，代碼見下表 |
| Server → Client | `11 game_id black white` | 一筆進行中的比賽資訊 |
| Server → Client | `12` | 比賽清單結束 |
| Server → Client | `14 0` | 等待配對 |
| Server → Client | `14 1 game_id color opponent` | 配對成功 |
| Server → Client | `START color game_id` | 遊戲開始 |
| Server → Client | `BOARD game_id`，後接 8 行、每行 8 個整數 | 完整棋盤 |
| Server → Client | `3 color` | 該棋色無合法落子，自動 Pass；發送給兩位對弈玩家 |
| Server → Client | `13 game_id black white` | 確認加入觀戰 |
| Server → Client | `21 black_odds white_odds black_pool white_pool` | 賠率及彩池 |
| Server → Client | `23 coins` | 觀戰帳號目前籌碼；加入觀戰及下注成功後傳送，`-1` 表示無法取得 |
| Server → Client | `24` | 停止下注 |
| Server → Client | `22 payout coins` | 派彩與結算後籌碼 |
| Server → Client | `7 black_count white_count winner` | 終局棋數與正式勝方；`winner` 為 `-1`、`1` 或 `0` |

| ACK | 意義 |
| --- | --- |
| `9 0` | 登入、落子或下注成功，依目前操作判斷 |
| `9 5` | 登入失敗、無效指令／比賽、非法落子、重複下注等錯誤 |
| `9 6` | 非當前回合玩家送出指令 |
| `9 7` | 籌碼不足或下注資料庫交易失敗 |
| `9 8` | 已停止下注 |

取消配對 `15`、獨立棄權指令 `16` 尚未實作。現有 `6` 僅由當前回合玩家送出時視為離開並判負。

## 6. 資料庫分工

| 資料表 | 保存內容 | 更新時機 |
| --- | --- | --- |
| `players` | 帳號、密碼、籌碼、勝場與敗場 | 登入查詢；下注扣款；派彩入帳；勝敗獎勵 |
| `game_history` | 比賽編號、黑白玩家、終局棋數、勝方與開始／結束時間 | 配對開局時新增；終局時更新 |
| `bet_history` | 比賽、下注帳號、下注方、金額、派彩及狀態欄位 | 成功下注時新增；正派彩入帳時更新 `payout` |

下注扣款與下注紀錄使用同一筆交易；派彩入帳與下注紀錄的派彩更新另用一筆交易。整場戰績、所有觀戰者派彩與對局結束紀錄並不是單一整體交易。

## 7. 回歸測試

在已備妥 GTK 顯示環境與開發套件的環境執行：

```sh
make test-regressions
```

| 測試原始碼 | 案例數 | 涵蓋內容 |
| --- | --- | --- |
| `tests/server_result_test.c` | 6 | 完整一局黑 42／白 22、黑白雙方分別離開、觀戰餘額、零餘額及查詢失敗；觀戰案例也驗證下注後餘額更新 |
| `tests/client_copy_result_test.c` | 7 | 黑勝／白勝／平手、依 Server 指定勝方、缺少勝方、未收到結果即 EOF，以及觀戰／扣款／派彩餘額解析 |
| `tests/client_copy_login_test.c` | 7 | 錯誤登入後修改帳密成功登入、籌碼標籤、超額／等額／低於餘額／零餘額／未知餘額下注；超額案例也確認修改金額後可再送出 |

以上共 20 項，最近一次回歸執行全部通過。Server 測試使用記憶體資料庫替身，通訊使用本機 socket；GTK 測試操作實際控制項。這些測試不代表已驗證真實 MySQL 的端到端部署，也未涵蓋所有斷線或多人同時操作的情況。

## 8. 未完成項目與目前限制

- AI 模組整合、逐步棋譜儲存與覆盤尚未實作，目前只儲存對局參賽者與最終結果。
- 比賽清單只在登入時傳送，沒有即時刷新指令；GTK 返回大廳是重新連線登入。
- 終端機版尚無觀戰下注輸入流程；終局仍依棋數判勝方，未使用新增的 `winner` 欄位，棄權結果可能與 Server 不一致；觀戰結束後還有未初始化結果變數的問題。
- 取消配對、斷線恢復及重新加入既有對局尚未實作。對已斷線玩家寫入資料時，`Writen()` 的錯誤處理可能提早結束 Game Child，斷線收尾仍需完善。
- 已離線的觀戰者會被結算迴圈略過，尚未提供離線派彩補償。下注一次的限制依觀戰連線保存，未以帳號在資料庫層限制同場重複下注。
- `bet_history.status` 與 `settled_at` 雖已建欄位，目前結算程式只更新 `payout`，尚未同步狀態與時間。
- 每場觀戰者的 64 個項目目前不會重用已離線項目；同一場累計加入達上限後不能繼續加入。
- `tests/client_copy_test.c` 與 `tests/client_copy_ui_test.c` 是尚未對齊目前 API／介面的舊測試；不屬於 `make test-regressions`，不能以其既有執行檔代表目前版本驗證結果。
- 密碼目前以明文儲存與傳送；Server 的登入除錯輸出也包含完整登入訊息。部分資料庫操作的失敗處理仍待補齊。
