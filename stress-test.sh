#!/usr/bin/env bash
###############################################################################
# stress-test.sh - 系统压测脚本（CPU + 内存）
#
# 功能：
#   1. CPU 压测：按指定核数/百分比制造计算密集型负载，采样实时 CPU 使用率
#   2. 内存压测：按指定大小分配并写入内存，监控系统内存占用增长
#   3. 组合模式：CPU 与内存同时压测，采集系统级指标
#   4. 输出：中文运行日志 + 实时采样 + 压测结果汇总表
#
# 用法：
#   bash stress-test.sh --cpu 100 --time 30          # CPU 压测（100%×全部核,30秒）
#   bash stress-test.sh --mem 2048 --time 30         # 内存压测（分配2GB,30秒）
#   bash stress-test.sh --cpu 50 --mem 1024 --time 60  # CPU 50% + 内存1GB,60秒
#   bash stress-test.sh --cpu-n 4 --time 10          # CPU 压测（占4个核）
#
# 参数：
#   --cpu PCT       CPU 目标利用率百分比（0-100，默认按全部核打满）
#   --cpu-n N       用 N 个进程占用 N 个 CPU 核（优先于 --cpu）
#   --mem SIZE      内存压测大小（MB，默认 0=不压内存）
#   --time T        压测持续时间（秒，默认 30）
#   --sample I      采样间隔（秒，默认 1）
#   --no-report     不输出最终汇总表（仅实时日志）
#   -h/--help       帮助
###############################################################################

set -euo pipefail

# ----------------------------------------------------------------------------
# 参数解析
# ----------------------------------------------------------------------------
CPU_PCT=100            # CPU 目标利用率（%）
CPU_N="auto"           # CPU 占用核数（auto=全部核）
MEM_MB=0               # 内存压测大小（MB），0 表示不压内存
DURATION=30            # 压测时长（秒）
SAMPLE=1               # 采样间隔（秒）
REPORT=1               # 是否输出汇总表

usage() {
    sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//'
    exit 0
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --cpu)    CPU_PCT="$2"; shift 2 ;;
        --cpu-n)  CPU_N="$2";   shift 2 ;;
        --mem)    MEM_MB="$2";  shift 2 ;;
        --time)   DURATION="$2"; shift 2 ;;
        --sample) SAMPLE="$2";  shift 2 ;;
        --no-report) REPORT=0; shift ;;
        -h|--help) usage ;;
        *) echo "[错误] 未知参数: $1"; usage ;;
    esac
done

NCORES="$(nproc)"
if [[ "$CPU_N" == "auto" ]]; then CPU_N="$NCORES"; fi
if (( CPU_N > NCORES )); then CPU_N="$NCORES"; fi
if (( CPU_PCT < 1 || CPU_PCT > 100 )); then CPU_PCT=100; fi

# 内存压测换算：MB -> 字节
MEM_BYTES=$(( MEM_MB * 1024 * 1024 ))

echo "============================================================"
echo " 系统压测脚本（CPU + 内存）"
echo "============================================================"
echo " CPU 核数        : $NCORES"
echo " CPU 压测核数    : $CPU_N"
echo " CPU 目标利用率  : ${CPU_PCT}%"
echo " 内存压测大小    : ${MEM_MB} MB"
echo " 压测时长        : ${DURATION} 秒"
echo " 采样间隔        : ${SAMPLE} 秒"
echo "------------------------------------------------------------"

# ----------------------------------------------------------------------------
# 工具函数：读取 /proc/stat 的 CPU 时间（总 idle 等）
# 格式：cpu user nice system idle iowait irq softirq steal guest guest_nice
# ----------------------------------------------------------------------------
read_cpu() {
    local line
    read -r _ us ni sy id io irq si st _ < /proc/stat
    echo "$us $ni $sy $id $io $irq $si $st"
}

