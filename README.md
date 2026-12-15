# Othello TCP Server 專案架構與通訊協定

測試流程:
輸入帳號密碼
    ('player1', '123456', 1000),
    ('player2', '123456', 1000),
    ('spectator1', '123456', 5000),
    ('spectator2', '123456', 5000)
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

## 3. TCP protocol

1. 登入與比賽清單
0 username password -> Client 傳送帳號密碼登入
9 0 -> 登入成功
11 game_id black white -> 傳送目前進行中的比賽資訊
12 -> 比賽清單傳送完成
2. 玩家配對
10 0 -> 開始配對
14 0 -> 已進入配對佇列，等待對手
14 1 game_id color opponent -> 配對成功，通知比賽編號、棋色及對手
color = -1 -> 黑棋
color = 1 -> 白棋
3. 遊戲開始與落子
START color game_id -> 通知玩家遊戲開始
BOARD game_id + 8 行棋盤資料 -> 傳送完整棋盤
2 row col -> 玩家在指定位置落子
9 0 -> 落子成功
9 5 -> 非法落子
9 6 -> 尚未輪到該玩家
3 color -> 指定顏色的玩家自動 Pass
BOARD game_id + 8 行棋盤資料 -> 廣播更新後的棋盤
4. 觀戰功能
10 1 game_id -> 加入指定比賽觀戰
13 game_id black white -> 通知觀戰者比賽資訊
BOARD game_id + 8 行棋盤資料 -> 傳送目前棋盤
21 black_odds white_odds black_pool white_pool -> 傳送目前賠率及彩池資訊
5. 下注功能
20 side amount -> 對指定棋色下注
side = -1 -> 下注黑方
side = 1 -> 下注白方
9 0 -> 下注成功
9 5 -> 資料格式錯誤或重複下注
9 7 -> 籌碼不足或資料庫交易失敗
9 8 -> 已停止下注，無法繼續下注
21 black_odds white_odds black_pool white_pool -> 廣播更新後的賠率及彩池
6. 遊戲結束與結算
24 -> 停止下注
22 payout coins -> 通知下注者派彩金額及結算後籌碼
7 black_count white_count -> 通知遊戲結束及黑白棋數量
black_count > white_count -> 黑方勝利
black_count < white_count -> 白方勝利
black_count = white_count -> 平手
7. Server 內部運作
socketpair() -> 建立 Parent Server 與 Game Child 的 Unix Domain Socket Pair
fork() -> 建立獨立的 Game Child Process
SCM_RIGHTS -> Parent Server 將觀戰者 TCP socket 傳給 Game Child
Game Child Process -> 負責棋局、落子、棋盤同步、下注、賠率及結算
Parent Server -> 負責連線、登入、大廳、比賽清單、配對及觀戰者分配
close() -> 遊戲結束後關閉玩家、觀戰者及 IPC socket
exit() -> 結束 Game Child Process
補充：

0、2、10、20 主要是 Client 傳送給 Server 的指令。
3、7、11、12、13、14、21、22、24、START、BOARD 是 Server 傳送給 Client 的訊息。
9 是 Server 回覆操作結果的狀態碼。
socketpair()、fork()、SCM_RIGHTS 屬於 Server 內部機制，不是 Client 與 Server 之間的通訊指令。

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
