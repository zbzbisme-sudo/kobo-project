# Kobo N905B 半智能墨水屏终端 — 完整开发日志与维护手册

> **最后更新**：2026-12-25  
> **备份路径**：`OneDrive/开发备份/Kobo project`  
> **实机地址**：`192.168.0.223`（部署目录 `/mnt/onboard/.adds/kobo-dashboard-web`）

---

## 一、 硬件与系统基线

* **型号与平台**：Kobo Touch N905B（固件 4.38.23684，`mx50-ntx`，FBInk 设备 ID `320` / `Trilogy @ Mark 4`）
* **处理器 / 内存**：i.MX508（ARMv7 Cortex-A8 单核 800MHz，支持 VFPv3/NEON），256MB DDR2 RAM
* **内核**：Linux 2.6.35.3（无 Linux 3.17+ 的 `getrandom()` 系统调用）
* **显示**：6.0 英寸 E-Ink Pearl，物理竖屏 **600×800**，16 级灰阶，驱动 `/dev/fb0`（`mxc_epdc_fb`，16bpp RGB565，行步长 `stride=1216`，竖屏 `rotate=3`）
* **输入**：
  * `/dev/input/event0`：正面 Home 键（`KEY_HOME=102`）+ 顶部电源滑块（`KEY_POWER=116`）
  * `/dev/input/event1`：Neonode zForce 红外触控
* **网络与外设**：板载 SDIO Wi-Fi（接口名 **`eth0`**，驱动位于 `/drivers/mx50-ntx/wifi/`）；无蓝牙 / 音频 / 背光
* **电源与存储**：MC13892 PMIC（`/sys/class/power_supply/mc13892_bat/`）；已将内置可拔插 MicroSD 从 2GB 扩容至 **16GB**（`mmcblk0p1` rootfs 256M、`mmcblk0p2` recovery 256M、`mmcblk0p3` FAT32 `/mnt/onboard` 14.0G，剩余约 13.7G）

---

## 二、 完整开发演进历程

### 阶段 1：早期探索与 v1 独立终端（2026-08 ~ 2026-10）
1. **远程接入**：原厂静态 `sshd` 依赖现代 `getrandom()`，在 2.6.35 内核报 `PRNG is not seeded`。初期改用 `/etc/init.d/ssh` 拉起 `inetd` + `telnetd -i -l /bin/login`（23 端口，root/root）建立恢复通道。
2. **系统选型与存储扩容**：评估主线 Linux / Alpine 后决定保留原厂 2.6.35 内核与 `mxc_epdc_fb` 波形驱动；通过 `dd` 完整克隆（含前 10MB 裸扇区 U-Boot）并拉满 `onboard` 分区，完成 2GB → 16GB 扩容。
3. **v1 主控成型**：验证 `pickel showpic 1` 刷屏链路（600×800 RGB565 小端 960,000 字节）后，编写纯 C 主控 `kobo-gallery` + `busybox httpd`（8080 端口），将图像旋转、16 级 Floyd-Steinberg 抖动前置到 iPhone `<canvas>`，实现时钟日历、无线投屏、12 宫格图库与物理锁屏。

---

### 阶段 2：底层底座全面升级 — FBInk + musl HTTPS + Dropbear SSH（2026-12-03）
为突破“只能 `pickel` 全屏黑闪、无法显示中文、无法自主 HTTPS 联网、明文 Telnet”四大瓶颈，全面升级用户态底座：
* **交叉编译链切换为 `zig cc` + `musl`**：
  * 在 macOS 上直接通过 `zig cc -target arm-linux-musleabihf -mcpu=cortex_a8 -static` 静态编译 ARMv7 程序，彻底消除老内核 `getrandom()` 崩溃与 FAT32 32 位 `EOVERFLOW` 问题（`opendir/readdir/stat` 直接原生可用）。
