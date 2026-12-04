// SGP40 烟味监测：1 Hz 采样、24 小时历史、WiFi 热点网页查看
// 板卡 M5StampS3，需使用 8MB flash + default_8MB 分区

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>

#include "Adafruit_SGP40.h"  // 同时引入 sensirion_voc_algorithm.h
#include <Adafruit_SHT31.h>
#include "history.h"
#include "webpage.h"

static const char *AP_PASS = "sgp40pass";
static const char *MDNS_NAME = "sgp40";
static const size_t CHUNK_RECS = 512;  // 单次读文件条数

// 烟味判定：VOC 指数连续高于 ALARM_HIGH 达 ALARM_SAMPLES 秒才报警
// 呼气、香水这类几秒的瞬时尖峰不会触发
static const int16_t ALARM_HIGH = 150;
static const int16_t ALARM_LOW = 120;
static const uint16_t ALARM_SAMPLES = 60;

Adafruit_SGP40 sgp;
Adafruit_SHT31 sht;
History hist;
WebServer server(80);
VocAlgorithmParams vocAlg;  // 自己持有算法状态，一次测量同时得到 sraw 和 VOC 指数

static bool sensorOk = false;
static bool shtOk = false;
static bool historyOk = false;
static float curTemp = NAN;  // 最近一次有效温度，°C
static float curHum = NAN;   // 最近一次有效相对湿度，%
static uint16_t runHigh = 0;       // VOC 连续高于阈值的秒数
static uint32_t lastPushedSeq = 0; // 上一条写入历史的 seq，用于记录断点
static uint32_t bootBase = 1;  // 本次开机的 seq 起点
static uint32_t lastSampleMs = 0;
static uint32_t lastHeapLogMs = 0;
static int16_t curVoc = 0;
static uint16_t curSraw = 0;

static uint8_t recBuf[CHUNK_RECS * HIST_REC_BYTES];  // 读文件缓冲，必须放全局（loopTask 栈 8KB）
static uint8_t txBuf[4096];                         // HTTP 输出缓冲

// /api/series 的二进制格式，小端
struct __attribute__((packed)) SeriesHdr {
  char magic[4];  // "SGP1"
  uint32_t t_start;
  uint32_t t_end;
  uint16_t bucket_sec;
  uint16_t count;
};

struct __attribute__((packed)) SeriesBucket {
  int16_t vmin, vmax, vavg;
  uint16_t rmin, rmax, ravg;
  int16_t tmin, tmax, tavg;  // × 100，°C
  int16_t hmin, hmax, havg;  // × 100，%
  uint16_t cnt;
};

// 用 eFuse MAC 生成 SSID；WiFi.macAddress() 在 softAP 之前返回全 0
static String apSsid() {
  uint64_t mac = ESP.getEfuseMac();
  char s[24];
  snprintf(s, sizeof(s), "SGP40-%02X%02X", (unsigned)((mac >> 8) & 0xFF),
           (unsigned)(mac & 0xFF));
  return String(s);
}

// 页面放 flash，直接按长度发送，不在堆上复制
static void handleRoot() {
  Serial.printf("[http] GET / nodes=%d\n", WiFi.softAPgetStationNum());
  server.send_P(200, "text/html; charset=utf-8", PAGE_HTML, sizeof(PAGE_HTML) - 1);
}

static void handleLive() {
  // JSON 不允许 NaN，无温湿度数据时输出 null
  char tbuf[16], hbuf[16];
  if (isnan(curTemp)) strcpy(tbuf, "null"); else snprintf(tbuf, sizeof(tbuf), "%.1f", curTemp);
  if (isnan(curHum)) strcpy(hbuf, "null"); else snprintf(hbuf, sizeof(hbuf), "%.1f", curHum);

  char buf[192];
  snprintf(buf, sizeof(buf),
           "{\"seq\":%u,\"voc\":%d,\"sraw\":%u,\"count\":%u,\"t\":%s,\"rh\":%s,"
           "\"alarm\":%d,\"run\":%u}",
           (unsigned)hist.lastSeq(), (int)curVoc, (unsigned)curSraw,
           (unsigned)hist.recordCount(), tbuf, hbuf,
           runHigh >= ALARM_SAMPLES ? 1 : 0, (unsigned)runHigh);
  server.send(200, "application/json", buf);
}

