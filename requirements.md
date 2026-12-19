# 環境與套件需求

本專案為 C 程式，使用系統套件與 UNP 函式庫。以下安裝指令適用於 Ubuntu；目前檢查環境為 Ubuntu 26.04。功能與操作流程請參閱 [README.md](README.md)。

## 1. 編譯需求

| 項目 | Ubuntu 套件／來源 | 用途 |
| --- | --- | --- |
| GCC、make 與基本 C 開發環境 | `build-essential` | 編譯 Server、CLI Client 與 GTK Client；原始碼使用 C99 以上語法 |
| 套件編譯參數查詢 | `pkg-config` | 查詢 `mysqlclient` 與 `gtk4` 的標頭及連結參數 |
| MySQL C 開發檔案 | `default-libmysqlclient-dev` | 提供 MySQL 開發套件；目前 Ubuntu 來源相依於 `libmysqlclient-dev` |
| GTK 4 開發檔案 | `libgtk-4-dev` | 編譯 `client_copy`；目前 `makefile` 要求 GTK ≥ 4.0 |
| UNP 函式庫 | 專案上一層的 UNP 原始碼與建置結果 | 提供 `unp.h`、`libunp.a` 及 `Make.defines` |

`make` 預設建置三個程式，因此需要以上全部編譯依賴。只建置 CLI Client 可執行 `make client`；只建置 GTK Client 可執行 `make client_copy`。

## 2. 執行需求

| 程式 | 所需環境 |
| --- | --- |
| `server` | Linux／POSIX 的 Socket、`fork()`、Unix Domain Socket；相容版本的 MySQL Client 動態函式庫；本機 MySQL 服務 |
| `client` | 終端機，以及可連到 Server 的 IPv4 網路 |
| `client_copy` | GTK 4 執行函式庫（Ubuntu：`libgtk-4-1`）、可用的 X11 或 Wayland 圖形環境，以及可連到 Server 的 IPv4 網路 |

- 本機資料庫安裝 `mysql-server`，匯入與管理工具安裝 `mysql-client`。
- 開發套件會帶入對應的執行函式庫，不需另選一個舊版 MySQL 函式庫安裝。
- POSIX threads 與 semaphore 由系統 C 開發環境提供，建置時使用 `-lpthread`。
- Server／Client 目前使用 TCP `9887`（`SERV_PORT + 10`）；跨機連線時需允許此連接埠。

## 3. Ubuntu 安裝指令

在同一台機器編譯並執行完整系統：

```sh
sudo apt update
sudo apt install build-essential pkg-config libgtk-4-dev mysql-server mysql-client default-libmysqlclient-dev
```

確認開發套件可被建置工具找到：

```sh
gcc --version
make --version
pkg-config --modversion gtk4
pkg-config --modversion mysqlclient
mysql --version
```

## 4. UNP 目錄配置與建置

目前 `makefile` 使用以下相對路徑，需保留完整 UNP 目錄配置：

```text
unpv13e/
├── Make.defines
├── config.h
├── lib/
│   └── unp.h
├── libunp.a
└── fork-machine-learning-project/
    └── makefile
```

從專案根目錄編譯：

```sh
make
```

若更換 MySQL 函式庫版本，需連同 Server 的物件檔重新建置。以下指令強制重編譯 Server：

```sh
make -B server
ldd ./server
```

`ldd` 輸出不應出現 `not found`。

## 5. MySQL 初始化需求

Server 的 `db_init()` 目前設定為：

| 設定 | 值 |
| --- | --- |
| 主機 | `localhost` |
| 資料庫 | `othello` |
| 使用者 | `othello_user` |
| 密碼 | 與 `server.c` 的 `db_init()` 設定一致 |

準備流程：

1. 啟動本機 MySQL 服務，例如使用 systemd 的環境執行 `sudo systemctl start mysql`。
2. 以資料庫管理者匯入 `othello.sql`，例如 `sudo mysql < othello.sql`。此檔會刪除並重建既有資料表。
3. 建立 `othello_user` 的本機登入帳號，密碼需與 `db_init()` 一致；授予 `othello.*` 的 `SELECT`、`INSERT`、`UPDATE` 權限。
4. 確認資料庫有 `players`、`game_history`、`bet_history`，再啟動 `./server`。

`othello.sql` 不會建立資料庫使用者。初始化的遊戲測試帳號為 `p1`、`p2`、`p3`、`p4`，密碼皆為 `123456`。

## 6. 本次環境檢查結果

- GCC、make、pkg-config、GTK 4、MySQL 命令列工具與 `mysqlclient` 開發設定已可用。
- `../Make.defines`、`../lib/unp.h` 與 `../libunp.a` 已存在，`makefile` 已使用上一層路徑。
- 現有 `server` 執行檔仍依賴缺少的 `libmysqlclient.so.21`；目前 Ubuntu 套件來源使用 `libmysqlclient.so.24`，需執行 `make -B server` 重新連結。
- 現有 `client` 與 `client_copy` 的 `ldd` 檢查未發現缺少的動態函式庫。
- 本次未驗證 MySQL 服務是否可登入、資料表是否已初始化，亦未執行重新編譯；這些需依上述流程另行確認。