* **接入 `FBInk`（`libfbink.a` + `fbink` CLI）**：
  * 取代 `pickel`，直接 `mmap("/dev/fb0")` 驱动 `mxc_epdc_fb`，实现：
    * **局部无闪烁刷新**：分钟跳动走 `WFM_DU`、UI 切换走 `WFM_AUTO`（累计 8 次自动全刷消残影）、大图与锁屏走 `WFM_GC16` + `fbink_wait_for_complete`；
    * **原生中文矢量渲染**：引入开源黑体 `wqy-microhei.ttc`（4.9 MB），借助 `fbink_print_ot()` + `compute_only` 边界测量实现像素级水平/垂直居中与 1px 合成粗体。
* **独立 HTTPS 与安全 SSH**：
  * 静态编译 **`curl 8.11.1 + mbedTLS 3.6.2`**（配 Mozilla `cacert.pem`，实测严格 TLS 1.2/1.3 证书校验通过）；
  * 静态编译 **`Dropbear` 多合一二进制**（`dropbear` / `dbclient` / `dropbearkey` / `scp`，590 KB），持久化 Ed25519 主机密钥，经 `kobo-dashboard-httpd.sh` 开机自动拉起 `kobo-ssh.sh`（22 端口，root 空密码 `-B`，同时保留 Telnet 作救援兜底）。
  * 对应编译脚本均已归档至 `tools/build_fbink.sh`、`tools/build_https.sh`、`tools/build_dropbear.sh`。

---

### 阶段 3：半智能桌面终端与 Web 控制台重构（2026-12-03 ~ 12-04）
* **三段式极简桌面（`STATE_CLOCK`，600×800）**：
  * **状态栏**（`y=0..46`）：左侧 Wi-Fi IP / 离线状态，右侧电量百分比。
  * **上段主视觉**（`y=48..264`）：左侧超大时钟（`176px` 自适应）+ 日期星期；`x=374` 竖线分隔；右侧今日大矢量天气图标/温度 + 明日小天气预报。
  * **中段区域**（`y=266..484`）：左侧极简「今日事项」（4px 竖条 + 无黑框列表）；`x=374` 竖线分隔；右侧圆角卡片「Z B的地球ONLINE」。
  * **下段月历**（`y=486..784`）：粗体周一至周日（`一 二 三 四 五 六 日`）月历，当日反白圆角高亮，周末浅灰区分。
* **物理按键与触控交互**：
  * 主页按正面 **Home 实体键** 弹出导航菜单（`STATE_MENU`）；在菜单或任意子页再按 Home 键一键返回桌面。
  * 主页轻触右侧天气区域（`x>=374, y=48..264`）进入 **24 小时天气详情页**（`STATE_WEATHER`）。
  * 顶部电源滑块：一键刷入锁屏壁纸并关闭 `httpd` / Wi-Fi 射频省电；再次拨动唤醒恢复。
* **定时自动同步（`kobo-sync.sh`）**：
  * **对时每 24 小时一次**：优先 `ntpd`，失败自动降级解析 HTTPS `Date` 响应头校时并写 `hwclock`。
  * **天气每 3 小时一次**：自动 IP 定位（`ipwho.is`，支持 `$BASE/weather.conf` 手动指定 `LAT/LON/CITY`）+ Open-Meteo HTTPS 拉取 **48 小时逐小时预报**（温度、降水概率、WMO 天气码），持久化缓存后发 `SIGHUP` 局部无闪刷新。
* **三标签 Web 控制台（`http://<Kobo-IP>:8080`）**：
  * 顶部实时设备状态条（`status.cgi` 返回电量、天气、图库数、规则数、服务状态）；
  * **`重复事项`**：支持 **每周多选（一~日 + 工作日/周末/每天预设）** 与 **每月多选（1~31 日）**，存为 `$BASE/schedule.tsv`（C 端 32 位位掩码匹配），增删后经 `SIGHUP` 秒级同步到主页；
  * **`照片投屏`**：支持 90° 旋转、16 级灰阶抖动、裁剪填满、临时投屏 / 收藏图库 / 设锁屏；
  * **`设备管理`**：一键更新天气、同步手机时间、唤醒主桌面、定时锁屏/唤醒配置、iPhone 局域网在场检测配置。

