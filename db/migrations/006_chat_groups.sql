CREATE TABLE IF NOT EXISTS chat_groups (
    gid BIGINT NOT NULL AUTO_INCREMENT PRIMARY KEY,
    owner_id BIGINT NOT NULL,
    create_cid BINARY(16) NOT NULL,
    name VARBINARY(64) NOT NULL,
    created_at DATETIME(6) NOT NULL,
    UNIQUE KEY uq_chat_groups_owner_cid (owner_id, create_cid),
    CONSTRAINT fk_chat_groups_owner FOREIGN KEY (owner_id) REFERENCES users(uid),
    CONSTRAINT chk_chat_groups_name CHECK (OCTET_LENGTH(name) > 0)
) ENGINE=InnoDB
