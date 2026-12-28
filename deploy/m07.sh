#!/usr/bin/env bash
# 从任意终端启动 M07 专用实验环境。各进程前台运行，Ctrl+C 只停止当前进程。
set -eu
cd "$(dirname "$0")/.."
export RELAYIM_LAB_DIR=m07-lab RELAYIM_DB_PORT=33337
lab="$PWD/build/$RELAYIM_LAB_DIR"
export RELAYIM_DB_PASSWORD_FILE="$lab/db-password"
socket="$lab/redis.sock"
compose=(docker compose -p relayim_m07 -f deploy/lab.yml)
case "${1:-}" in
    mysql)
        "${compose[@]}" up -d --pull never --wait mysql
        timeout 20s build/debug/db_migrate db/migrations
        ;;
    redis)
        umask 077
        exec 9>"$lab/redis.lock"
        flock -n 9 || { echo "M07 Redis 已运行" >&2; exit 1; }
        if [[ -e "$socket" || -L "$socket" ]]; then
            echo "M07 套接字已存在，请先核对进程" >&2
            exit 1
        fi
        exec redis-server --port 0 --unixsocket "$socket" --unixsocketperm 700 \
            --dir "$lab" --save '' --appendonly no --loglevel warning
        ;;
    A|B)
        [[ $("${compose[@]}" port mysql 3306) == "127.0.0.1:$RELAYIM_DB_PORT" ]] || exit 1
        port=9101
        if [[ $1 == B ]]; then port=9102; fi
        exec build/debug/relay-server --auth 1 --threads 4 --node "$1" --port "$port" \
            --redis-socket "$socket"
        ;;
    status)
        "${compose[@]}" ps mysql
        redis-cli -s "$socket" --raw PING
        redis-cli -s "$socket" --raw PUBSUB NUMSUB relay.v1.changed
        ;;
    stop-mysql) "${compose[@]}" stop mysql ;;
    *) echo "用法 bash deploy/m07.sh mysql|redis|A|B|status|stop-mysql" >&2; exit 2 ;;
esac