---

### 阶段 4：智能电源与双向在场自动化（2026-12-04）
* **定时自动锁屏 / 唤醒**：
  * 默认夜间 `00:00` 自动锁屏断网省电、`06:30` 自动唤醒恢复桌面（可在 Web 控制台「设备管理」自定义时间与开关，配置存为 `$BASE/automation.conf`）。
* **iPhone 局域网双向在场检测（`kobo-presence.sh` + `automation.cgi`）**：
  * **统一检测周期**：支持 `1 / 10 / 60` 分钟三档（整点对齐，如 `:00 / :10 / :20`），避免多套定时重合。
  * **亮屏离家自动锁屏**：处于主桌面时按周期探测 iPhone（默认 `192.168.0.209`，ICMP + ARP 确认），确认离线则自动锁屏省电（手动唤醒后有 50 秒保护窗口防止刚开屏就被锁）。
  * **锁屏回家自动唤醒**：处于锁屏且不在夜间睡眠时段时，短暂拉起 Wi-Fi 探测 iPhone，检测到在线即自动唤醒亮屏。

---

### 阶段 5：逐小时天气详情、死机根因修复与地球 ONLINE 计时（2026-12-04 ~ 12-07）
1. **24 小时天气详情页（`STATE_WEATHER`）**：
   * 点击主屏右侧天气区域弹出上下双卡片：上半部分为 **今日 00–24h** 温度折线图 + 降水概率柱状图，下半部分为 **明日 00–24h** 同款图表；点击任意位置或按 Home 键返回主屏。
2. **热重启偶发“设备卡死”根因彻底修复**：
   * **根因**：`kobo-gallery` 打开 `/dev/fb0` 与 `/dev/input/event0..1`（并加 `EVIOCGRAB` 独占锁）时未设置 `O_CLOEXEC`，导致 `system()` 派生的子守护进程（如 `wpa_supplicant`、`busybox httpd`）继承了输入设备句柄；主控重启后新进程无法再获取触控/按键事件，表现为设备“卡死”。
   * **修复**：对 `/dev/fb0` 及所有 `/dev/input/event*` 统一加 `O_CLOEXEC` / `FD_CLOEXEC`，彻底杜绝句柄泄漏。
3. **「Z B的地球ONLINE」天数统计卡片**：
   * 布置于主屏「今日事项」右侧（与上方时钟/天气竖线 `x=374` 严格对齐），圆角框展示：
     * 标题：`Z B的地球ONLINE`
     * 天数：`第 XXXXX 天`（以农历 `1999.06.28` = 公历 `1999-08-09` 为第 1 天，使用儒略日数 JDN 精确计算，自动处理所有闰年且不受时区影响，每天 `00:00` 跨日自动加 1）
     * 副标：`农历 1999.06.28`

---

## 三、 核心踩坑与避坑速查

