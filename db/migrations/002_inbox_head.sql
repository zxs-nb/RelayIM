CREATE TABLE IF NOT EXISTS inbox_head (
    uid BIGINT NOT NULL PRIMARY KEY,
    last_seq BIGINT NOT NULL DEFAULT 0,
    CONSTRAINT fk_inbox_head_user FOREIGN KEY (uid) REFERENCES users(uid),
    CONSTRAINT chk_inbox_head_seq CHECK (last_seq >= 0)
) ENGINE=InnoDB
