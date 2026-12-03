#!/bin/bash
# debug_env.sh — 一键启动 WSL → Windows JLinkGDBServer 调试环境
#
# 架构（直连方案，无 portproxy）:
#   GDB → localhost:2331 → socat → Windows_IP:2331 → JLink(0.0.0.0:2331)
#
#   JLink 用 -LocalHostOnly 0 绑定 0.0.0.0:2331（所有接口），
#   socat 直接把 WSL localhost 的流量转发到 Windows IP，
#   完全绕过 portproxy 或 WSL2 内建转发。
#
# 前置条件（只需一次）:
#   无。不再依赖 portproxy / 防火墙规则 / WSL2 内建转发。
#
# 历史教训:
#   - 2026-09-26: portproxy zombie rule 反复出现（§8.7/§8.9/§8.10），
#     IP Helper 重启重建仍无法恢复。改用 -LocalHostOnly 0 直连后一次成功。
#     → 彻底移除 portproxy/WSL2 内建转发两条 fallback 路径
#   - 2026-09-25: nc -zv localhost 只能测 socat listen 端口，不能测转发是否可达
#     → 先 socat 再 /dev/tcp 验证
#   - 2026-09-25: netstat 看到 0.0.0.0:2331 是 svchost(portproxy) 不是 JLink
#     → Step 1 不再暴力杀 0.0.0.0:PORT 的进程
#   - 2026-12-03: /dev/tcp 只证 socat 在听，不证 JLink 在服务。JLink 会出现
#     「端口 LISTENING 但 accept 队列卡死」：Windows 本机 127.0.0.1:2331 也连不上
#     （::1:2331、2332/2333 正常），连接在 netstat 里堆成 CLOSE_WAIT。
#     → 就绪判据改成真实 GDB 握手（发 `$?#3f` 收到回复），失败则自动重启 JLink

# JLink 路径由环境变量提供（示例：%JLINK_HOME%\\JLinkGDBServerCL.exe）；
# 也可在仓库根放 .debug_env.local（已 ignore）设置 JLINK_EXE。
# 未设置时按 Windows PATH 查找。不要把本机安装路径写回仓库。
ROOT_DIR=$(cd "$(dirname "$0")/.." && pwd)
if [ -z "${JLINK_EXE:-}" ] && [ -f "$ROOT_DIR/.debug_env.local" ]; then
    . "$ROOT_DIR/.debug_env.local"
fi
JLINK_EXE="${JLINK_EXE:-JLinkGDBServerCL.exe}"
DEVICE="STM32H743II"
PORT=2331
WINDOWS_IP=$(ip route show default | awk '{print $3}')

# GDB remote 协议握手探测：发 `$?#3f`（halt-reason 查询），收到任意回复即说明
# 对端 GDB Server 真的在处理连接。只测 TCP connect 不够——JLink 会卡在
# 「端口 LISTENING、accept 队列不消费」，此时 connect 也可能成功但永远等不到数据。
gdb_probe() {  # $1=host $2=port $3=timeout 秒
    python3 - "$1" "$2" "$3" <<'PY'
import socket, sys
host, port, timeout = sys.argv[1], int(sys.argv[2]), float(sys.argv[3])
s = socket.socket()
s.settimeout(timeout)
try:
    s.connect((host, port))
    s.sendall(b"$?#3f")
    sys.exit(0 if s.recv(64) else 1)
except OSError:
    sys.exit(1)
finally:
    s.close()
PY
}

start_jlink() {
    powershell.exe -Command "Start-Process -WindowStyle Normal -FilePath '$JLINK_EXE' -ArgumentList '-device $DEVICE -if SWD -speed 4000 -port $PORT -LocalHostOnly 0'" > /dev/null 2>&1 || true
}

echo ""
echo "============================================"
echo "  WSL -> J-Link 调试环境启动脚本"
echo "============================================"
echo "  设备     : $DEVICE"
echo "  端口     : $PORT"
echo "  Win IP  : $WINDOWS_IP"
echo "============================================"
echo ""

# ========== Step 1: 清干净所有旧进程 ==========
echo "[1/4] 全清理旧进程..."

# 杀 WSL 侧的 socat（避免端口占用）
pkill -9 -f "socat.*$PORT" 2>/dev/null || true
sleep 1

# 杀 Windows 侧的 JLinkGDBServer（确保下次启动绑定正确的端口 + -LocalHostOnly 0）
powershell.exe "taskkill /F /IM JLinkGDBServerCL.exe" 2>/dev/null || true
sleep 2