| # | 问题现象 | 根因 | 终极解法 |
| :-: | :--- | :--- | :--- |
| 1 | 杀 `nickel` 30~60s 自动重启；改 `-STOP` 冻结则实体键失灵 | `nickel` 独占 `event0`（`EVIOCGRAB`），冻结不释放 fd；强杀 `-9` 看门狗 `sickel` 导致 `/dev/watchdog` 超时重启 | 先 `killall -TERM sickel fickel strickel hindenburg nickel` 让 `sickel` 关狗，等 400ms 再 `-9` 兜底并向 `/dev/watchdog` 写 `'V'` |
| 2 | 热重启 `kobo-gallery` 后触控与按键完全无响应（看似卡死） | 打开 `/dev/input/event*` 加 `EVIOCGRAB` 未设 `O_CLOEXEC`，子进程 `wpa_supplicant` / `httpd` 继承了句柄 | 对 `/dev/fb0` 和所有 `/dev/input/event*` 强制加 `O_CLOEXEC` / `FD_CLOEXEC` |
| 3 | 冷启动重启后布局乱、汉字全变空白 | 重启初期 `/dev/fb0` 为 **8bpp / 启动旋转态**，旧逻辑检测非 16bpp 即放弃 FBInk 退回 5×7 点阵 | `init_fbink()` 主动调用 `fbink_set_fb_info(fbfd, canonical_to_native(0), 16, 0, ...)` 强制切回 16bpp 600×800 竖屏 |
| 4 | 传 Kobo 自带字体给 FBInk 段错误 | `/usr/local/Trolltech/.../fonts/` 字体经厂商加密混淆 | 使用未混淆开源字体 `wqy-microhei.ttc` 存于 `$BASE/fonts/` |
| 5 | N905B 局部刷新花屏或 EPDC 异常 | Mark 4 老硬件不支持 `WFM_GL16` | 仅使用 `WFM_DU`（快刷）、`WFM_AUTO`（UI 局部）、`WFM_GC16`（大图/清残影） |
| 6 | 分钟跳动时把右侧天气文字刷没了 | 离屏 `frame` 不含 FBInk 矢量文字，局部刷整行宽 `W` 时白底覆盖了 `/dev/fb0` 文字 | `render_clock_tick()` 同步重绘同区域的天气图标与文字（`WFM_DU` 未变动像素不闪烁） |
| 7 | 按钮/居中文字偏移或超大字号被裁切 | `ot.is_centered` 在盒边距下不居中；`margins.bottom` 过小会触发 `ENOSPC` | 统一用 `compute_only` 测出真实 `fit.bbox`，手动算居中/右对齐偏移并置 `margins.bottom = 0` |
| 8 | 锁屏关不掉 `httpd` 且日志刷满 `Address already in use` | `busybox httpd` 不加 `-f` 会二次 fork，`$!` 存的是已退出父进程 PID | 启动命令必须加 `-f`：`busybox httpd -f -p 8080 -h ... </dev/null &` |
| 9 | 网页对时返回 `invalid timestamp` | `encodeURIComponent` 把 `:` 编成 `%3A`，CGI 正则未解码 | CGI 内先用 `busybox httpd -d "$QUERY_STRING"` 解码 |
| 10 | 手机 Safari 修改周期后刷新仍显示旧配置 | Safari 强缓存静态 JS 与 GET CGI 响应 | `index.html` 加版本号 `?v=...`，`app.js` 所有请求加 `cache: 'no-store'` + `&_t=Date.now()` |
| 11 | Telnet `base64` 传大文件截断失败 | 串口/TTY 行缓冲在 >32KB 时易溢出 | 改用 `scp` 或裸 TCP `busybox nc -l -p 5557 </dev/null > file` 传输 |
| 12 | Wi-Fi 接口不对 / 误杀系统进程 / FAT32 权限 | N905B 网卡名为 `eth0`；BusyBox 所有命令皆指向 `/bin/busybox`；FAT32 权限位不可靠 | 用 `ioctl` 遍历网卡；严禁 `killall busybox`；二进制拷至 `/tmp` 执行，脚本一律 `/bin/sh` 显式调用 |

---

## 四、 项目文件结构

