#!/bin/bash
# 一键启动轻讯（QingXun）全部服务端（MySQL / Redis 需已运行）
# 用法:
#   ./start_servers.sh          启动全部服务（含 VerifyServer 若已配置）
#   ./start_servers.sh --no-mail 仅启动 C++ 服务端
#   ./start_servers.sh stop     停掉全部服务端
# 说明: 用 setsid + nohup 双重脱离终端，关掉终端窗口服务也不会退

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD="$SCRIPT_DIR/build"

start_one() {
    local dir=$1 bin=$2 log=$3
    shift 3
    cd "$BUILD/$dir" || return 1
    setsid nohup stdbuf -oL "./$bin" "$@" > "$log" 2>&1 < /dev/null &
    echo "started $bin $*  (log: $log)"
}

stop_all() {
    for n in GateServer StatusServer ChatServer ResourceServer; do
        pkill -x "$n" 2>/dev/null && echo "stopped $n"
    done
    pkill -f "$SCRIPT_DIR/VerifyServer/server.js" 2>/dev/null && echo "stopped VerifyServer"
}

if [ "$1" = "stop" ]; then
    stop_all
    exit 0
fi

WITH_MAIL=1
[ "$1" = "--no-mail" ] && WITH_MAIL=0

# 先清掉正在跑的旧实例（重新编译后重跑本脚本即可热更新）
stop_all
for i in $(seq 1 50); do
    alive=0
    for n in GateServer StatusServer ChatServer ResourceServer; do
        pgrep -x "$n" > /dev/null 2>&1 && alive=1
    done
    [ "$alive" -eq 0 ] && break
    sleep 0.1
done

# 确保 ResourceServer 文件输出目录存在
mkdir -p "$BUILD/ResourceServer/output" "$BUILD/ResourceServer/static"

# 检查依赖：Redis (127.0.0.1:6380) 未运行时，若本机装了 redis-server 则自动拉起
if ! (echo > /dev/tcp/127.0.0.1/6380) 2>/dev/null; then
    if command -v redis-server > /dev/null 2>&1; then
        setsid redis-server --bind 127.0.0.1 --port 6380 --requirepass 123456 \
            --save "" --appendonly no --dir /tmp > /tmp/redis_6380.log 2>&1 < /dev/null &
        for i in $(seq 1 20); do
            (echo > /dev/tcp/127.0.0.1/6380) 2>/dev/null && break
            sleep 0.1
        done
        if (echo > /dev/tcp/127.0.0.1/6380) 2>/dev/null; then
            echo "started Redis (127.0.0.1:6380, log: /tmp/redis_6380.log)"
        else
            echo "[WARN] Redis (127.0.0.1:6380) 自动启动失败，请检查 /tmp/redis_6380.log"
        fi
    else
        echo "[WARN] Redis (127.0.0.1:6380) 未运行，ChatServer 将无法启动！"
    fi
fi

if ! (echo > /dev/tcp/127.0.0.1/3306) 2>/dev/null; then
    echo "[WARN] MySQL (127.0.0.1:3306) 未运行，服务端可能无法正常处理登录/消息！"
fi

# 查找 node 可执行文件（兼容系统安装、~/.local/opt/node* 与 nvm 非交互 shell）
NODE_BIN="$(command -v node 2>/dev/null || ls -1d "$HOME"/.local/opt/node*/bin/node "$HOME"/.nvm/versions/node/*/bin/node 2>/dev/null | tail -n 1 || true)"

# 启动 VerifyServer（Node.js 邮件验证码服务）
MAIL_STARTED=0
if [ "$WITH_MAIL" -eq 1 ] && [ -n "$NODE_BIN" ] && [ -d "$SCRIPT_DIR/VerifyServer/node_modules" ] && [ -f "$SCRIPT_DIR/VerifyServer/config.json" ]; then
    cd "$SCRIPT_DIR/VerifyServer" || exit 1
    setsid nohup "$NODE_BIN" "$SCRIPT_DIR/VerifyServer/server.js" > /tmp/verifyserver.log 2>&1 < /dev/null &
    MAIL_STARTED=1
    echo "started VerifyServer  (log: /tmp/verifyserver.log)"
fi

# 启动 4 个 C++ 服务端（ChatServer 单二进制双配置起 ChatServer1 / ChatServer2）
start_one GateServer     GateServer     /tmp/gateserver.log
start_one StatusServer   StatusServer   /tmp/statusserver.log
start_one ChatServer     ChatServer     /tmp/chatserver1.log -c chat1.ini
start_one ChatServer     ChatServer     /tmp/chatserver2.log -c chat2.ini
start_one ResourceServer ResourceServer /tmp/resourceserver.log

sleep 1
echo "---- 端口检查 ----"
PORTS="8080 50052 8090 50055 8091 50056 9090"
[ "$MAIL_STARTED" -eq 1 ] && PORTS="50051 $PORTS"
for port in $PORTS; do
    ok=0
    for i in $(seq 1 20); do
        if (echo > /dev/tcp/127.0.0.1/$port) 2>/dev/null; then
            ok=1
            break
        fi
        sleep 0.1
    done
    [ "$ok" -eq 1 ] && echo "port $port: OK" || echo "port $port: FAIL"
done