static void handleSeries() {
  // 不在这里 flush：扇区擦写会阻塞约 100ms，最新 30 秒由实时面板显示
  int minutes = server.hasArg("minutes") ? server.arg("minutes").toInt() : 1440;
  int nb = server.hasArg("buckets") ? server.arg("buckets").toInt() : 900;
  if (minutes < 1) minutes = 1;
  if (minutes > 1440) minutes = 1440;
  if (nb < 60) nb = 60;
  if (nb > 1200) nb = 1200;

  uint32_t t_end = hist.lastSeq();
  uint32_t t_start = 1;
  if (t_end > (uint32_t)minutes * 60) t_start = t_end - (uint32_t)minutes * 60 + 1;
  if (t_end > HIST_CAP && t_start < t_end - HIST_CAP + 1) t_start = t_end - HIST_CAP + 1;

  uint32_t span = (t_end >= t_start) ? (t_end - t_start + 1) : 0;
  uint16_t bucketSec = 1;
  uint16_t count = 0;
  if (span && hist.recordCount()) {
    bucketSec = (uint16_t)((span + nb - 1) / nb);
    if (bucketSec == 0) bucketSec = 1;
    count = (uint16_t)((span + bucketSec - 1) / bucketSec);
    if (count > nb) count = nb;
  }

  SeriesHdr hdr = {{'S', 'G', 'P', '1'}, 0, 0, bucketSec, count};
  if (count) {
    hdr.t_start = t_start;
    hdr.t_end = t_end;
  }

  Serial.printf("[series] m=%d nb=%d start=%u end=%u span=%u bucket=%u count=%u heap=%u\n",
                minutes, nb, (unsigned)t_start, (unsigned)t_end, (unsigned)span,
                (unsigned)bucketSec, (unsigned)count, (unsigned)ESP.getFreeHeap());

  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/octet-stream", "");

  size_t on = 0;
  auto flushTx = [&]() {
    if (on) {
      server.sendContent((const char *)txBuf, on);
      on = 0;
    }
  };
  auto put = [&](const void *p, size_t len) {
    if (on + len > sizeof(txBuf)) flushTx();
    memcpy(txBuf + on, p, len);
    on += len;
  };

  put(&hdr, sizeof(hdr));

  if (count) {
    int32_t vsum = 0, rsum = 0, tsum = 0, hsum = 0;
    int32_t vmin = 32767, vmax = -32768;
    int32_t rmin = 65535, rmax = 0;
    int32_t tmin = 32767, tmax = -32768;
    int32_t hmin = 32767, hmax = -32768;
    uint32_t cnt = 0, tcnt = 0;
    int32_t curIdx = -1, lastEmitted = -1;
    int32_t nonEmpty = 0;

    auto emitBucket = [&]() {
      while (lastEmitted + 1 < curIdx) {  // 补齐空桶
        SeriesBucket z = {};
        put(&z, sizeof(z));
        lastEmitted++;
      }
      SeriesBucket s = {};
      s.vmin = (int16_t)vmin;
      s.vmax = (int16_t)vmax;
      s.vavg = (int16_t)(vsum / (int32_t)cnt);
      s.rmin = (uint16_t)rmin;
      s.rmax = (uint16_t)rmax;
      s.ravg = (uint16_t)(rsum / (int32_t)cnt);
      if (tcnt) {
        s.tmin = (int16_t)tmin;
        s.tmax = (int16_t)tmax;
        s.tavg = (int16_t)(tsum / (int32_t)tcnt);
        s.hmin = (int16_t)hmin;
        s.hmax = (int16_t)hmax;
        s.havg = (int16_t)(hsum / (int32_t)tcnt);
      } else {
        s.tmin = s.tmax = s.tavg = ENV_NAN;
        s.hmin = s.hmax = s.havg = ENV_NAN;
      }
      s.cnt = (uint16_t)cnt;
      put(&s, sizeof(s));
      nonEmpty++;
      lastEmitted = curIdx;
      vsum = rsum = tsum = hsum = 0;
      vmin = 32767;
      vmax = -32768;
      rmin = 65535;
      rmax = 0;
      tmin = 32767;
      tmax = -32768;
      hmin = 32767;
      hmax = -32768;
      cnt = 0;
      tcnt = 0;
    };

    uint32_t pos = 0;
    uint32_t slot = History::slotOf(t_start);
    // 不能依赖 connected()：它会把正常连接判成断开。只看 fd，客户端断开时及时停止写入
    while (pos < span) {
      if (server.client().fd() < 0) break;
      size_t want = span - pos;
      if (want > CHUNK_RECS) want = CHUNK_RECS;
      size_t got = hist.readSlots(slot, recBuf, want);
      if (got == 0) break;

      for (size_t i = 0; i < got; i++) {
        HistRec r;
        memcpy(&r, recBuf + i * HIST_REC_BYTES, HIST_REC_BYTES);
        if (r.seq != t_start + pos + i) continue;  // 未写或被覆盖

        int32_t idx = (int32_t)((r.seq - t_start) / bucketSec);
        if (idx >= (int32_t)count) idx = count - 1;
        if (idx != curIdx) {
          if (curIdx >= 0) emitBucket();
          curIdx = idx;
        }
        vsum += r.voc;
        rsum += r.sraw;
        if (r.voc < vmin) vmin = r.voc;
        if (r.voc > vmax) vmax = r.voc;
        if (r.sraw < rmin) rmin = r.sraw;
        if (r.sraw > rmax) rmax = r.sraw;
        if (r.t100 != ENV_NAN) {
          tsum += r.t100;
          hsum += r.h100;
          if (r.t100 < tmin) tmin = r.t100;
          if (r.t100 > tmax) tmax = r.t100;
          if (r.h100 < hmin) hmin = r.h100;
          if (r.h100 > hmax) hmax = r.h100;
          tcnt++;
        }
        cnt++;
      }
      pos += got;
      slot = (slot + got) % HIST_CAP;
    }

    if (curIdx >= 0 && cnt) emitBucket();
    while (lastEmitted + 1 < (int32_t)count) {
      SeriesBucket z = {};
      put(&z, sizeof(z));
      lastEmitted++;
    }

    // 只读 fd，不调用 connected()：它会在 fd 无效时关闭连接
    Serial.printf("[series] read=%u/%u buckets=%d nonempty=%d fd=%d\n", (unsigned)pos,
                  (unsigned)span, (int)(lastEmitted + 1), (int)nonEmpty,
                  server.client().fd());
  }

  flushTx();
  Serial.printf("[series] done heap=%u\n", (unsigned)ESP.getFreeHeap());
}

