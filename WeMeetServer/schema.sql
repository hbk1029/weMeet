CREATE DATABASE IF NOT EXISTS wechat_db
  CHARACTER SET utf8mb4
  COLLATE utf8mb4_0900_ai_ci;

USE wechat_db;

CREATE TABLE IF NOT EXISTS t_user (
  id INT NOT NULL AUTO_INCREMENT,
  name VARCHAR(30) NOT NULL,
  tel VARCHAR(30) NOT NULL,
  password_hash VARCHAR(255) NOT NULL,
  iconid INT DEFAULT 8,
  feeling VARCHAR(100) DEFAULT '好好学习',
  status TINYINT DEFAULT 0,
  PRIMARY KEY (id),
  UNIQUE KEY uk_user_name (name),
  UNIQUE KEY uk_user_tel (tel)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;

CREATE TABLE IF NOT EXISTS t_friend (
  id INT NOT NULL AUTO_INCREMENT,
  user_id INT NOT NULL,
  friend_id INT NOT NULL,
  PRIMARY KEY (id),
  KEY fk_friend_user (user_id),
  KEY fk_friend_friend (friend_id),
  CONSTRAINT fk_friend_user
    FOREIGN KEY (user_id) REFERENCES t_user (id) ON DELETE CASCADE,
  CONSTRAINT fk_friend_friend
    FOREIGN KEY (friend_id) REFERENCES t_user (id) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;

CREATE TABLE IF NOT EXISTS t_friend_requests (
  id INT NOT NULL AUTO_INCREMENT,
  from_user_id INT NOT NULL,
  to_user_id INT NOT NULL,
  status TINYINT DEFAULT 0,
  PRIMARY KEY (id),
  KEY fk_fr_from (from_user_id),
  KEY fk_fr_to (to_user_id),
  CONSTRAINT fk_fr_from
    FOREIGN KEY (from_user_id) REFERENCES t_user (id) ON DELETE CASCADE,
  CONSTRAINT fk_fr_to
    FOREIGN KEY (to_user_id) REFERENCES t_user (id) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;

CREATE TABLE IF NOT EXISTS t_meeting (
  id INT NOT NULL AUTO_INCREMENT,
  meeting_code INT NOT NULL,
  creator_id INT NOT NULL,
  creator_name VARCHAR(30) NOT NULL,
  status TINYINT DEFAULT 1,
  create_time DATETIME DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (id),
  UNIQUE KEY uk_meeting_code (meeting_code)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;

CREATE TABLE IF NOT EXISTS t_meeting_member (
  id INT NOT NULL AUTO_INCREMENT,
  meeting_id INT NOT NULL,
  user_id INT NOT NULL,
  user_name VARCHAR(30) NOT NULL,
  join_time DATETIME DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (id),
  UNIQUE KEY uk_meeting_user (meeting_id, user_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_ai_ci;
