CREATE TABLE IF NOT EXISTS group_members (
    gid BIGINT NOT NULL,
    uid BIGINT NOT NULL,
    PRIMARY KEY (gid, uid),
    KEY idx_group_members_uid_gid (uid, gid),
    CONSTRAINT fk_group_members_group FOREIGN KEY (gid) REFERENCES chat_groups(gid),
    CONSTRAINT fk_group_members_user FOREIGN KEY (uid) REFERENCES users(uid)
) ENGINE=InnoDB
