#!/bin/sh
# 两条命名管道分别向 Lin 和 Chen 的客户端写入消息。
set -eu
room=$(mktemp -d)
port=19090
server_pid=
lin_pid=
chen_pid=

cleanup() {
    for pid in "$lin_pid" "$chen_pid" "$server_pid"; do
        if [ -n "$pid" ]; then kill "$pid" 2>/dev/null || true; fi
    done
    wait || true
    rm -f "$room/lin.in" "$room/chen.in" "$room/server" "$room/lin" "$room/chen"
    rmdir "$room"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

wait_for() {
    tries=0
    until grep "$3" "$2" "$room/$1"; do
        tries=$((tries + 1))
        if [ "$tries" -ge 160 ]; then
            echo "Timed out waiting for $1: $2" >&2
            cat "$room/server" "$room/lin" "$room/chen" >&2
            exit 1
        fi
        sleep 0.1
    done
}

mkfifo "$room/lin.in" "$room/chen.in"
exec 3<>"$room/lin.in" 4<>"$room/chen.in"
touch "$room/lin" "$room/chen"
./server "$port" >"$room/server" 2>&1 &
server_pid=$!
wait_for server "Listening" -Fq
./client Lin "$port" <"$room/lin.in" >"$room/lin" 2>&1 &
lin_pid=$!
wait_for lin "Lin joined" -Fq
./client Chen "$port" <"$room/chen.in" >"$room/chen" 2>&1 &
chen_pid=$!
wait_for lin "Chen joined" -Fq
echo "1. 在线名单"
printf '%s\n' '/who' >&3
wait_for lin "* Online:" -Fq
grep -F '* Online:' "$room/lin"

echo "2. 双向通信"
printf '%s\n' '子进程退出了，ps 里还显示 Z。' >&3
wait_for chen 'Lin: 子进程退出了，ps 里还显示 Z。' -Fq
grep -F 'Lin: ' "$room/chen"
printf '%s\n' '在父进程里调用 wait 回收子进程。' >&4
wait_for lin 'Chen: 在父进程里调用 wait 回收子进程。' -Fq
grep -F 'Chen: ' "$room/lin"

echo "3. 共享笔记（/pin 和 /notes）"
printf '%s\n' '/pin wait(&status) 等待并回收一个子进程。' >&4
wait_for lin 'pinned note #1' -Fq
printf '%s\n' '/notes' >&3
wait_for lin 'End of notes' -Fq
sed -n '/Room notes/,/End of notes/p' "$room/lin"
grep -F '[sendfile]' "$room/server"

echo "4. Chen 暂停心跳，超时阈值为 12 秒"
printf '%s\n' '/heartbeat-off' >&4
wait_for server 'Chen heartbeat timeout' -Fq
wait_for lin 'Chen left' -Fq
wait "$chen_pid"
chen_pid=
printf '%s\n' '/who' >&3
wait_for lin '* Online: Lin' -Fxq
tail -n 2 "$room/lin"
echo "5. 回看聊天记录，查询连接池"
printf '%s\n' '/history' '/pool' >&3
wait_for lin '* SQLite pool:' -Fq
sed -n '/Recent messages/,/End of history/p' "$room/lin"
grep -F '* SQLite pool:' "$room/lin"
printf '%s\n' '/quit' >&3
wait "$lin_pid"
lin_pid=
wait_for server 'Lin left' -Fq
cat "$room/server"
