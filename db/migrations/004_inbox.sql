CREATE TABLE IF NOT EXISTS inbox (
    uid BIGINT NOT NULL,
    seq BIGINT NOT NULL,
    mid BIGINT NOT NULL,
    PRIMARY KEY (uid, seq),
    UNIQUE KEY uq_inbox_uid_mid (uid, mid),
    KEY idx_inbox_mid (mid),
    CONSTRAINT fk_inbox_user FOREIGN KEY (uid) REFERENCES users(uid),
    CONSTRAINT fk_inbox_message FOREIGN KEY (mid) REFERENCES messages(mid),
    CONSTRAINT chk_inbox_seq CHECK (seq > 0)
) ENGINE=InnoDB
