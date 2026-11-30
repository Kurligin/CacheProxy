#!/usr/bin/env bash
# Нагрузочные сценарии П-1, П-3, П-5 (минимальный набор, SRS 3.6) на одной машине Linux.
#
# Прокси запрещает обращения к собственным адресам сервера (FR-2.6), поэтому тестовый целевой
# сервер запускается в отдельном сетевом пространстве имён (network namespace) с адресом
# 10.0.1.2 — для прокси это «другая машина», как на эталонном стенде.
#
# Запуск из корня репозитория (нужны sudo и k6, сборка Release с тестами):
#   cmake --preset release && cmake --build --preset release
#   tests/load/run.sh            # все три сценария
#   tests/load/run.sh p1 p5      # выбранные
# Результаты: $WORK (по умолчанию /tmp/cacheproxy-load): *.txt — вывод k6, summary.txt — итог.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BUILD=${BUILD:-$ROOT/build/release}
WORK=${WORK:-/tmp/cacheproxy-load}
NS=cpload
HOST_IP=10.0.1.1
ORIGIN_IP=10.0.1.2
ORIGIN_PORT=8000
TUNNEL_PORT=8443
PROXY_PORT=3128
SCENARIOS=${*:-p1 p3 p5}

PROXY_BIN=$BUILD/src/cacheproxy
TOOL_BIN=$BUILD/tests/load/load_tool
for f in "$PROXY_BIN" "$TOOL_BIN"; do
    [ -x "$f" ] || { echo "not built: $f (cmake --preset release && cmake --build --preset release)"; exit 1; }
done
command -v k6 >/dev/null || { echo "k6 is not installed (see README, section «Нагрузочное тестирование»)"; exit 1; }

mkdir -p "$WORK"
: > "$WORK/summary.txt"
say() { echo "$*" | tee -a "$WORK/summary.txt"; }

# ------------------------------------------------------------------ стенд
setup_netns() {
    if ! ip netns list | grep -qw "$NS"; then
        sudo ip netns add "$NS"
        sudo ip link add cpl-host type veth peer name cpl-origin
        sudo ip link set cpl-origin netns "$NS"
        sudo ip addr add "$HOST_IP/24" dev cpl-host
        sudo ip link set cpl-host up
        sudo ip netns exec "$NS" ip addr add "$ORIGIN_IP/24" dev cpl-origin
        sudo ip netns exec "$NS" ip link set cpl-origin up
        sudo ip netns exec "$NS" ip link set lo up
    fi
}

ORIGIN_PID=""
PROXY_PID=""
start_origin() {
    sudo ip netns exec "$NS" sudo -u "$USER" bash -c \
        "ulimit -n 65536; exec '$TOOL_BIN' origin --listen $ORIGIN_IP --port $ORIGIN_PORT --tunnel-port $TUNNEL_PORT" \
        >"$WORK/origin.log" 2>&1 &
    ORIGIN_PID=$!
    for _ in $(seq 50); do
        curl -s -o /dev/null "http://$ORIGIN_IP:$ORIGIN_PORT/__stats" && return 0
        sleep 0.1
    done
    echo "origin did not start:"; cat "$WORK/origin.log"; exit 1
}

origin_requests() {
    curl -s "http://$ORIGIN_IP:$ORIGIN_PORT/__stats" | sed -E 's/.*"requests":([0-9]+).*/\1/'
}

# Прокси с параметрами по умолчанию, кроме client_allow и block_private_dest (как на стенде).
start_proxy() {
    : > "$WORK/blacklist.txt"
    cat > "$WORK/proxy.conf" <<EOF
listen_address     = 127.0.0.1
listen_port        = $PROXY_PORT
client_allow       = 127.0.0.0/8
block_private_dest = false
connect_ports      = $TUNNEL_PORT
filter_rules       = $WORK/blacklist.txt
access_log         = $WORK/access.log
error_log          = $WORK/error.log
EOF
    rm -f "$WORK/access.log" "$WORK/error.log"
    (ulimit -n 16384; exec "$PROXY_BIN" -c "$WORK/proxy.conf") >"$WORK/proxy.stderr" 2>&1 &
    PROXY_PID=$!
    for _ in $(seq 50); do
        # Только соединение, без данных: иначе в журнале прокси появится ошибка 400.
        (: > "/dev/tcp/127.0.0.1/$PROXY_PORT") 2>/dev/null && return 0
        sleep 0.1
    done
    echo "proxy did not start:"; cat "$WORK/proxy.stderr"; exit 1
}

stop_proxy() {
    if [ -n "$PROXY_PID" ]; then
        kill -TERM "$PROXY_PID" 2>/dev/null || true
        wait "$PROXY_PID" 2>/dev/null || true
        PROXY_PID=""
    fi
}

proxy_peak_rss_mb() {
    awk '/VmHWM/ {printf "%.0f", $2/1024}' "/proc/$PROXY_PID/status"
}

