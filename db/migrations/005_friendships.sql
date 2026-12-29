CREATE TABLE IF NOT EXISTS friendships (
    lo BIGINT NOT NULL,
    hi BIGINT NOT NULL,
    requested_by BIGINT NOT NULL,
    state VARCHAR(8) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,
    PRIMARY KEY (lo, hi),
    KEY idx_friendships_hi_lo (hi, lo),
    CONSTRAINT fk_friendships_lo FOREIGN KEY (lo) REFERENCES users(uid),
    CONSTRAINT fk_friendships_hi FOREIGN KEY (hi) REFERENCES users(uid),
    CONSTRAINT chk_friendships_pair CHECK (lo > 0 AND lo < hi),
    CONSTRAINT chk_friendships_requester CHECK (requested_by IN (lo, hi)),
    CONSTRAINT chk_friendships_state CHECK (CAST(state AS BINARY) IN ('pending', 'accepted'))
) ENGINE=InnoDB