# 计算两次采样间的 CPU 利用率（%）
cpu_usage() {
    # $1 $2 为两个 read_cpu 结果字符串（8 个字段）
    local a=($1) b=($2)
    local pre_idle=$(( a[3] + a[4] ))
    local cur_idle=$(( b[3] + b[4] ))
    local pre_total=0 cur_total=0 i
    for i in 0 1 2 3 4 5 6 7; do
        pre_total=$(( pre_total + a[i] ))
        cur_total=$(( cur_total + b[i] ))
    done
    local dt_idle=$(( cur_idle - pre_idle ))
    local dt_total=$(( cur_total - pre_total ))
    if (( dt_total <= 0 )); then echo "0"; else
        awk -v d="$(( dt_total - dt_idle ))" -v t="$dt_total" 'BEGIN{ printf "%.1f", d*100.0/t }'
    fi
}

# 内存占用（%），取自 /proc/meminfo
mem_usage_pct() {
    awk '/MemTotal:/{t=$2} /MemAvailable:/{a=$2} END{ if(t>0) printf "%.1f", (t-a)*100.0/t }' /proc/meminfo
}

mem_used_mb() {
    awk '/MemTotal:/{t=$2} /MemAvailable:/{a=$2} END{ printf "%.1f", (t-a)/1024 }' /proc/meminfo
}

# ----------------------------------------------------------------------------
# 启动 CPU 压测负载
# ----------------------------------------------------------------------------
CPU_PIDS=()
start_cpu() {
    # 每个核启动一个纯计算进程。为达到目标利用率，用 yes>/dev/null 或 sleep 控制。
    # 简单策略：对每个核，按 CPU_PCT 决定在该核上持续计算的占空比。
    local i
    for (( i=0; i<CPU_N; i++ )); do
        # 后台计算进程：占用该核 CPU_PCT% 的占空比（通过 yes>/dev/null 与 sleep 交替）
        (
            while true; do
                yes > /dev/null 2>&1 &
                local ypid=$!
                # 占空比：yes 运行 cpu_pct 毫秒
                sleep "$(awk -v p="$CPU_PCT" 'BEGIN{printf "%.3f", p/100.0}')"
                kill "$ypid" 2>/dev/null
                wait "$ypid" 2>/dev/null
                # 空闲 (100-cpu_pct)%
                sleep "$(awk -v p="$CPU_PCT" 'BEGIN{printf "%.3f", (100-p)/100.0}')"
            done
        ) &
        CPU_PIDS+=("$!")
    done
    echo "[中文日志][CPU] 已启动 ${#CPU_PIDS[@]} 个 CPU 压测进程（目标 ${CPU_PCT}%）"
}

stop_cpu() {
    local p
    for p in "${CPU_PIDS[@]}"; do
        kill "$p" 2>/dev/null || true
    done
    # 清理残留的 yes 进程
    pkill -f 'yes > /dev/null' 2>/dev/null || true
    CPU_PIDS=()
    echo "[中文日志][CPU] 已停止 CPU 压测"
}

# ----------------------------------------------------------------------------
# 启动内存压测负载
# ----------------------------------------------------------------------------
MEM_PID=""
start_mem() {
    if (( MEM_MB > 0 )); then
        # 用 python3 分配并写入指定大小内存，保持占用
        python3 - "$MEM_BYTES" <<'PYEOF' &
import sys, time
size = int(sys.argv[1])
# 分块分配并写入，避免一次性超大分配失败
block = 64 * 1024 * 1024  # 64MB
bufs = []
remaining = size
while remaining > 0:
    n = min(block, remaining)
    b = bytearray(n)
    # 写入以真实占用物理内存
    for i in range(0, n, 65536):
        b[i] = 1
    bufs.append(b)
    remaining -= n
# 保持占用
while True:
    time.sleep(10)
PYEOF
        MEM_PID=$!
        echo "[中文日志][内存] 已启动内存压测进程，目标占用 ${MEM_MB} MB (pid=$MEM_PID)"
    fi
}