static void handleExport() {
  static const char HEADER[] = "seconds,voc_index,sraw,temp_c,rh_pct\r\n";

  hist.flush();
  uint32_t t_end = hist.lastSeq();
  if (t_end == 0) {
    server.send(200, "text/csv", HEADER);
    return;
  }
  uint32_t t_start = (t_end > HIST_CAP) ? t_end - HIST_CAP + 1 : 1;
  uint32_t span = t_end - t_start + 1;

  server.sendHeader("Content-Disposition", "attachment; filename=\"sgp40.csv\"");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/csv", "");

  size_t on = 0;
  auto flushTx = [&]() {
    if (on) {
      server.sendContent((const char *)txBuf, on);
      on = 0;
    }
  };

  memcpy(txBuf, HEADER, sizeof(HEADER) - 1);
  on = sizeof(HEADER) - 1;

  uint32_t pos = 0;
  uint32_t slot = History::slotOf(t_start);
  while (pos < span) {
    if (server.client().fd() < 0) break;
    size_t want = span - pos;
    if (want > CHUNK_RECS) want = CHUNK_RECS;
    size_t got = hist.readSlots(slot, recBuf, want);
    if (got == 0) break;

    for (size_t i = 0; i < got; i++) {
      HistRec r;
      memcpy(&r, recBuf + i * HIST_REC_BYTES, HIST_REC_BYTES);
      if (r.seq != t_start + pos + i) continue;

      char line[64];
      int len;
      if (r.t100 == ENV_NAN) {
        len = snprintf(line, sizeof(line), "%u,%d,%u,,\r\n", (unsigned)r.seq,
                       (int)r.voc, (unsigned)r.sraw);
      } else {
        len = snprintf(line, sizeof(line), "%u,%d,%u,%.2f,%.2f\r\n",
                       (unsigned)r.seq, (int)r.voc, (unsigned)r.sraw,
                       r.t100 / 100.0, r.h100 / 100.0);
      }
      if (len <= 0) continue;
      if (on + (size_t)len > sizeof(txBuf)) flushTx();
      memcpy(txBuf + on, line, len);
      on += len;
    }
    pos += got;
    slot = (slot + got) % HIST_CAP;
  }
  flushTx();
}