```text
Kobo project/
├── kobo-n905b-开发日志.md                    # 本文档（完整开发日志与维护手册）
├── kobo_show.py / kobo-dashboard-listen.sh  # 早期 PC TCP 5555 投屏脚本（留档备用）
├── tools/                                   # 开发调试与交叉编译工具集
│   ├── kobo_tool.py                         # Telnet 远程命令辅助库
│   ├── grab_screen.py                       # 远程抓取 /dev/fb0 生成 PNG 实机截图
│   ├── kobo_screen.png                      # 最新主屏实机渲染截图
│   ├── build_fbink.sh                       # libfbink.a + fbink CLI 交叉编译脚本
│   ├── build_https.sh                       # curl + mbedTLS 静态交叉编译脚本
│   └── build_dropbear.sh                    # Dropbear SSH/SCP 静态交叉编译脚本
├── kobo-gallery/
│   ├── Makefile                             # zig cc arm-linux-musleabihf 静态编译脚本
│   ├── kobo-gallery.c                       # 统一主控程序（FBInk + 天气图表 + 事项 + 地球ONLINE + 学习打卡 + 进度追踪 + 图库 + 锁屏）
│   ├── kobo-gallery                         # 最新 ARMv7 静态编译产物
│   └── third_party/fbink/                   # fbink.h 与静态库 libfbink.a
└── kobo-web/
    ├── README.md                            # 部署说明
    ├── kobo-ctl.sh                          # 统一服务管理入口（start-web/start-ssh/start-ui/restart-ui/wake-ui/status）
    ├── kobo-boot.sh                         # 开机接管与保活脚本（调用 kobo-ctl.sh）
    ├── kobo-dashboard-httpd.sh              # /etc/init.d/ssh 启动垫片（转发至 kobo-ctl.sh）
    ├── kobo-ssh.sh                          # Dropbear SSH（22 端口）及 fbink/curl/scp 软链初始化
    ├── kobo-sync.sh                         # 24h 对时 + 3h 天气（单遍 awk 解析）+ 10m iCloud ICS 日历同步
    ├── kobo-presence.sh                     # iPhone 局域网双向在场检测脚本（锁屏 1m 解锁 / 亮屏 10m 锁屏）
    ├── kobo-wifi.sh                         # Wi-Fi / iPhone 热点连接管理
    ├── calendar.conf                        # iCloud 公共日历 ICS 订阅地址
    ├── wpa_supplicant.conf.example          # iPhone 热点 + 家庭 Wi-Fi 双优先级模板
    ├── bin/                                 # ARMv7 musl 静态二进制：kobo-gallery / fbink / curl / dropbearmulti
    ├── etc/cacert.pem                       # Mozilla CA 根证书包
    ├── fonts/wqy-microhei.ttc               # 文泉驿微米黑 + NotoEmoji 黑白矢量合并字体
    └── www/                                 # 8080 端口四标签 Web 控制台（重复事项/进度追踪/照片投屏/设备管理）
        ├── index.html / style.css / app.js
        └── cgi-bin/
            ├── api.cgi                      # 统一 JSON API 入口（status/time/wake/schedule/tracker）
            └── display.cgi                  # 接收 960,000 字节 RGB565 投屏裸流
```

---

## 五、 日常编译、更新与维护速查

### 1. 本地一键编译（macOS / Linux，已装 `zig`）
```bash
cd "/Users/bin/Library/CloudStorage/OneDrive-个人/开发备份/Kobo project/kobo-gallery"
make clean && make
cp kobo-gallery ../kobo-web/bin/kobo-gallery
```

### 2. 通过 SSH / SCP 直接热更新到 Kobo
```bash
# 登录设备（默认 root 空密码）
ssh root@192.168.0.223

# 推送主程序或网页文件
scp kobo-gallery/kobo-gallery root@192.168.0.223:/mnt/onboard/.adds/kobo-dashboard-web/bin/
scp kobo-web/www/index.html kobo-web/www/app.js kobo-web/www/style.css root@192.168.0.223:/mnt/onboard/.adds/kobo-dashboard-web/www/

# 远程热重启主控 UI 与查看状态
ssh root@192.168.0.223 '/bin/sh /mnt/onboard/.adds/kobo-dashboard-web/kobo-ctl.sh restart-ui && /bin/sh /mnt/onboard/.adds/kobo-dashboard-web/kobo-ctl.sh status'
```