stop_mem() {
    if [[ -n "$MEM_PID" ]]; then
        kill "$MEM_PID" 2>/dev/null || true
        echo "[中文日志][内存] 已停止内存压测"
        MEM_PID=""
    fi
}

# ----------------------------------------------------------------------------
# 清理
# ----------------------------------------------------------------------------
cleanup() {
    stop_cpu
    stop_mem
}
trap cleanup EXIT

# ----------------------------------------------------------------------------
# 主流程：启动负载 + 采样 + 汇总
# ----------------------------------------------------------------------------
start_cpu
start_mem

echo "[中文日志][运行] 压测开始，持续 ${DURATION} 秒，每 ${SAMPLE} 秒采样一次..."

# 采样循环
declare -a CPU_SAMPLES=()
declare -a MEM_SAMPLES=()
declare -a TS_SAMPLES=()

prev="$(read_cpu)"
# 预采样一次让差值有效
sleep 0.1
cur="$(read_cpu)"
prev="$cur"

T0="$(date +%s)"
while :; do
    now="$(date +%s)"
    elapsed=$(( now - T0 ))
    if (( elapsed >= DURATION )); then break; fi

    sleep "$SAMPLE"
    nxt="$(read_cpu)"
    u="$(cpu_usage "$prev" "$nxt")"
    prev="$nxt"

    mu="$(mem_usage_pct)"
    mb="$(mem_used_mb)"

    CPU_SAMPLES+=("$u")
    MEM_SAMPLES+=("$mu")
    TS_SAMPLES+=("$elapsed")

    printf "[中文日志][采样] t=%3ds  CPU利用率=%6s%%  内存占用=%6s%% (%8s MB)\n" \
        "$elapsed" "$u" "$mu" "$mb"
done

stop_cpu
stop_mem

# ----------------------------------------------------------------------------
# 汇总报告
# ----------------------------------------------------------------------------
echo ""
echo "============================================================"
echo " 压测结果汇总"
echo "============================================================"

# 汇总函数：mean/min/max（awk 计算）
summarize() {
    local arr=("$@")
    printf '%s\n' "${arr[@]}" | awk 'BEGIN{sum=0;n=0;min=1e9;max=-1e9}
        {sum+=$1;n++;if($1<min)min=$1;if($1>max)max=$1}
        END{if(n>0) printf "mean=%.1f min=%.1f max=%.1f", sum/n, min, max; else print "mean=0 min=0 max=0"}'
}

echo ""
echo "【一】CPU 压测结果"
echo "  CPU 压测核数      : $CPU_N（目标 ${CPU_PCT}%）"
echo -n "  实测 CPU 利用率  : "
summarize "${CPU_SAMPLES[@]}"
echo "  （% ，均值/最小/最大）"

if (( MEM_MB > 0 )); then
    echo ""
    echo "【二】内存压测结果"
    echo "  目标占用内存      : ${MEM_MB} MB"
    echo -n "  实测内存占用(%)  : "
    summarize "${MEM_SAMPLES[@]}"
    echo -n "  实测已用内存(MB) : "
    # 展示最后一次采样
    printf "末次=%.1f MB\n" "${MEM_SAMPLES[-1]:-0}" 2>/dev/null || echo "N/A"
fi

if (( REPORT )); then
    echo ""
    echo "【三】采样明细表"
    echo "+-------+------------+-------------+"
    echo "| 时刻s | CPU利用率% | 内存占用%   |"
    echo "+-------+------------+-------------+"
    for (( i=0; i<${#TS_SAMPLES[@]}; i++ )); do
        printf "| %5d | %10s | %11s |\n" "${TS_SAMPLES[$i]}" "${CPU_SAMPLES[$i]}" "${MEM_SAMPLES[$i]}"
    done
    echo "+-------+------------+-------------+"
fi

echo ""
echo "[中文日志][完成] 压测结束"
exit 0