static void sampleIfDue() {
  if (!sensorOk) return;
  uint32_t now = millis();
  if (now - lastSampleMs < 1000) return;
  lastSampleMs = now;

  uint32_t seq = bootBase + now / 1000;
  if (seq <= hist.lastSeq()) return;

  // 读温湿度：传入实测值后 SGP40 才开启片内补偿
  if (shtOk) {
    float t = sht.readTemperature();
    float h = sht.readHumidity();
    if (!isnan(t) && !isnan(h)) {
      curTemp = t;
      curHum = h;
    }
  }

  // 一次测量同时得到 sraw 和 VOC 指数；sraw 为 0 表示读取失败
  uint16_t sraw = (!isnan(curTemp) && !isnan(curHum))
                      ? sgp.measureRaw(curTemp, curHum)
                      : sgp.measureRaw();
  if (sraw == 0) return;

  int32_t voc = 0;
  VocAlgorithm_process(&vocAlg, (int32_t)sraw, &voc);
  if (voc > 32767) voc = 32767;
  if (voc < -32768) voc = -32768;

  curVoc = (int16_t)voc;
  curSraw = sraw;

  int16_t t100 = ENV_NAN, h100 = ENV_NAN;
  if (!isnan(curTemp)) t100 = (int16_t)lroundf(curTemp * 100.0f);
  if (!isnan(curHum)) h100 = (int16_t)lroundf(curHum * 100.0f);
  if (historyOk) hist.push(seq, curVoc, curSraw, t100, h100);

  // 连续高值才计为烟味；降到低值以下清零，避免哈气这类瞬时尖峰误报
  if (curVoc >= ALARM_HIGH) {
    if (runHigh < 60000) runHigh++;
  } else if (curVoc < ALARM_LOW) {
    runHigh = 0;
  }

  if (lastPushedSeq && seq > lastPushedSeq + 1) {
    Serial.printf("gap %u s\n", (unsigned)(seq - lastPushedSeq - 1));
  }
  lastPushedSeq = seq;
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println();
  Serial.println("SGP40 烟味监测");

  historyOk = hist.begin();
  if (historyOk) {
    Serial.printf("历史：%u 条，最后 seq=%u\n", (unsigned)hist.recordCount(),
                  (unsigned)hist.lastSeq());
  } else {
    Serial.println("历史存储初始化失败，历史功能关闭");
  }
  bootBase = hist.lastSeq() + 1;

  VocAlgorithm_init(&vocAlg);
  sensorOk = sgp.begin();
  Serial.println(sensorOk ? "SGP40 已连接" : "SGP40 未找到，继续运行但无数据");

  shtOk = sht.begin(0x44);
  Serial.println(shtOk ? "SHT31 已连接，温湿度补偿开启"
                       : "SHT31 未找到，温湿度补偿关闭");

  String ssid = apSsid();
  WiFi.softAP(ssid.c_str(), AP_PASS);
  Serial.printf("热点：%s  密码：%s\n", ssid.c_str(), AP_PASS);
  Serial.printf("地址：http://%s\n", WiFi.softAPIP().toString().c_str());
  if (MDNS.begin(MDNS_NAME)) Serial.printf("或：http://%s.local\n", MDNS_NAME);

  server.on("/", handleRoot);
  server.on("/api/live", handleLive);
  server.on("/api/series", handleSeries);
  server.on("/export.csv", handleExport);
  server.on("/favicon.ico", []() { server.send(204); });
  server.begin();
}

void loop() {
  server.handleClient();
  sampleIfDue();

  uint32_t now = millis();
  if (now - lastHeapLogMs >= 30000) {
    lastHeapLogMs = now;
    Serial.printf("seq=%u heap=%u\n", (unsigned)hist.lastSeq(),
                  (unsigned)ESP.getFreeHeap());
  }

  delay(1);
}