cleanup() {
    stop_proxy
    [ -n "$ORIGIN_PID" ] && sudo pkill -f "load_tool origin --listen $ORIGIN_IP" 2>/dev/null || true
    sudo ip netns del "$NS" 2>/dev/null || true
    sudo ip link del cpl-host 2>/dev/null || true
}
trap cleanup EXIT

k6run() {  # k6run <имя> <скрипт> [k6-аргументы]
    local name=$1 script=$2
    shift 2
    set +e
    HTTP_PROXY="http://127.0.0.1:$PROXY_PORT" ORIGIN="http://$ORIGIN_IP:$ORIGIN_PORT" \
        k6 run --quiet --summary-export "$WORK/$name.json" "$@" "$ROOT/tests/load/k6/$script" \
        >"$WORK/$name.txt" 2>&1
    local rc=$?
    set -e
    return $rc
}

verdict() { [ "$1" -eq 0 ] && echo "PASSED" || echo "FAILED"; }

# Значения метрики из итогов k6 (--summary-export): metric <сценарий> <имя метрики>.
metric() {
    python3 - "$WORK/$1.json" "$2" <<'PY'
import json, sys
metrics = json.load(open(sys.argv[1]))["metrics"]
m = metrics.get(sys.argv[2])
if m is None:
    print(sys.argv[2] + ": n/a")
    sys.exit()
keys = [k for k in ("avg", "p(50)", "p(95)", "p(99)", "max", "count", "rate", "value") if k in m]
fmt = lambda v: f"{v:.2f}" if isinstance(v, float) else str(v)
print(sys.argv[2] + ": " + ", ".join(f"{k}={fmt(m[k])}" for k in keys))
PY
}

# ------------------------------------------------------------------ сценарии
p1() {
    say "== П-1: 500 запросов/с к 100 ресурсам в кеше, задержка сервера 50 мс (NFR-1, BR-2)"
    start_proxy
    local rc=0
    k6run p1 p1.js || rc=$?
    say "   $(metric p1 'http_req_duration{phase:measure}')"
    say "   $(metric p1 'http_req_failed{phase:measure}')"
    say "   $(metric p1 http_reqs)"
    say "   peak RSS of proxy: $(proxy_peak_rss_mb) MB"
    say "   П-1: $(verdict $rc) (критерий: ошибок нет, p95 ≤ 10 мс)"
    stop_proxy
}

p3() {
    say "== П-3: 900 туннелей CONNECT + нагрузка П-1 (NFR-3, BR-5)"
    start_proxy
    "$TOOL_BIN" tunnels --proxy "127.0.0.1:$PROXY_PORT" --target "$ORIGIN_IP:$TUNNEL_PORT" \
        --count 900 --interval 50 --duration 100 >"$WORK/tunnels.txt" 2>&1 &
    local tunnels_pid=$!
    for _ in $(seq 300); do
        grep -q "established" "$WORK/tunnels.txt" && break
        sleep 0.1
    done
    local rc=0
    k6run p3 p1.js || rc=$?
    local trc=0
    wait "$tunnels_pid" || trc=$?
    say "   $(grep established "$WORK/tunnels.txt")"
    say "   $(grep 'alive at end' "$WORK/tunnels.txt")"
    say "   $(metric p3 'http_req_duration{phase:measure}')"
    say "   $(metric p3 'http_req_failed{phase:measure}')"
    say "   503 in proxy error log: $(grep -c ' 503 ' "$WORK/error.log" || true)"
    say "   peak RSS of proxy: $(proxy_peak_rss_mb) MB"
    say "   П-3: $(verdict $((rc + trc))) (критерий: все туннели установлены, 503 нет, критерии П-1)"
    stop_proxy
}

p5() {
    say "== П-5: пустой кеш, 1000 ресурсов × 10 запросов, 100 пользователей (BR-1)"
    start_proxy
    local before after rc=0
    before=$(origin_requests)
    k6run p5 p5.js || rc=$?
    after=$(origin_requests)
    local fetched=$((after - before))
    say "   $(metric p5 cache_hits)"
    say "   requests to origin: $fetched of 10000 ($((fetched * 100 / 10000)) % of traffic, ≤ 15 %)"
    [ "$fetched" -le 1500 ] || rc=1
    say "   П-5: $(verdict $rc) (критерий: доля попаданий ≥ 85 %, трафик от сервера ≤ 15 %)"
    stop_proxy
}

setup_netns
start_origin
say "CacheProxy load scenarios — $(date -Is), $(nproc) CPU, $(awk '/MemTotal/ {printf "%.1f GB", $2/1048576}' /proc/meminfo)"
say "proxy: $("$PROXY_BIN" --version); k6: $(k6 version | head -1)"
say "NOTE: генератор, прокси и сервер на одной машине — не эталонный стенд SRS 3.6, результаты ориентировочные."
for s in $SCENARIOS; do
    "$s"
done
echo "results: $WORK"
