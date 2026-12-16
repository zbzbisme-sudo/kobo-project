# Kobo N905B 墨水屏独立终端系统（时钟日历 / iPhone 投屏 / 图库 / 省电锁屏）

本套系统在保留 Kobo 原生 Linux 2.6.35 架构的基础上，接管并阻断原厂 `nickel` GUI 与 `sickd` 更新服务，通过单一静态编译的 C 主控程序（`kobo-gallery`）与 `busybox httpd` 实现完整的墨水屏终端功能。

---

## 一、 核心功能一览

1. **全屏时钟与日历主桌面（`STATE_CLOCK`）**：
   - 默认全屏显示超大号数字时钟（`HH:MM`，每分钟整点自动唤醒刷新，平时 0% CPU 占用）。
   - 显示完整年月日、星期以及当月月历表（当天日期反色高亮）。
   - 顶部状态栏实时显示 WiFi IP 与电池电量百分比。
   - 点击屏幕任意位置弹出 **`TERMINAL MENU`**（1.系统信息 / 2.WiFi投屏 / 3.图库）。

2. **系统信息与无线控制（`STATE_SYSINFO`）**：
   - 查看当前 WiFi 状态、SSID、IP 地址、投屏 URL、MAC 地址、电池电量与充放电状态、图库图片数及运行时间。
   - 支持点击 `[WIFI RETRY]` 一键重连 WiFi / iPhone 个人热点并拉起投屏服务。

3. **iPhone 直连投屏与屏上收藏（`STATE_CAST`）**：
   - 手机浏览器打开 `http://<Kobo-IP>:8080`，前端支持 **90° 旋转**、**16级灰阶 Floyd-Steinberg 抖动**、**裁剪填满**。
   - **区分临时投屏与图库收藏**：
     - 默认投屏仅写入内存盘 `/tmp/kobo-web-upload.raw`，不占 SD 卡空间，退出即清理。
     - 投屏显示时，**轻触 Kobo 屏幕**即可呼出底部操作栏：点击 **`[SAVE FAV]`** 即可将该临时投屏永久收藏进图库（`/mnt/onboard/gallery/`），或点击 **`[SET LOCK]`** 收藏并直接设为锁屏壁纸。

4. **本机图库管理（`STATE_GALLERY`）**：
   - **12 宫格缩略图模式**：支持上下翻页、点击缩略图放大预览、一键返回桌面。
   - **单张大图模式**：点击屏幕左右半区切换上/下一张，底部支持 `[SET LOCK]`（设为锁屏壁纸）、`[DELETE]`（删除图片）、`[GRID]`（返回网格）。

5. **物理按键与深度省电锁屏（`STATE_LOCK`）**：
   - **正面 Home 实体键**：全局一键返回时钟日历主桌面。
   - **顶部电源滑块**：
     - **锁屏**：拨动一下，全屏无遮挡刷入你设定的图库锁屏壁纸，同时自动关闭后台 `httpd` 与 `wlan0` 无线网卡射频，主程序进入无限休眠（0 功耗保持画面）。
     - **唤醒**：再次拨动电源滑块，自动重新拉起 WiFi 与投屏服务，并回到主桌面。

---

## 二、 编译与部署步骤

### 1. 在 Linux 上编译主控程序
在 `kobo-gallery/` 目录下执行：
```sh
cd kobo-gallery
make
```
生成的静态二进制文件为 `kobo-gallery`（拷贝至 Kobo 的 `/mnt/onboard/.adds/kobo-dashboard-web/bin/kobo-gallery`）。

### 2. 部署文件结构到 Kobo
在 Kobo 上创建目录并将文件放入对应位置：
```sh
mkdir -p /mnt/onboard/.adds/kobo-dashboard-web/bin
mkdir -p /mnt/onboard/.adds/kobo-dashboard-web/www/cgi-bin
mkdir -p /mnt/onboard/gallery
```
目录结构如下：
```text
/mnt/onboard/.adds/kobo-dashboard-web/
├── bin/
│   └── kobo-gallery              # 编译好的主控程序二进制
├── kobo-boot.sh                  # 开机自启、杀除原厂 nickel/sickd 与进程保活脚本
├── kobo-wifi.sh                  # WiFi/热点连接与锁屏断网省电脚本
├── kobo-dashboard-httpd.sh       # busybox httpd 启动脚本
├── kobo-gallery-launch.sh        # 手动拉起主控脚本
├── wpa_supplicant.conf           # (可选) 配置 iPhone 热点与家庭 WiFi 双优先级
└── www/
    ├── index.html
    ├── app.js
    ├── style.css
    └── cgi-bin/
        ├── display.cgi
        └── gallery.cgi
```

### 3. 配置 iPhone 个人热点自适应（脱离局域网投屏）
将 `wpa_supplicant.conf.example` 复制为 `/mnt/onboard/.adds/kobo-dashboard-web/wpa_supplicant.conf`，填入你的 **iPhone 热点名称/密码（优先级 10）** 和 **家里 WiFi 名称/密码（优先级 5）**。外出时打开 iPhone 个人热点，在 Kobo 系统信息页点一下 `WIFI RETRY`（或重开锁屏），即可连入 iPhone 热点直传。

### 4. 挂载开机自启与救援模式（Failsafe）
在 Kobo 的 `/etc/init.d/ssh`（或 `/etc/init.d/rcS`）末尾加入一行：
```sh
/mnt/onboard/.adds/kobo-dashboard-web/kobo-boot.sh &
```
- **安全救援开关**：如果任何时候想临时恢复原厂 Kobo 桌面，只需在 SD 卡根目录（`/mnt/onboard/`）新建一个空文件 `RESCUE`，重启后 `kobo-boot.sh` 会自动跳过接管。
