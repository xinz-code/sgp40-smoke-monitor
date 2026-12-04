// 历史数据环形存储：直接使用 flash 分区，按扇区读写
// 不用 LittleFS：文件绕回时的写放大和空间回收会失败
#pragma once

#include <Arduino.h>

#define HIST_CAP 43200u      // 12 小时 × 每秒 1 条
#define HIST_REC_BYTES 12u
#define HIST_BUF_N 30        // RAM 缓冲条数
#define HIST_FLUSH_MS 30000u // 缓冲最长停留时间

#define ENV_NAN ((int16_t)-32768)  // 温湿度无效标记

struct __attribute__((packed)) HistRec {
  uint32_t seq;   // 开机以来累计秒
  int16_t voc;    // VOC Index
  uint16_t sraw;  // 原始信号
  int16_t t100;   // 温度 × 100，°C
  int16_t h100;   // 相对湿度 × 100，%
};

class History {
 public:
  bool begin();
  uint32_t lastSeq() const { return _maxSeq; }
  uint32_t recordCount() const { return _count; }

  void push(uint32_t seq, int16_t voc, uint16_t sraw, int16_t t100, int16_t h100);
  void flush();

  // 从 slot 起顺序读 nrec 条，返回实际读到的条数
  size_t readSlots(uint32_t slot, uint8_t *dst, size_t nrec);

  static uint32_t slotOf(uint32_t seq) { return seq % HIST_CAP; }

 private:
  void scan();

  uint32_t _minSeq = 0;
  uint32_t _maxSeq = 0;
  uint32_t _count = 0;
  HistRec _buf[HIST_BUF_N];
  uint8_t _n = 0;
  uint32_t _lastFlushMs = 0;
};