echo "  所有旧进程已清理"

# ========== Step 2: 启动 JLink（-LocalHostOnly 0 直接绑定 0.0.0.0）==========
echo "[2/4] 启动 Windows JLinkGDBServer..."

echo "  $JLINK_EXE -device $DEVICE -if SWD -speed 4000 -port $PORT -LocalHostOnly 0"
# -LocalHostOnly 0: JLink 绑定 0.0.0.0（所有网络接口），
#                   不再需要 portproxy / WSL2 内建转发
start_jlink

# 就绪判据：不是端口 LISTENING，而是 WSL 直连 Windows 后能完成一次 GDB 握手。
# 卡死状态下端口仍在监听，只有真实协议往返才能区分（2026-12-03 教训）。
echo "  等待 JLink 完成 GDB 握手..."
JLINK_READY=false
for attempt in 1 2 3; do
    for i in $(seq 1 20); do
        sleep 1
        jpid=$(powershell.exe "Get-Process JLinkGDBServerCL -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Id" 2>/dev/null | tr -d '\r')
        if [ -z "$jpid" ]; then
            echo "  等待 JLink 进程... (${i}s)"
            continue
        fi
        if gdb_probe "$WINDOWS_IP" "$PORT" 1; then
            echo "  GDB 握手成功 (${i}s)"
            JLINK_READY=true
            break 2
        fi
        echo "  JLink 进程在，但 GDB 无响应... (${i}s)"
    done
    echo "  JLink 未响应 GDB 握手，重启后重试 (${attempt}/3)"
    powershell.exe "taskkill /F /IM JLinkGDBServerCL.exe" > /dev/null 2>&1 || true
    sleep 2
    start_jlink
done

if [ "$JLINK_READY" = false ]; then
    echo "  自动启动失败，请手动打开 Windows -> 启动 JLinkGDBServer:"
    echo "     & \"$JLINK_EXE\" -device $DEVICE -if SWD -speed 4000 -port $PORT -LocalHostOnly 0"
    echo "  启动后按回车键继续..."
    read -p "  按回车键继续..."
fi

# ========== Step 3: socat 直连 Windows_IP ==========
echo "[3/4] 启动 socat 隧道（直连 Windows_IP）..."

pkill -9 -f "socat.*$PORT" 2>/dev/null || true
sleep 1

echo "  启动 socat: localhost:$PORT -> $WINDOWS_IP:$PORT"
socat TCP-LISTEN:$PORT,reuseaddr,fork TCP:$WINDOWS_IP:$PORT &
SOCAT_PID=$!
sleep 2

# 最终验证：走完整链路（localhost -> socat -> Windows JLink）做一次 GDB 握手。
# `/dev/tcp` 只能证明 socat 在 listen，socat 即使上游连不上也会本地 accept
# （2026-09-25 §8.8 / 2026-12-03 教训）。
if gdb_probe 127.0.0.1 "$PORT" 3; then
    echo "  链路验证通过 (PID: $SOCAT_PID, localhost:$PORT -> $WINDOWS_IP:$PORT)"
else
    echo "  ✗ 链路验证失败：socat 在听但到不了 JLink。请检查:"
    echo "     1. JLinkGDBServer 是否在 Windows 运行（带 -LocalHostOnly 0）"
    echo "     2. WSL 到 Windows 网络: timeout 3 bash -c 'echo >/dev/tcp/$WINDOWS_IP/$PORT'"
    echo "     3. J-Link 若在 Windows 本机也连不上（127.0.0.1:$PORT 超时），重启 JLinkGDBServer"
fi

# ========== Step 4: 更新 launch.json ==========
echo "[4/4] 更新 launch.json..."
LAUNCH_FILE="$(cd "$(dirname "$0")/.." && pwd)/.vscode/launch.json"
if [ -f "$LAUNCH_FILE" ]; then
    sed -i "s/\"gdbTarget\": \"localhost:[0-9]*\"/\"gdbTarget\": \"localhost:$PORT\"/" "$LAUNCH_FILE"
    echo "  gdbTarget -> localhost:$PORT"
fi

echo ""
echo "============================================"
echo "  调试环境就绪！请按 F5 开始调试"
echo "============================================"
echo ""

# 捕获 Ctrl+C 只杀 socat，不影响 Windows 上的 JLink 窗口
trap "echo '正在退出（不影响 JLink 窗口）'; kill $SOCAT_PID 2>/dev/null; true" INT TERM
wait $SOCAT_PID