### 3. 远程抓取墨水屏实时画面
```bash
python3 "/Users/bin/Library/CloudStorage/OneDrive-个人/开发备份/Kobo project/tools/grab_screen.py"
```

### 4. 自定义天气城市（可选）
默认按 IP 自动定位；如需固定城市，在 Kobo 上创建 `/mnt/onboard/.adds/kobo-dashboard-web/weather.conf`：
```sh
LAT=35.6895
LON=139.6917
CITY="Tokyo"
```

### 5. 救援开关（Failsafe）
如需跳过自研 UI 恢复原厂状态，在 `/mnt/onboard/` 根目录新建空文件 `RESCUE` 并重启即可。

---

## 十、2026-12-26 更新：Sony Xperia Antigravity 额度桥接与极简双环

### 1. 架构方案
- **中继节点**：同局域网常驻 Sony Xperia XZ Premium（`192.168.0.213`，LineageOS 20 / Android 13 ARM64 + Alpine Linux 3.24 chroot）。
- **兼容结论**：Alpine `musl` 安装 `gcompat` 后运行 `linux_arm64` 版 `agy` 缺少 `__lseek`/`__read`/`__open`/`pvalloc` 符号；改用官方原生 `android_arm64` Bionic 构建（`v1.6.4`，`/data/local/agy/antigravity`）。
- **L1 采集守护**：`xperia-bridge/99-agy-kobo.sh`（部署于 `/data/adb/service.d/`），每 10 分钟或收到 `force.req` 触发文件时执行 `HOME=/data/local/agy /data/local/agy/antigravity usage --json` 写入共享目录，并按 PID 文件 `/run/agy-kobo-http.pid` 保活 HTTP 桥接（`oom_score_adj=-500`）。
- **L3 HTTP 桥接**：`xperia-bridge/server.py`（部署于 `/opt/services/agy-kobo/`，监听 `0.0.0.0:8095`），提供 `GET /quota`（支持 `?force=1`，60s 手动冷却、540s 缓存 TTL），解析 `command.data.groups[].buckets[]` 输出 `VALID`、`H5_PCT`、`WK_PCT`、`H5_RESET_TS`、`WK_RESET_TS`、`LABEL`。

### 2. Kobo 端集成
- **同步与配置**：`kobo-web/kobo-sync.sh` 新增 `sync_quota()`、`quota` 与 `periodic`（合并 10 分钟亮屏日历 + 额度同步，避免 `kobo-sync.lock` 冲突）；新增 `kobo-web/quota.conf`（默认 `http://192.168.0.213:8095/quota`）。
- **极简双环 UI**（`kobo-gallery/kobo-gallery.c`）：
  - 顶部状态栏保持两栏（`WiFi IP` + `电量`）；右下角学习卡片下半部（`y=688..770`）替换原副标题为细分割线 + 两个顺时针圆环进度条（`cx=438/526, cy=722, r=24, thick=5`），左环 `5h`、右环 `周`，百分比居中显示。
  - 新增 `draw_ring_marker()`：在 `5h`（`18000s`）与 `周`（`604800s`）两环外沿绘制向内实心黑三角与环内反色细刻度，按 `剩余秒数 / 周期秒数` 自动转动，直观对比额度余量与时间进度。
  - 点击双环区域（`x>=374, y>=688`）触发 `quota force` 局部刷新；点击卡片上半部仍为手动记录学习时长。

### 3. 存储占用快照（2026-12-26）
- Kobo `/mnt/onboard`：`277.8M / 14.0G`（`2%`）；`kobo-dashboard-web` 约 `11.1M`，`/mnt/onboard/gallery` 约 `9.2M`，`/tmp` 约 `4.4M`。
- Xperia `/data`：`14G / 50G`（`28%`）；`/data/local/agy` 约 `279M`，`/opt/services/agy-kobo` 约 `72K`。
