-- =========================================================
-- 黑白棋專題資料庫初始化檔案
-- 執行方式：
-- sudo mysql < othello.sql
-- =========================================================

-- 1. 建立資料庫
CREATE DATABASE IF NOT EXISTS othello
    CHARACTER SET utf8mb4
    COLLATE utf8mb4_unicode_ci;

USE othello;


-- =========================================================
-- 2. 刪除舊資料表
-- 開發測試階段可保留。
-- 正式上線後不要隨意執行，否則會刪除所有資料。
-- =========================================================

DROP TABLE IF EXISTS bet_history;
DROP TABLE IF EXISTS game_history;
DROP TABLE IF EXISTS players;


-- =========================================================
-- 3. 玩家資料表
-- =========================================================

CREATE TABLE players (
    id INT UNSIGNED AUTO_INCREMENT PRIMARY KEY,

    username VARCHAR(64) NOT NULL,

    password VARCHAR(255) NOT NULL,

    coins INT UNSIGNED NOT NULL DEFAULT 1000,

    wins INT UNSIGNED NOT NULL DEFAULT 0,

    losses INT UNSIGNED NOT NULL DEFAULT 0,

    created_at TIMESTAMP NOT NULL
        DEFAULT CURRENT_TIMESTAMP,

    updated_at TIMESTAMP NOT NULL
        DEFAULT CURRENT_TIMESTAMP
        ON UPDATE CURRENT_TIMESTAMP,

    CONSTRAINT uq_players_username
        UNIQUE (username)
) ENGINE=InnoDB;


-- =========================================================
-- 4. 對局紀錄表
-- =========================================================

CREATE TABLE game_history (
    game_id INT UNSIGNED AUTO_INCREMENT PRIMARY KEY,

    black_player VARCHAR(64) NOT NULL,

    white_player VARCHAR(64) NOT NULL,

    black_score TINYINT UNSIGNED DEFAULT NULL,

    white_score TINYINT UNSIGNED DEFAULT NULL,

    winner ENUM(
        'black',
        'white',
        'draw',
        'unfinished'
    ) NOT NULL DEFAULT 'unfinished',

    started_at TIMESTAMP NOT NULL
        DEFAULT CURRENT_TIMESTAMP,

    finished_at TIMESTAMP NULL DEFAULT NULL,

    CONSTRAINT fk_game_black_player
        FOREIGN KEY (black_player)
        REFERENCES players(username)
        ON UPDATE CASCADE
        ON DELETE RESTRICT,

    CONSTRAINT fk_game_white_player
        FOREIGN KEY (white_player)
        REFERENCES players(username)
        ON UPDATE CASCADE
        ON DELETE RESTRICT,

    INDEX idx_game_black_player (black_player),
    INDEX idx_game_white_player (white_player),
    INDEX idx_game_started_at (started_at)
) ENGINE=InnoDB;


-- =========================================================
-- 5. 下注紀錄表
-- =========================================================

CREATE TABLE bet_history (
    id INT UNSIGNED AUTO_INCREMENT PRIMARY KEY,

    game_id INT UNSIGNED NOT NULL,

    bettor VARCHAR(64) NOT NULL,

    target ENUM(
        'black',
        'white'
    ) NOT NULL,

    bet_amount INT UNSIGNED NOT NULL,

    payout INT UNSIGNED NOT NULL DEFAULT 0,

    status ENUM(
        'pending',
        'won',
        'lost',
        'refunded'
    ) NOT NULL DEFAULT 'pending',

    created_at TIMESTAMP NOT NULL
        DEFAULT CURRENT_TIMESTAMP,

    settled_at TIMESTAMP NULL DEFAULT NULL,

    CONSTRAINT fk_bet_game
        FOREIGN KEY (game_id)
        REFERENCES game_history(game_id)
        ON UPDATE CASCADE
        ON DELETE RESTRICT,

    CONSTRAINT fk_bet_bettor
        FOREIGN KEY (bettor)
        REFERENCES players(username)
        ON UPDATE CASCADE
        ON DELETE RESTRICT,

    INDEX idx_bet_game_id (game_id),
    INDEX idx_bet_bettor (bettor),
    INDEX idx_bet_status (status),

    CONSTRAINT chk_bet_amount
        CHECK (bet_amount > 0)
) ENGINE=InnoDB;


-- =========================================================
-- 6. 建立測試帳號
-- 注意：目前密碼是明文，只適合課堂測試。
-- =========================================================

INSERT INTO players (
    username,
    password,
    coins
)
VALUES
    ('p1', '123456', 1000),
    ('p2', '123456', 1000),
    ('p3', '123456', 5000),
    ('p4', '123456', 5000)
ON DUPLICATE KEY UPDATE
    username = VALUES(username);


-- =========================================================
-- 7. 顯示建立結果
-- =========================================================

SHOW TABLES;

SELECT
    id,
    username,
    coins,
    wins,
    losses,
    created_at
FROM players;

SHOW CREATE TABLE game_history;