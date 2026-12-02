# Othello TCP Server 專案架構與通訊協定

> 所有 TCP 訊息都以 `\n` 結尾。Server 與 Client 使用逐行解析，因此缺少換行會造成對方持續等待。

---

## 1. 系統功能(已完成)

目前系統包含：

- 玩家帳號密碼登入
- MySQL 玩家資料、金幣與戰績
- 多個 Client 同時連線及登入
- 玩家配對佇列
- 一場遊戲一個 Child Process
- 黑白棋合法落子與翻棋判定
- 進行中比賽清單
- 觀戰者在遊戲途中加入
- 觀戰者下注黑方或白方
- 彩池制賠率
- 遊戲結束後更新戰績與結算籌碼
- Parent 與 Game Child 透過 Unix Domain Socket IPC 傳遞觀戰者 TCP fd

---
## 2. 系統功能(未完成)
- AI模組整合
- 覆盤
---

## 3. 整體 Process 架構

```text
                         TCP Clients
              ┌──────────────┼──────────────┐
              │              │              │
            Player        Player        Spectator
              │              │              │
              └──────────────┼──────────────┘
                             │ TCP
                    ┌────────▼────────┐
                    │  Parent Server  │
                    │ select() lobby  │
                    ├─────────────────┤
                    │ login           │
                    │ game list       │
                    │ matchmaking     │
                    │ active games    │
                    └───────┬─────────┘
                            │ socketpair + SCM_RIGHTS
              ┌─────────────▼─────────────┐
              │      Game Child Process    │
              │ select() game connections │
              ├────────────────────────────┤
              │ black player               │
              │ white player               │
              │ spectators[]               │
              │ board / turn / pass        │
              │ betting pools              │
              │ settlement                 │
              └────────────────────────────┘
```

---

## 4. TCP 訊息格式

### 4.1 基本規則

- 每一條控制訊息都以 `\n` 結尾。
- 整數使用十進位文字。
- 棋盤值：
  - `-1`：黑棋
  - `1`：白棋
  - `0`：空格
- 黑方永遠先行。
- Client 不應自行決定落子是否合法，Server 是最終判定者。

---

## 5. TCP protocol

## 遊戲通訊流程

Client 連線後，首先向 Parent Server 傳送 `0 username password` 進行登入。登入成功時，Parent Server 回覆 `9 0`，接著使用 `11 game_id black white` 傳送目前進行中的比賽清單，最後以 `12` 表示清單傳送完成。玩家若要參加配對，需傳送 `10 0`，第一位玩家會收到 `14 0`，表示已進入配對佇列並等待對手；第二位玩家加入後，Parent Server 會分別向兩位玩家傳送 `14 1 game_id color opponent`，其中 `color` 為 `-1` 代表黑棋、`1` 代表白棋。配對完成後，Parent Server 會建立 Unix Domain Socket Pair，並使用 `fork()` 建立專門管理該場比賽的 Game Child Process。從這個階段開始，玩家的遊戲訊息改由 Game Child 負責。Game Child 會先向兩位玩家傳送 `START color game_id`，再以 `BOARD game_id` 加上後續八行棋盤資料傳送初始棋盤。玩家落子時傳送 `2 row col`，合法落子會收到 `9 0`，非法落子會收到 `9 5`，非目前回合的玩家送出操作則會收到 `9 6`。每次合法落子後，Game Child 都會向黑方、白方及所有觀戰者廣播最新的完整棋盤；如果某方沒有合法步，Server 會傳送 `3 color` 表示該方自動 Pass，當黑白雙方連續都無法落子時，遊戲結束。

觀戰者登入後同樣會先收到進行中的比賽清單，接著可傳送 `10 1 game_id` 加入指定比賽。Parent Server 會透過 `SCM_RIGHTS` 將觀戰者的 TCP socket 傳給對應的 Game Child，Game Child 再回覆 `13 game_id black white`，並傳送目前棋盤及 `21 black_odds white_odds black_pool white_pool` 賠率資訊。觀戰者可使用 `20 side amount` 下注，其中 `side` 為 `-1` 表示黑方、`1` 表示白方。下注成功回覆 `9 0`，資料格式錯誤或重複下注回覆 `9 5`，籌碼不足或資料庫交易失敗回覆 `9 7`，停止下注後再下注則回覆 `9 8`。每次有效下注後，Game Child 會重新計算彩池賠率並向所有觀戰者廣播新的 `21` 訊息。

