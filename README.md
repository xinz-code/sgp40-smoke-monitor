# SGP40 烟味监测

ESP32-S3（M5StampS3）上的烟味 / VOC 监测固件：每秒采样一次，保留最近 12 小时历史，开 WiFi 热点后用手机浏览器查看曲线并导出 CSV。

## 功能

- 1 Hz 采样 SGP40，一次测量同时得到 VOC Index 和原始信号 SRAW
- SHT31 提供温湿度，开启 SGP40 片内湿度补偿
- 历史数据存裸 flash 分区，环形保存 12 小时（43200 条 × 12 字节）
- WiFi 热点 + 内置 WebServer，不依赖第三方库
- 网页显示 4 条曲线（VOC、SRAW、温度、湿度），支持 1 / 6 / 12 小时切换与 CSV 导出
- 烟味判定要求 VOC 指数连续 60 秒 ≥ 150，过滤呼气等瞬时尖峰

## 硬件

| 器件 | 接口 | I2C 地址 |
|---|---|---|
| SGP40 | I2C | 0x59 |
| SHT31 | I2C | 0x44 |

3.3V 供电，两个传感器接同一条 I2C 总线。Arduino 默认引脚：**SDA = GPIO13，SCL = GPIO15**。接线细节见 [doc/hardware.md](doc/hardware.md)。

## 依赖

- Arduino core：`m5stack:esp32` 3.3.10
- 库：Adafruit SGP40 Sensor、Adafruit SHT31 Library、Adafruit BusIO

## 编译与上传

分区需要 8MB flash + `default_8MB`（APP 3.34MB，数据区 1.5MB），`build.ps1` 已内置该 FQBN。

```powershell
.\build.ps1                         # 只编译
.\build.ps1 -Upload                 # 编译并上传，自动查找串口
.\build.ps1 -Upload -Port COM11     # 指定串口
```

## 使用

1. 手机连接 WiFi 热点 `SGP40-XXXX`，密码 `sgp40pass`
2. 浏览器打开 `http://192.168.4.1`（或 `http://sgp40.local`）
3. 页面底部「导出 CSV」下载全部历史数据

接口说明见 [doc/api.md](doc/api.md)，存储布局见 [doc/storage.md](doc/storage.md)。

## 目录结构

```
sgp40-smoke-monitor.ino   主程序：采样调度、WiFi、HTTP 路由
history.h / history.cpp   历史数据环形存储（裸 flash 分区）
webpage.h                 内联网页（HTML/CSS/JS）
build.ps1                 编译上传脚本
doc/                      文档
```

## 注意事项

- 时间轴是设备累计运行秒数，不是真实时钟；没有 NTP / RTC。
- 每次重启，VOC 算法状态清零，前 45 秒输出 0，之后约 1.5 小时处于快速学习期。
- 历史数据掉电最多丢失 30 秒（RAM 缓冲）。
- 哈气、香水等几秒的瞬时气味只会显示「气味上升」，不会触发报警。
- 阈值和持续时间在 `sgp40-smoke-monitor.ino` 顶部的 `ALARM_HIGH` / `ALARM_SAMPLES` 修改。
