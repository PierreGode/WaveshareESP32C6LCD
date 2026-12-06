#include "bandwatch.h"

#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_wifi_types.h>
#include <math.h>
#include <Adafruit_NeoPixel.h>  // Requires Adafruit NeoPixel library (Library Manager)
#include <esp_timer.h>
#include <freertos/ringbuf.h>
#include "SdLogger.h"
#define HAVE_NEOPIXEL 1

namespace {

// Display is 16-bit (RGB565). LVGL runs with LV_COLOR_DEPTH=16 by default in most Arduino LVGL setups.

constexpr uint32_t kDwellMs = 260;          // Dwell per channel (instructions: 200–400 ms)
constexpr uint32_t kUiIntervalMs = 120;     // UI refresh cadence
constexpr int kChannelCount = 13;           // 2.4 GHz 1–13
constexpr int kStrongThresholdDbm = -65;    // "Strong" frame threshold
constexpr float kBusyEmaAlpha = 0.22f;      // Smoothing within required 0.15–0.30
constexpr int kUniqueSlots = 24;            // Best-effort unique transmitter slots
constexpr int kRgbPin = 8;                  // Onboard RGB LED data pin (WS2812)
constexpr int kRgbCount = 1;                // Single diode
// NOTE: If the LED shows the wrong colors (e.g. “red” looks green), change this to NEO_GRB.
// Some boards wire the onboard WS2812 as RGB order rather than the common GRB.
constexpr uint16_t kNeoPixelType = NEO_RGB + NEO_KHZ800;
constexpr uint32_t kApUpdateMs = 3000;      // AP count refresh cadence

// Simple RGB565 colors
inline lv_color_t c565(uint16_t v) {
    const uint8_t r5 = (v >> 11) & 0x1F;
    const uint8_t g6 = (v >> 5) & 0x3F;
    const uint8_t b5 = v & 0x1F;
    const uint8_t r8 = (uint16_t(r5) * 255) / 31;
    const uint8_t g8 = (uint16_t(g6) * 255) / 63;
    const uint8_t b8 = (uint16_t(b5) * 255) / 31;
    return lv_color_make(r8, g8, b8);
}

constexpr uint16_t BG_565      = 0x0122; // deep blue/black
constexpr uint16_t PANEL_565   = 0x0843; // muted navy
constexpr uint16_t WHITE_565   = 0xFFFF;
constexpr uint16_t BLACK_565   = 0x0000;
constexpr uint16_t GREEN_565   = 0x07E0;
constexpr uint16_t RED_565     = 0xF800;
constexpr uint16_t CYAN_565    = 0x07FF;
constexpr uint16_t PURPLE_565  = 0x780F; // violet accent
constexpr uint16_t YELLOW_565  = 0xFFE0;

struct RgbColor { uint8_t r; uint8_t g; uint8_t b; };
constexpr RgbColor LED_GREEN  = {0, 180, 40};
constexpr RgbColor LED_YELLOW = {255, 200, 0};
constexpr RgbColor LED_ORANGE = {255, 120, 0};
constexpr RgbColor LED_RED    = {255, 24, 0};

struct Accum {
    uint32_t frames = 0;
    uint32_t bytes = 0;
    uint16_t strong = 0;
    uint16_t unique = 0;
    uint16_t macHashes[kUniqueSlots] = {0};
    uint8_t macFill = 0;
};

struct ChannelMetrics {
    uint32_t frames = 0;
    uint32_t bytes = 0;
    uint16_t strong = 0;
    uint16_t unique = 0;
};

struct ChannelState {
    ChannelMetrics metrics;
    float busyCurrent = 0.0f;  // Last dwell busy score (0–100)
    float busyEma = 0.0f;      // Smoothed busy score (0–100)
    bool hasData = false;
};

// IEEE 802.11 header (truncated – enough to read transmitter address)
typedef struct {
    uint16_t frame_ctrl;
    uint16_t duration_id;
    uint8_t addr1[6];
    uint8_t addr2[6];
    uint8_t addr3[6];
    uint16_t seq_ctrl;
    uint8_t addr4[6];
} wifi_ieee80211_mac_hdr_t;

typedef struct {
    wifi_ieee80211_mac_hdr_t hdr;
    uint8_t payload[0];
} wifi_ieee80211_packet_t;

volatile Accum g_accum;
portMUX_TYPE g_accumMux = portMUX_INITIALIZER_UNLOCKED;

ChannelState channels[kChannelCount];
int currentChannel = 1;
uint32_t dwellStartedMs = 0;

lv_obj_t* root = nullptr;
lv_obj_t* titleLabel = nullptr;
lv_obj_t* globalBar = nullptr;
lv_obj_t* globalLabel = nullptr;
lv_obj_t* methodLabel = nullptr;
lv_obj_t* topRows[3] = {nullptr};
lv_obj_t* stripBars[3] = {nullptr};
lv_obj_t* apLabel = nullptr;
uint16_t lastApSeen = 0;
uint16_t apMaxWindow = 0;
uint32_t apWindowStartedMs = 0;

Adafruit_NeoPixel rgb(kRgbCount, kRgbPin, kNeoPixelType);

inline void setLedColor(const RgbColor& c, uint8_t brightness = 60) {
    if (!HAVE_NEOPIXEL) return;
    const uint16_t scale = static_cast<uint16_t>(brightness) * 255 / 100;
    const uint8_t r = static_cast<uint8_t>((static_cast<uint16_t>(c.r) * scale) / 255);
    const uint8_t g = static_cast<uint8_t>((static_cast<uint16_t>(c.g) * scale) / 255);
    const uint8_t b = static_cast<uint8_t>((static_cast<uint16_t>(c.b) * scale) / 255);
    rgb.setPixelColor(0, rgb.Color(r, g, b));
    rgb.show();
}

inline float clamp01(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

inline uint16_t macHash(const uint8_t* mac) {
    // Lightweight hash using last two bytes to avoid heavy math in ISR.
    return (static_cast<uint16_t>(mac[4]) << 8) | mac[5];
}

// ---------------------------------------------------------------------------
// SD card packet capture (pcap with radiotap headers, opens in Wireshark).
// The Wi-Fi callback only copies frames into a ring buffer; the UI timer, which
// owns the shared SPI bus, writes them to /bandwatch/capNNNN.pcap.
// ---------------------------------------------------------------------------

constexpr uint32_t kCapSnapLen = 256;                     // bytes kept per frame
constexpr size_t kCapRingBytes = 40 * 1024;               // RAM buffer between Wi-Fi and SD
constexpr size_t kCapDrainBudget = 48 * 1024;             // max bytes written per UI tick
constexpr uint32_t kCapRotateBytes = 64UL * 1024 * 1024;  // start a new file after this
constexpr uint16_t kRadiotapLen = 15;

struct CapRecord {      // ring-buffer item header (4-byte aligned), followed by capLen bytes
    uint32_t tsSec;
    uint32_t tsUsec;
    uint16_t origLen;   // frame length without FCS
    uint16_t capLen;
    uint8_t channel;
    int8_t rssi;
    uint8_t pad[2];
};

RingbufHandle_t g_capRing = nullptr;
volatile bool g_capOn = false;  // the ring is never freed; this flag stops the producer
volatile uint32_t g_capFrames = 0;
volatile uint32_t g_capDropped = 0;
sdlog::Writer g_capFile;
lv_obj_t* sdIcon = nullptr;

inline void captureFrame(const wifi_promiscuous_pkt_t* pkt) {
    if (!g_capOn) return;
    const uint32_t sigLen = pkt->rx_ctrl.sig_len;
    const uint16_t origLen = static_cast<uint16_t>(sigLen > 4 ? sigLen - 4 : sigLen);  // sig_len includes the FCS
    const uint16_t capLen = static_cast<uint16_t>(origLen < kCapSnapLen ? origLen : kCapSnapLen);
    void* slot = nullptr;
    if (xRingbufferSendAcquire(g_capRing, &slot, sizeof(CapRecord) + capLen, 0) != pdTRUE || !slot) {
        g_capDropped = g_capDropped + 1;
        return;
    }
    CapRecord* rec = static_cast<CapRecord*>(slot);
    const uint64_t t = static_cast<uint64_t>(esp_timer_get_time());
    rec->tsSec = static_cast<uint32_t>(t / 1000000ULL);
    rec->tsUsec = static_cast<uint32_t>(t % 1000000ULL);
    rec->origLen = origLen;
    rec->capLen = capLen;
    rec->channel = static_cast<uint8_t>(currentChannel);
    rec->rssi = static_cast<int8_t>(pkt->rx_ctrl.rssi);
    memcpy(rec + 1, pkt->payload, capLen);
    xRingbufferSendComplete(g_capRing, slot);
    g_capFrames = g_capFrames + 1;
}

bool openCaptureFile() {
    if (!g_capFile.open("bandwatch", "cap", "pcap")) return false;
    // pcap global header: magic, v2.4, tz 0, sigfigs 0, snaplen, LINKTYPE_IEEE802_11_RADIOTAP (127)
    const uint32_t hdr[6] = {0xA1B2C3D4u, 0x00040002u, 0, 0, kCapSnapLen + kRadiotapLen, 127};
    g_capFile.write(hdr, sizeof(hdr));
    return g_capFile.active();
}

void drainCapture(uint32_t nowMs) {
    if (!g_capRing || !g_capOn) return;
    static uint8_t stage[4096];
    size_t staged = 0;
    size_t budget = kCapDrainBudget;

    while (budget > 0) {
        size_t itemSize = 0;
        void* item = xRingbufferReceive(g_capRing, &itemSize, 0);
        if (!item) break;
        const CapRecord* rec = static_cast<const CapRecord*>(item);
        const size_t need = 16 + kRadiotapLen + rec->capLen;
        if (staged + need > sizeof(stage)) {
            g_capFile.write(stage, staged);
            staged = 0;
        }
        uint8_t* o = stage + staged;
        // pcap record header
        const uint32_t tsSec = rec->tsSec;
        const uint32_t tsUsec = rec->tsUsec;
        const uint32_t incl = kRadiotapLen + rec->capLen;
        const uint32_t orig = kRadiotapLen + rec->origLen;
        memcpy(o + 0, &tsSec, 4);
        memcpy(o + 4, &tsUsec, 4);
        memcpy(o + 8, &incl, 4);
        memcpy(o + 12, &orig, 4);
        // radiotap: version 0, len 15, present = Flags | Channel | dBm antenna signal
        uint8_t* r = o + 16;
        const uint16_t rtLen = kRadiotapLen;
        const uint32_t present = (1u << 1) | (1u << 3) | (1u << 5);
        const uint16_t freq = (rec->channel == 14) ? 2484 : static_cast<uint16_t>(2407 + 5 * rec->channel);
        const uint16_t chFlags = 0x0080;  // 2 GHz spectrum
        r[0] = 0;
        r[1] = 0;
        memcpy(r + 2, &rtLen, 2);
        memcpy(r + 4, &present, 4);
        r[8] = 0;  // flags (FCS stripped)
        r[9] = 0;  // pad: channel field is 2-byte aligned
        memcpy(r + 10, &freq, 2);
        memcpy(r + 12, &chFlags, 2);
        r[14] = static_cast<uint8_t>(rec->rssi);
        memcpy(r + kRadiotapLen, rec + 1, rec->capLen);
        staged += need;
        budget = (budget > need) ? budget - need : 0;
        vRingbufferReturnItem(g_capRing, item);
    }
    if (staged) g_capFile.write(stage, staged);

    if (!g_capFile.active()) {
        // Card full or removed: stop the producer and discard what is left.
        g_capOn = false;
        size_t sz = 0;
        while (void* item = xRingbufferReceive(g_capRing, &sz, 0)) vRingbufferReturnItem(g_capRing, item);
        return;
    }
    if (g_capFile.bytes() >= kCapRotateBytes) {
        g_capFile.close();
        openCaptureFile();
    }
    g_capFile.flushIfDue(nowMs);

    static uint32_t lastReport = 0;
    if (nowMs - lastReport >= 10000) {
        lastReport = nowMs;
        Serial.printf("[bandwatch] %s: %lu frames captured, %lu dropped, %lu KB\n", g_capFile.name(),
                      (unsigned long)g_capFrames, (unsigned long)g_capDropped,
                      (unsigned long)(g_capFile.bytes() / 1024));
    }
}

void IRAM_ATTR promiscuousCb(void* buf, wifi_promiscuous_pkt_type_t type) {
    if (type != WIFI_PKT_MGMT && type != WIFI_PKT_DATA && type != WIFI_PKT_CTRL) return;
    const wifi_promiscuous_pkt_t* pkt = reinterpret_cast<const wifi_promiscuous_pkt_t*>(buf);
    if (pkt->rx_ctrl.sig_len < sizeof(wifi_ieee80211_mac_hdr_t)) return; // malformed
    const wifi_ieee80211_packet_t* ipkt = reinterpret_cast<const wifi_ieee80211_packet_t*>(pkt->payload);

    portENTER_CRITICAL_ISR(&g_accumMux);
    g_accum.frames += 1;
    g_accum.bytes += pkt->rx_ctrl.sig_len;
    if (pkt->rx_ctrl.rssi >= kStrongThresholdDbm) {
        g_accum.strong += 1;
    }

    if (ipkt) {
        const uint8_t* src = ipkt->hdr.addr2;  // Best-effort transmitter
        const uint16_t h = macHash(src);
        bool known = false;
        for (uint8_t i = 0; i < g_accum.macFill; i++) {
            if (g_accum.macHashes[i] == h) {
                known = true;
                break;
            }
        }
        if (!known && g_accum.macFill < kUniqueSlots) {
            g_accum.macHashes[g_accum.macFill++] = h;
            g_accum.unique += 1;
        }
    }
    portEXIT_CRITICAL_ISR(&g_accumMux);

    captureFrame(pkt);
}

void resetAccum() {
    portENTER_CRITICAL(&g_accumMux);
    g_accum.frames = 0;
    g_accum.bytes = 0;
    g_accum.strong = 0;
    g_accum.unique = 0;
    g_accum.macFill = 0;
    for (int i = 0; i < kUniqueSlots; i++) {
        g_accum.macHashes[i] = 0;
    }
    portEXIT_CRITICAL(&g_accumMux);
}

void applyChannel(int ch) {
    esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
    dwellStartedMs = millis();
}

void ensureWifiMonitor() {
    static bool started = false;
    if (started) return;
    started = true;

    WiFi.persistent(false);
    WiFi.disconnect(true, true);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);

    wifi_country_t country = {
        .cc = "EU",
        .schan = 1,
        .nchan = 13,
        .max_tx_power = 20,
        .policy = WIFI_COUNTRY_POLICY_AUTO
    };
    esp_wifi_set_country(&country);

    wifi_promiscuous_filter_t filt{};
    filt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA | WIFI_PROMIS_FILTER_MASK_CTRL;
    esp_wifi_set_promiscuous_filter(&filt);
    esp_wifi_set_promiscuous_rx_cb(promiscuousCb);
    esp_wifi_set_promiscuous(true);

    currentChannel = 1;
    resetAccum();
    applyChannel(currentChannel);
}

float computeBusyScore(const ChannelMetrics& m) {
    const float dwellSec = static_cast<float>(kDwellMs) / 1000.0f;
    const float pps = m.frames / dwellSec;           // packets per second
    const float bps = m.bytes / dwellSec;            // bytes per second
    const float strongRatio = (m.frames > 0) ? (static_cast<float>(m.strong) / static_cast<float>(m.frames)) : 0.0f;

    // Log-scaled terms to keep stability across quiet and busy environments.
    const float ppsScore = clamp01(log1pf(pps) / logf(600.0f));          // ~600 pps -> near 1
    const float bpsScore = clamp01(log1pf(bps) / logf(50000.0f));        // ~50 KB/s -> near 1
    const float uniqueScore = clamp01(log1pf(static_cast<float>(m.unique)) / logf(20.0f)); // soft cap ~20 talkers

    const float raw = 0.40f * ppsScore + 0.30f * bpsScore + 0.20f * strongRatio + 0.10f * uniqueScore;
    return clamp01(raw) * 100.0f;
}

void finishDwell() {
    ChannelMetrics snap{};
    portENTER_CRITICAL(&g_accumMux);
    snap.frames = g_accum.frames;
    snap.bytes = g_accum.bytes;
    snap.strong = g_accum.strong;
    snap.unique = g_accum.unique;
    portEXIT_CRITICAL(&g_accumMux);

    ChannelState& ch = channels[currentChannel - 1];
    ch.metrics = snap;
    ch.busyCurrent = computeBusyScore(snap);
    if (!ch.hasData) {
        ch.busyEma = ch.busyCurrent;
        ch.hasData = true;
    } else {
        ch.busyEma = (1.0f - kBusyEmaAlpha) * ch.busyEma + kBusyEmaAlpha * ch.busyCurrent;
    }
}

void hopIfNeeded() {
    const uint32_t now = millis();
    if ((now - dwellStartedMs) < kDwellMs) return;

    finishDwell();
    resetAccum();

    currentChannel += 1;
    if (currentChannel > kChannelCount) currentChannel = 1;
    applyChannel(currentChannel);
}

float globalActivityMax() {
    float maxVal = 0.0f;
    for (int i = 0; i < kChannelCount; i++) {
        if (channels[i].hasData && channels[i].busyEma > maxVal) {
            maxVal = channels[i].busyEma;
        }
    }
    return maxVal;
}

void sortTop3(int outIdx[3]) {
    for (int i = 0; i < 3; i++) outIdx[i] = -1;
    for (int i = 0; i < kChannelCount; i++) {
        if (!channels[i].hasData) continue;
        for (int pos = 0; pos < 3; pos++) {
            if (outIdx[pos] == -1 || channels[i].busyEma > channels[outIdx[pos]].busyEma) {
                for (int shift = 2; shift > pos; shift--) outIdx[shift] = outIdx[shift - 1];
                outIdx[pos] = i;
                break;
            }
        }
    }
}

lv_obj_t* make_label(lv_obj_t* parent, const char* txt, lv_color_t color, bool mono=false) {
    lv_obj_t* lbl = lv_label_create(parent);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_color(lbl, color, 0);
    if (mono) lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    return lbl;
}

void buildUi() {
    root = lv_obj_create(lv_scr_act());
    lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(root, c565(BG_565), 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_pad_all(root, 4, 0);

    // Header
    lv_obj_t* header = lv_obj_create(root);
    lv_obj_set_size(header, LV_PCT(100), 34);
    lv_obj_set_style_bg_color(header, c565(PANEL_565), 0);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_radius(header, 4, 0);
    lv_obj_set_style_pad_all(header, 4, 0);
    lv_obj_align(header, LV_ALIGN_TOP_MID, 0, 0);

    titleLabel = make_label(header, "Bandwatch", c565(WHITE_565), true);
    lv_obj_align(titleLabel, LV_ALIGN_LEFT_MID, 4, 0);

    methodLabel = make_label(header, "max", c565(CYAN_565));
    lv_obj_align(methodLabel, LV_ALIGN_RIGHT_MID, -2, 0);

    // Red SD-card icon while capturing to the card.
    sdIcon = make_label(header, LV_SYMBOL_SD_CARD, c565(RED_565));
    lv_obj_set_style_text_font(sdIcon, &lv_font_montserrat_14, 0);
    lv_obj_align(sdIcon, LV_ALIGN_RIGHT_MID, -36, 0);
    lv_obj_add_flag(sdIcon, LV_OBJ_FLAG_HIDDEN);

    // Global activity bar (taller to fill vertical space)
    lv_obj_t* globalWrap = lv_obj_create(root);
    lv_obj_set_size(globalWrap, LV_PCT(100), 90);
    lv_obj_set_style_bg_color(globalWrap, c565(PANEL_565), 0);
    lv_obj_set_style_border_width(globalWrap, 0, 0);
    lv_obj_set_style_radius(globalWrap, 6, 0);
    lv_obj_set_style_pad_all(globalWrap, 10, 0);
    lv_obj_align(globalWrap, LV_ALIGN_TOP_MID, 0, 28);

    globalLabel = make_label(globalWrap, "0", c565(WHITE_565), true);
    lv_obj_align(globalLabel, LV_ALIGN_TOP_MID, 0, 0);

    globalBar = lv_bar_create(globalWrap);
    lv_bar_set_range(globalBar, 0, 100);
    lv_obj_set_size(globalBar, 190, 18);
    lv_obj_align(globalBar, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_style_bg_color(globalBar, c565(BLACK_565), 0);
    lv_obj_set_style_bg_opa(globalBar, LV_OPA_40, 0);

    // Top 3 busiest channels
    // Top 3 (expanded height to fill more of the 320px screen)
    lv_obj_t* topBox = lv_obj_create(root);
    lv_obj_set_size(topBox, LV_PCT(100), 170);
    lv_obj_set_style_bg_color(topBox, c565(BG_565), 0);
    lv_obj_set_style_border_width(topBox, 0, 0);
    lv_obj_set_style_pad_all(topBox, 8, 0);
    lv_obj_set_style_pad_row(topBox, 10, 0);
    lv_obj_set_flex_flow(topBox, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(topBox, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_align(topBox, LV_ALIGN_TOP_MID, 0, 124);
    make_label(topBox, "Top 3", c565(YELLOW_565), true);
    for (int i = 0; i < 3; i++) {
        lv_obj_t* row = lv_obj_create(topBox);
        lv_obj_set_size(row, LV_PCT(100), 28);
        lv_obj_set_style_bg_color(row, c565(BG_565), 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        topRows[i] = make_label(row, "--", c565(WHITE_565));
        lv_obj_set_style_text_font(topRows[i], &lv_font_montserrat_14, 0);

        lv_obj_t* mini = lv_bar_create(row);
        lv_bar_set_range(mini, 0, 100);
        lv_obj_set_size(mini, 120, 14);
        lv_obj_set_style_bg_color(mini, c565(BLACK_565), 0);
        lv_obj_set_style_bg_opa(mini, LV_OPA_30, 0);
        lv_obj_set_style_radius(mini, 3, 0);
        // Reuse stripBars slot to keep a tiny bar per top channel
        stripBars[i] = mini;
    }

    // AP count at the bottom
    apLabel = make_label(root, "APs --", c565(YELLOW_565), true);
    lv_obj_set_style_text_font(apLabel, &lv_font_montserrat_20, 0);
    lv_obj_set_width(apLabel, LV_PCT(100));
    lv_obj_set_style_text_align(apLabel, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(apLabel, LV_ALIGN_BOTTOM_MID, 0, -14);
}

void refreshUi() {
    const float global = globalActivityMax();
    lv_bar_set_value(globalBar, static_cast<int>(global + 0.5f), LV_ANIM_OFF);

    lv_color_t barColor = c565(GREEN_565);
    if (global > 70.0f) barColor = c565(RED_565);
    else if (global > 40.0f) barColor = c565(YELLOW_565);
    lv_obj_set_style_bg_color(globalBar, barColor, LV_PART_INDICATOR);

    // Drive onboard RGB LED based on global activity
    if (global > 75.0f) {
        setLedColor(LED_RED);
    } else if (global > 50.0f) {
        setLedColor(LED_ORANGE);
    } else if (global > 25.0f) {
        setLedColor(LED_YELLOW);
    } else {
        setLedColor(LED_GREEN);
    }

    char buf[64];
    snprintf(buf, sizeof(buf), "%.0f", global);
    lv_label_set_text(globalLabel, buf);

    int top[3];
    sortTop3(top);
    for (int i = 0; i < 3; i++) {
        if (top[i] < 0) {
            lv_label_set_text(topRows[i], "--");
            continue;
        }
        const ChannelState& ch = channels[top[i]];
        snprintf(buf, sizeof(buf), "%d %02d %.0f", i + 1, top[i] + 1, ch.busyEma);
        lv_label_set_text(topRows[i], buf);
        lv_bar_set_value(stripBars[i], static_cast<int>(ch.busyEma + 0.5f), LV_ANIM_OFF);
    }

    Accum live{};
    portENTER_CRITICAL(&g_accumMux);
    live.frames = g_accum.frames;
    live.bytes = g_accum.bytes;
    live.strong = g_accum.strong;
    live.unique = g_accum.unique;
    portEXIT_CRITICAL(&g_accumMux);

    const uint32_t nowMs = millis();
    if (apWindowStartedMs == 0) apWindowStartedMs = nowMs;
    if (live.unique > apMaxWindow) apMaxWindow = live.unique; // hold the peak within the window
    if ((nowMs - apWindowStartedMs) >= kApUpdateMs) {
        lastApSeen = apMaxWindow;
        apWindowStartedMs = nowMs;
        apMaxWindow = 0;
    }
    snprintf(buf, sizeof(buf), "APs %u", static_cast<unsigned int>(lastApSeen));
    lv_label_set_text(apLabel, buf);

}

void uiTimerCb(lv_timer_t* t) {
    (void)t;
    ensureWifiMonitor();
    hopIfNeeded();
    refreshUi();
    drainCapture(millis());
    if (g_capOn && g_capFile.active()) lv_obj_clear_flag(sdIcon, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(sdIcon, LV_OBJ_FLAG_HIDDEN);
}

} // namespace

void Bandwatch_Init(void) {
    if (HAVE_NEOPIXEL) {
        rgb.begin();
        rgb.setBrightness(60);
        rgb.clear();
        rgb.show();
        // Quick self-test: should flash red -> green -> blue (helps confirm channel order).
        setLedColor({255, 0, 0}, 100);
        delay(120);
        setLedColor({0, 255, 0}, 100);
        delay(120);
        setLedColor({0, 0, 255}, 100);
        delay(120);
        rgb.clear();
        rgb.show();
    }
    buildUi();
    if (openCaptureFile()) {
        g_capRing = xRingbufferCreate(kCapRingBytes, RINGBUF_TYPE_NOSPLIT);
        if (g_capRing) {
            g_capOn = true;
        } else {
            Serial.printf("[bandwatch] not enough RAM for the capture buffer\n");
            g_capFile.close();
        }
    }
    lv_timer_create(uiTimerCb, kUiIntervalMs, nullptr);
    ensureWifiMonitor();
    refreshUi();
}
