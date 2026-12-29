#!/usr/bin/env bash
# M10 独立实验栈。各前台组件用 Ctrl+C 单独停止，数据库卷保留。
set -eu
cd "$(dirname "$0")/.."
export RELAYIM_LAB_DIR=m10-lab RELAYIM_DB_PORT=33340
lab="$PWD/build/$RELAYIM_LAB_DIR"
export RELAYIM_DB_PASSWORD_FILE="$lab/db-password"
compose=(docker compose -p relayim_m10 -f deploy/lab.yml)
socket="$lab/redis.sock"

check_mysql() {
    [[ $("${compose[@]}" port mysql 3306) == "127.0.0.1:$RELAYIM_DB_PORT" ]] ||
        { echo "请先核对 M10 专用容器与端口" >&2; exit 1; }
}

case "${1:-}" in
    mysql)
        "${compose[@]}" up -d --pull never --wait mysql
        check_mysql
        timeout 20s build/release/db_migrate db/migrations
        ;;
    redis)
        umask 077
        exec 9>"$lab/redis.lock"
        flock -n 9 || { echo "M10 Redis 已运行" >&2; exit 1; }
        [[ ! -e $socket && ! -L $socket ]] || { echo "请核对 M10 套接字" >&2; exit 1; }
        exec redis-server --port 0 --unixsocket "$socket" --unixsocketperm 700 \
            --dir "$lab" --save '' --appendonly no --loglevel warning
        ;;
    A|B)
        check_mysql
        port=9101
        if [[ $1 == B ]]; then port=9102; fi
        exec build/release/relay-server --auth 1 --threads 4 --node "$1" --port "$port" \
            --redis-socket "$socket" --drain-ms 2000
        ;;
    proxy) exec python3 -B deploy/stream.py serve ;;
    status)
        python3 -B deploy/stream.py health
        check_mysql
        "${compose[@]}" exec -T mysql mysqladmin --no-defaults --protocol=tcp -h127.0.0.1 ping --silent
        [[ $(redis-cli -s "$socket" --raw PING) == PONG ]]
        subscribers=$(redis-cli -s "$socket" --raw PUBSUB NUMSUB relay.v1.changed)
        printf '%s\n' "$subscribers"
        [[ $subscribers == $'relay.v1.changed\n2' ]]
        ;;
    stop-mysql) check_mysql; "${compose[@]}" stop mysql ;;
    *) echo "用法 bash deploy/m10.sh mysql|redis|A|B|proxy|status|stop-mysql" >&2; exit 2 ;;
esac
