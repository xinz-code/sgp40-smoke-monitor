#include "history.h"

#include <esp_partition.h>

// 存储布局：扇区 0 放头部，之后是 HIST_CAP 条定长记录。
// 直接用分区，绕开文件系统；写前按扇区读-改-擦-写。
#define HIST_PART_LABEL "spiffs"
#define HIST_SECTOR 4096u
#define HIST_RAW_BASE HIST_SECTOR
#define HIST_BYTES (HIST_CAP * HIST_REC_BYTES)
#define HIST_RAW_BYTES ((HIST_BYTES + HIST_SECTOR - 1) / HIST_SECTOR * HIST_SECTOR)

struct __attribute__((packed)) RawHdr {
  uint32_t magic;
  uint32_t version;
  uint32_t rec_bytes;
  uint32_t capacity;
};

static const uint32_t RAW_MAGIC = 0x53475031;  // "SGP1"

// 掉电可能留下写了一半的记录；字段超出物理范围就丢弃
static bool recValid(const HistRec &r) {
  if (r.seq == 0 || r.seq == 0xFFFFFFFF) return false;
  if (r.voc < -1000 || r.voc > 5000) return false;
  if (r.sraw < 1000 || r.sraw > 60000) return false;
  if (r.t100 != ENV_NAN && (r.t100 < -5000 || r.t100 > 10000)) return false;
  if (r.h100 != ENV_NAN && (r.h100 < 0 || r.h100 > 10000)) return false;
  return true;
}
static const esp_partition_t *part = nullptr;
static uint8_t sectorBuf[HIST_SECTOR];  // 扇区读改写缓冲，放全局避免占栈

bool History::begin() {
  part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                  ESP_PARTITION_SUBTYPE_DATA_SPIFFS,
                                  HIST_PART_LABEL);
  if (!part) return false;
  if (part->size < HIST_RAW_BASE + HIST_RAW_BYTES) return false;

  RawHdr h;
  bool valid = (esp_partition_read(part, 0, &h, sizeof(h)) == ESP_OK) &&
               h.magic == RAW_MAGIC && h.version == 3 &&
               h.rec_bytes == HIST_REC_BYTES && h.capacity == HIST_CAP;

  if (!valid) {
    Serial.println("history: 首次使用，初始化存储区");
    esp_partition_erase_range(part, HIST_RAW_BASE, HIST_RAW_BYTES);
    RawHdr nh = {RAW_MAGIC, 3, HIST_REC_BYTES, HIST_CAP};
    esp_partition_erase_range(part, 0, HIST_SECTOR);
    if (esp_partition_write(part, 0, &nh, sizeof(nh)) != ESP_OK) return false;
  }

  scan();
  return true;
}

// 扫描存储区，恢复最大 seq 和有效条数；0 和 0xFF 都视为未写
void History::scan() {
  _minSeq = 0;
  _maxSeq = 0;
  _count = 0;

  const size_t total = HIST_CAP;
  size_t done = 0;
  size_t off = 0;
  while (done < total) {
    size_t n = (total - done) * HIST_REC_BYTES;
    if (n > HIST_SECTOR) n = HIST_SECTOR;
    if (esp_partition_read(part, HIST_RAW_BASE + off, sectorBuf, n) != ESP_OK) break;

    size_t recs = n / HIST_REC_BYTES;
    for (size_t i = 0; i < recs; i++) {
      HistRec r;
      memcpy(&r, sectorBuf + i * HIST_REC_BYTES, sizeof(r));
      if (!recValid(r)) continue;
      if (_count == 0 || r.seq < _minSeq) _minSeq = r.seq;
      if (r.seq > _maxSeq) _maxSeq = r.seq;
      _count++;
    }
    done += recs;
    off += n;
  }
}

void History::push(uint32_t seq, int16_t voc, uint16_t sraw, int16_t t100,
                   int16_t h100) {
  if (_n >= HIST_BUF_N) flush();
  _buf[_n].seq = seq;
  _buf[_n].voc = voc;
  _buf[_n].sraw = sraw;
  _buf[_n].t100 = t100;
  _buf[_n].h100 = h100;
  _n++;

  if (seq > _maxSeq) _maxSeq = seq;
  if (_count < HIST_CAP) _count++;
  if (_minSeq == 0) _minSeq = seq;

  if (millis() - _lastFlushMs >= HIST_FLUSH_MS) flush();
}

// 每条记录落到固定位置；同扇区的记录合并成一次擦写
void History::flush() {
  if (_n == 0) return;
  if (!part) {
    _n = 0;
    return;
  }

  uint8_t i = 0;
  while (i < _n) {
    uint32_t startSlot = slotOf(_buf[i].seq);
    uint8_t recs = 1;
    // 位置连续才合并；环尾回绕处会断开
    while (i + recs < _n &&
           slotOf(_buf[i + recs].seq) == startSlot + recs) {
      recs++;
    }

    uint8_t done = 0;
    while (done < recs) {
      uint32_t slot = startSlot + done;
      size_t byteOff = (size_t)slot * HIST_REC_BYTES;
      size_t secBase = (byteOff / HIST_SECTOR) * HIST_SECTOR;
      size_t inSec = byteOff - secBase;
      size_t room = HIST_SECTOR - inSec;
      size_t k = recs - done;
      if (k * HIST_REC_BYTES > room) k = room / HIST_REC_BYTES;
      if (k == 0) break;

      if (esp_partition_read(part, HIST_RAW_BASE + secBase, sectorBuf, HIST_SECTOR) != ESP_OK) break;
      memcpy(sectorBuf + inSec, &_buf[i + done], k * HIST_REC_BYTES);
      if (esp_partition_erase_range(part, HIST_RAW_BASE + secBase, HIST_SECTOR) != ESP_OK) break;
      if (esp_partition_write(part, HIST_RAW_BASE + secBase, sectorBuf, HIST_SECTOR) != ESP_OK) break;
      done += k;
    }
    i += recs;
  }

  _n = 0;
  _lastFlushMs = millis();
}

size_t History::readSlots(uint32_t slot, uint8_t *dst, size_t nrec) {
  if (!part) return 0;
  uint32_t avail = HIST_CAP - slot;
  if (nrec > avail) nrec = avail;
  size_t bytes = nrec * HIST_REC_BYTES;
  if (esp_partition_read(part, HIST_RAW_BASE + (size_t)slot * HIST_REC_BYTES,
                         dst, bytes) != ESP_OK) {
    return 0;
  }
  return nrec;
}
