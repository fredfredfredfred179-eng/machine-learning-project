# Ubuntu 專案設定（Ubuntu 26.04 / WSL）

## 1. 安裝套件

```bash
sudo apt update
sudo apt install -y build-essential pkg-config libgtk-4-dev mysql-server mysql-client default-libmysqlclient-dev
```

## 2. 檢查編譯環境

```bash
gcc --version
make --version
pkg-config --modversion gtk4
pkg-config --modversion mysqlclient
mysql --version
```

## 3. 編譯 UNP 函式庫

在 `unpv13e` 目錄執行，保留 `Make.defines`、`config.h`、`lib/unp.h`、`libunp.a` 與專案的相對位置。

```bash
cd /path/to/unpv13e
make
ls -l Make.defines config.h lib/unp.h libunp.a
```

## 4. 啟動 MySQL

```bash
sudo systemctl start mysql
sudo systemctl status mysql --no-pager
```

## 5. 初始化資料庫

進入專案目錄。**注意：`othello.sql` 會刪除並重建現有資料表與資料。**

```bash
cd /path/to/unpv13e/fork-machine-learning-project
sudo mysql < othello.sql
```

建立 Server 使用的本機帳號（密碼需與 `server.c` 的 `db_init()` 一致）。

```bash
sudo mysql <<'SQL'
CREATE USER IF NOT EXISTS 'othello_user'@'localhost' IDENTIFIED BY 'othello123';
ALTER USER 'othello_user'@'localhost' IDENTIFIED BY 'othello123';
GRANT SELECT, INSERT, UPDATE ON othello.* TO 'othello_user'@'localhost';
SQL
```

## 6. 驗證資料庫

```bash
mysql -u othello_user -p -h localhost -e 'SHOW TABLES; SELECT username, coins FROM othello.players;' othello
```

輸入密碼 `othello123`；應看到 `players`、`game_history`、`bet_history`。測試帳號為 `p1`、`p2`、`p3`、`p4`，密碼均為 `123456`。

## 7. 編譯程式

在專案目錄執行。`-B` 會重新編譯並連結 Server，避免舊版 `libmysqlclient.so.21` 相依問題。

```bash
make -B server
make client
make client_copy
ldd ./server | grep 'not found' || true
ldd ./client | grep 'not found' || true
ldd ./client_copy | grep 'not found' || true
```

若 `server` 已是資料夾，先將該資料夾改名，或將 Makefile 的輸出目標改為 `server_app` 並使用 `make -B server_app`。

## 8. 啟動

終端機 1：

```bash
./server
```

終端機 2（GTK4，需 X11/Wayland）：

```bash
./client_copy 127.0.0.1
```

CLI 客戶端（依程式的參數要求）：

```bash
./client 127.0.0.1
```

跨機連線時，需允許 TCP `9887` 並將 `127.0.0.1` 改成 Server 的 IPv4 位址。
