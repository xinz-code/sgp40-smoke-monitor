# 硬件与接线

## 器件

| 器件 | 作用 | I2C 地址 |
|---|---|---|
| M5StampS3（ESP32-S3，8MB flash） | 主控、WiFi 热点、Web 服务 | — |
| SGP40 | VOC 气体传感器 | 0x59 |
| SHT31 | 温湿度传感器，给 SGP40 做补偿 | 0x44（ADDR 拉高为 0x45） |

## 引脚图

![M5StampS3 引脚图](img/m5stamps3-pinmap.jpg)

图片来自 [M5Stack 官方文档](https://docs.m5stack.com/en/core/StampS3)，版权归 M5Stack 所有，仅作接线参考。

本项目用到的引脚：左侧排针的 **G13**（SDA，图中蓝底）和 **G15**（SCL，图中蓝底），以及 **3V3**、**GND**。

## 接线

两个传感器并联在同一条 I2C 总线上，共 4 根线：

| 信号 | M5StampS3 | 说明 |
|---|---|---|
| 3V3 | 3V3 | 两个模块都接 3.3V，不要接 5V |
| GND | GND | 共地 |
| SDA | GPIO13 | Arduino 默认 SDA |
| SCL | GPIO15 | Arduino 默认 SCL |

如果实际接线用了别的引脚，需要改用 `Wire.begin(sda, scl)` 初始化并将两个传感器的 `begin()` 指向同一个 `Wire` 实例。

## 注意事项

1. **SHT31 不要紧贴 SGP40**。SGP40 内部有微热板，局部温度比环境高几度，会让 SHT31 读数偏高，补偿反而变差。建议间隔几厘米。
2. SGP40 需要持续供电运行，基线才能稳定；频繁断电会反复进入 45 秒黑屏和重新学习。
3. 两个模块多数自带 4.7k 上拉电阻，并联后总线等效阻抗偏低，100kHz 下正常工作。
4. SGP40 的片内湿度补偿只在绝对湿度 1.5 g/m³ 以上优化过，过于干燥的环境补偿精度下降。
5. M5StampS3 官方规格无 PSRAM，固件按内部 SRAM 设计，不要启用 PSRAM 菜单项。

## 供电

USB 供电即可。WiFi 热点 + 传感器持续工作，电流约 100~200mA。
