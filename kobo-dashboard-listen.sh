#!/bin/sh
# Kobo N905B 仪表盘常驻监听服务
# 在 5555 端口等待 Mac 端推送 raw565 图像数据，收到一份就显示一份
#
# 部署方式：
#   1. telnet 上设备后，将本文件放到 /mnt/onboard/.adds/kobo-dashboard-listen.sh
#      （或者你已有的自定义脚本目录）
#   2. chmod +x kobo-dashboard-listen.sh
#   3. 手动测试： ./kobo-dashboard-listen.sh &
#   4. 确认工作后，仿照你之前在 /etc/init.d/ssh 里挂 inetd 的方式，
#      在开机脚本末尾加一行把它拉起来：
#      /path/to/kobo-dashboard-listen.sh &
#
# 依赖：busybox nc（先用 `which nc` 确认设备上有）

PORT=5555
TMPFILE=/tmp/kobo_dashboard_fb.raw
LASTFILE=/tmp/kobo_dashboard_last.raw
PICKEL=/usr/local/Kobo/pickel
LOGFILE=/tmp/kobo-dashboard.log
MAX_LOG_SIZE=51200  # 50KB 上限，/tmp 通常是内存盘，日志不能无限涨
REFRESH_INTERVAL=3  # 每隔几秒把最后一张图重新推一次，防止 Nickel GUI 抢画面

log() {
    echo "$1" >> "$LOGFILE"
}

log "[kobo-dashboard] listening on :${PORT}"

# 后台常驻的定时重绘循环，跟下面的主监听循环并行跑
# 只在 LASTFILE 存在（也就是已经成功显示过至少一张图）之后才开始生效
(
    while true; do
        sleep "$REFRESH_INTERVAL"
        if [ -f "$LASTFILE" ]; then
            PLATFORM=mx50-ntx "$PICKEL" showpic 1 < "$LASTFILE"
        fi
    done
) &
log "[kobo-dashboard] refresh loop started, interval=${REFRESH_INTERVAL}s"

while true; do
    # 每轮先检查日志大小，超了就清空重来，防止长期运行把内存占满
    LOGSIZE=$(wc -c < "$LOGFILE" 2>/dev/null)
    if [ -n "$LOGSIZE" ] && [ "$LOGSIZE" -gt "$MAX_LOG_SIZE" ]; then
        : > "$LOGFILE"
    fi

    # busybox nc 一次 -l 只接受一个连接，收完退出，所以用 while 循环重新监听
    nc -l -p "$PORT" > "$TMPFILE"

    # 简单校验：文件大小必须等于 600*800*2 字节（RGB565），防止半截数据搞花屏
    SIZE=$(wc -c < "$TMPFILE" 2>/dev/null)
    EXPECTED=960000

    if [ "$SIZE" = "$EXPECTED" ]; then
        PLATFORM=mx50-ntx "$PICKEL" showpic 1 < "$TMPFILE"
        cp "$TMPFILE" "$LASTFILE"  # 缓存这次的画面，供后台重绘循环复用
        log "[kobo-dashboard] displayed $(date)"
    else
        log "[kobo-dashboard] bad payload size=$SIZE expected=$EXPECTED, skipped"
    fi
done
