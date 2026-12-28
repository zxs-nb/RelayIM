CREATE TABLE IF NOT EXISTS messages (
    mid BIGINT NOT NULL AUTO_INCREMENT PRIMARY KEY,
    sender_id BIGINT NOT NULL,
    cid BINARY(16) NOT NULL,
    kind VARCHAR(8) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,
    target_id BIGINT NOT NULL,
    body VARBINARY(4096) NOT NULL,
    created_at DATETIME(6) NOT NULL,
    UNIQUE KEY uq_messages_sender_cid (sender_id, cid),
    CONSTRAINT fk_messages_sender FOREIGN KEY (sender_id) REFERENCES users(uid),
    CONSTRAINT chk_messages_target CHECK (target_id > 0),
    CONSTRAINT chk_messages_body CHECK (OCTET_LENGTH(body) > 0)
) ENGINE=InnoDB
