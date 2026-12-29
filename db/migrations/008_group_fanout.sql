CREATE TABLE IF NOT EXISTS group_fanout (
    mid BIGINT NOT NULL PRIMARY KEY,
    recipients TINYINT UNSIGNED NOT NULL,
    CONSTRAINT fk_group_fanout_message FOREIGN KEY (mid) REFERENCES messages(mid),
    CONSTRAINT chk_group_fanout_count CHECK (recipients BETWEEN 1 AND 31)
) ENGINE=InnoDB