遊戲結束後，Game Child 會先向觀戰者傳送 `24` 表示停止下注，再統計黑白棋數量、更新玩家勝負場次與獎勵籌碼，並依照彩池比例結算所有下注。下注者會收到 `22 payout coins`，其中 `payout` 是本次派彩金額，`coins` 是結算後的籌碼餘額。最後，Game Child 會向黑方、白方及所有仍在線的觀戰者傳送 `7 black_count white_count`，Client 根據黑白棋數量顯示勝方或平手結果，之後 Game Child 關閉該場遊戲的玩家、觀戰者及 IPC socket，並結束 Child Process。整體架構中，Parent Server 只負責連線、登入、大廳、比賽清單、配對及觀戰者分配，實際棋局、棋盤同步、下注、賠率與結算則由每場比賽獨立的 Game Child Process 負責。
---

## 7. Client 狀態轉移

```text
DISCONNECTED
    │ connect()
    ▼
CONNECTED
    │ 送 0 username password
    ▼
WAIT_LOGIN_RESULT
    ├─ 9 5 ───────────────► LOGIN_FAILED / DISCONNECTED
    └─ 9 0
         ▼
READ_GAME_LIST
    ├─ 11 ...：加入畫面上的比賽清單
    └─ 12
         ▼
LOBBY
    ├─ 送 10 0 ───────────► WAIT_MATCH
    └─ 送 10 1 game_id ───► SPECTATING

WAIT_MATCH
    ├─ 14 0：保持等待
    └─ 14 1：保存 game_id、color、opponent
         ▼
WAIT_START
    └─ START color game_id
         ▼
PLAYING
    ├─ BOARD：更新棋盤
    ├─ 輪到自己：允許落子
    ├─ 9 5：落子失敗，重新輸入
    ├─ 3 color：更新回合
    └─ 7 black white
         ▼
GAME_OVER

SPECTATING
    ├─ 13：加入成功
    ├─ BOARD：更新觀戰棋盤
    ├─ 21：更新賠率與彩池
    ├─ 送 20 side amount：下注
    ├─ 22：顯示派彩與餘額
    ├─ 24：停用下注
    └─ 7：顯示比賽結果
         ▼
GAME_OVER
```

### Console Client 關鍵函式

| 函式 | 負責內容 |
|---|---|
| `con()` | 建立 socket 並連線 Server |
| `login()` | 讀取帳密、送登入訊息、接收 `9 0` |
| `enter_lobby()` | 讀取 `11/12`，收到 `12` 後送 `10 0` |
| `wait_to_start()` | 處理 `14 0`、`14 1`、`START` |
| `read_board()` | 在 `BOARD game_id` 後讀取八行棋盤 |
| `input()` | 取得座標並送 `2 row col` |
| `in_game()` | 遊戲主迴圈，處理棋盤、Pass、ACK、結果 |

---

## 8. Parent Server 狀態轉移

每個尚未進入遊戲的 Client 使用 `PendingClient`：

```c
CLIENT_UNUSED
CLIENT_WAIT_LOGIN
CLIENT_WAIT_MODE
```

```text
ACCEPT
  │ 建立 non-blocking socket
  ▼
CLIENT_WAIT_LOGIN
  ├─ 無完整一行：保留 buffer，等待下一次 select()
  ├─ 登入失敗：送 9 5，關閉連線
  └─ 登入成功：送 9 0、11...、12
         ▼
CLIENT_WAIT_MODE
  ├─ 收到 10 0：移交到玩家配對流程
  └─ 收到 10 1 game_id：將 fd 傳給 Game Child
         ▼
CLIENT_UNUSED
```

### 為什麼 Lobby 使用 non-blocking

若 Parent 使用 blocking `Readline()`：

```text
Client A 連線但不送資料
→ Parent 卡住
→ Client B 無法登入
```

現在使用：

- `fcntl(fd, F_SETFL, O_NONBLOCK)`
- `select()`
- 每個 Client 自己的 input buffer

因此多個 Client 可以同時停留在登入畫面或大廳，不會互相阻塞。

---



## 17. 建議新增協定

### 取消配對

Client：

```text
15
```

Server：

```text
15 0
```

### 玩家棄權

Client：

```text
16
```

Server 廣播：

```text
16 username
```

這兩個指令可避免將所有離線狀況都混在 `6`。
