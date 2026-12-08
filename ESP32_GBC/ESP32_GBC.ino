
#include <SPI.h>
#include <SPIFFS.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>
#include <esp_heap_caps.h>
#include <esp_partition.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <SHA1Builder.h>
#include <base64.h>
#include <string.h>
#include <strings.h>

#include "controller_page.h"

#define ESP32_GBC_VERSION "1.0.0"

// ================= EMULATOR CORE SETTINGS =================
//
// Walnut-CGB is a Peanut-GB derived core that adds full Game Boy Color
// support. The dual-fetch execution model (gb_run_frame_dualfetch) plus the
// 32-bit DMA path is the fast configuration used by other ESP32 ports.

#define ENABLE_SOUND 0
#define ENABLE_LCD 1
#define WALNUT_FULL_GBC_SUPPORT 1
#define WALNUT_GB_12_COLOUR 1
#define WALNUT_GB_HIGH_LCD_ACCURACY 0
#define WALNUT_GB_USE_INTRINSICS 1
#define WALNUT_GB_RGB565_BIGENDIAN 0
#define WALNUT_GB_16BIT_DMA 0
#define WALNUT_GB_32BIT_DMA 1
#define WALNUT_GB_16BIT_ALIGNED 1
#define WALNUT_GB_32BIT_ALIGNED 1

#include "walnut_cgb.h"

// ================= TFT CONFIGURATION =================

#define TFT_CS   27
#define TFT_DC   26
#define TFT_RST  25
#define TFT_SCLK 18
#define TFT_MOSI 23

// ST7735 SPI clock. The Adafruit default is 32 MHz; most 1.8" ST7735 modules
// tolerate 40 MHz, which cuts scanline push time. Lower this if you see
// corruption on a long or noisy jumper-wire setup.
#ifndef TFT_SPI_HZ
#define TFT_SPI_HZ 40000000UL
#endif

Adafruit_ST7735 tft(TFT_CS, TFT_DC, TFT_RST);

// ================= DISPLAY / RENDERING CONFIGURATION =================

#define GB_SCREEN_WIDTH    160
#define GB_SCREEN_HEIGHT   144

// The ST7735 is 160x128 in rotation 1. Crop 8 GB lines from the top and
// 8 from the bottom to keep the image centred.
#define TFT_WIDTH          160
#define TFT_HEIGHT         128
#define GB_CROP_TOP        8
#define GB_CROP_BOTTOM     8

static_assert(GB_SCREEN_WIDTH == TFT_WIDTH, "GB width must match TFT width");
static_assert(GB_SCREEN_HEIGHT == TFT_HEIGHT + GB_CROP_TOP + GB_CROP_BOTTOM,
              "Crop must exactly fit the TFT height");

// Four-level grayscale, already converted to RGB565.
static const uint16_t gbPalette[4] = {
  0xFFFF, // shade 0: white
  0xAD55, // shade 1: light grey (~#A8AAA8)
  0x52AA, // shade 2: dark grey  (~#525552)
  0x0000  // shade 3: black
};

// One scanline converted to RGB565. Static; never allocated in the callback.
static uint16_t scanlineBuffer[GB_SCREEN_WIDTH];

// Frame pacing. DMG/CGB run at ~59.73 Hz (70224 cycles / 4.194304 MHz).
// 0 = draw every frame. Increase to trade smoothness for speed on slow scenes.
#ifndef GBC_FRAME_SKIP
#define GBC_FRAME_SKIP 0
#endif
#ifndef GBC_FRAME_PACING
#define GBC_FRAME_PACING 1
#endif
#define GBC_TARGET_FRAME_US 16743UL

static uint8_t frameSkip = GBC_FRAME_SKIP;
static uint32_t frameCounter = 0;


// ================= ROM STORAGE (MEMORY-MAPPED FLASH) =================
//
// ROM_BANK_SIZE is defined by walnut_cgb.h (0x4000).
//
// The ROM is stored in a raw flash partition ("game") and memory-mapped into
// the ESP32 data address space. Every bank switch is then a normal cached
// flash read: no SPIFFS seek and no large DRAM buffer competing with the
// Wi-Fi stack. The ROM is written directly into the partition by
// tools/flash_rom.py.

static_assert(ROM_BANK_SIZE == 0x4000, "Walnut-CGB ROM bank size changed");

#define MAX_ROM_BANKS              512
#define GAME_PARTITION_LABEL       "game"
#define ROM_META_MAGIC             0x4D524247UL  // 'GBRM' little-endian
#define ROM_META_OFFSET            0x0
#define ROM_DATA_OFFSET            0x10000
#define ROM_SIGNATURE_OFFSET       0x130
#define ROM_SIGNATURE_LENGTH       32

struct RomMeta {
  uint32_t magic;
  uint32_t romSize;
  uint8_t signature[ROM_SIGNATURE_LENGTH];
  uint32_t reserved;
};

static uint32_t romBankCount = 0;
static uint32_t romSize = 0;
static const uint8_t *romMapped = nullptr;
static esp_partition_mmap_handle_t romMmapHandle = 0;

// ================= DIAGNOSTICS =================

struct RomStats {
  uint32_t romReads;
  uint64_t totalFrameUs;
  uint64_t renderTimeUs;
};

static RomStats stats;

static uint32_t reportStartMs = 0;
static uint32_t frameCount = 0;
static bool emulatorReady = false;

// ================= CARTRIDGE RAM =================
//
// Walnut-CGB can report cartridge RAM sizes of 0, 2 KiB, 8 KiB, 32 KiB,
// 64 KiB and 128 KiB. The ESP32-WROOM has no PSRAM, so cartridge RAM is
// allocated from the internal heap only when it fits with room to spare for
// the Wi-Fi/HTTP stacks. A cartridge that needs more RAM than can be
// allocated is rejected (the game cannot run) rather than silently truncated.
//
// Persistence is a separate decision: a complete transactional save needs up
// to three copies of the payload (active + temporary + backup) in SPIFFS, so
// large cartridge RAMs may run without battery saves. 32 KiB saves are always
// supported by the shipped partition layout.

static uint8_t *cartRAM = nullptr;
static uint32_t cartRAMCapacity = 0;

static constexpr uint32_t CART_RAM_HARD_LIMIT = 131072UL;  // 128 KiB (core max)
static constexpr uint32_t CART_RAM_HEAP_RESERVE = 40960UL; // room for Wi-Fi
static constexpr uint32_t CART_SAVE_STORAGE_MARGIN = 16384UL;
static bool cartSaveSupported = false;
static uint32_t cartSaveRequired = 0;

// ================= CART RAM PERSISTENCE =================
//
// Pokemon (and most battery-backed games) write their save data to cartridge
// SRAM. We keep that SRAM in cartRAM and mirror it to SPIFFS so the game's own
// in-game SAVE survives a power cycle.
//
// Every write is transactional:
//   save_<hash>.tmp -> verified -> save_<hash>.sav
// with the previous valid save moved to save_<hash>.bak until the new file is
// in place. A power loss at any point leaves at least one valid copy, and the
// next boot finishes or rolls back the interrupted transaction.

#define CART_SAVE_PREFIX           "/save_"
#define CART_SAVE_SUFFIX           ".sav"
#define CART_SAVE_TEMP_SUFFIX      ".tmp"
#define CART_SAVE_BACKUP_SUFFIX    ".bak"
#define CART_SAVE_LEGACY_TEMP_PATH "/save.tmp"
#define CART_SAVE_PATH_MAX         48
#define CART_SAVE_MAGIC            0x56534247UL  // 'GBSV' little-endian
#define CART_SAVE_VERSION          1
#define CART_SAVE_DEBOUNCE_MS      1500
#define CART_SAVE_CHUNK_BYTES      2048
#define CART_SAVE_RETRY_MS         5000

struct CartSaveHeader {
  uint32_t magic;
  uint32_t version;
  uint8_t romSignature[ROM_SIGNATURE_LENGTH];
  uint32_t dataSize;
  uint32_t reserved;
};

static uint8_t romSignature[ROM_SIGNATURE_LENGTH];
static bool cartDirty = false;
static uint32_t cartLastWriteMs = 0;
static uint32_t cartLastFlushMs = 0;
static uint32_t cartWriteSeq = 0;

enum CartSaveState : uint8_t {
  CART_SAVE_IDLE = 0,
  CART_SAVE_WRITING,
  CART_SAVE_COMMIT,
  CART_SAVE_BACKOFF
};

static CartSaveState cartSaveState = CART_SAVE_IDLE;
static File cartSaveFile;
static char cartSavePathBuf[CART_SAVE_PATH_MAX];
static char cartSaveTempPathBuf[CART_SAVE_PATH_MAX];
static uint32_t cartSaveSeq = 0;
static uint32_t cartSaveOffset = 0;
static uint32_t cartSaveTotal = 0;
static uint32_t cartSaveStartMs = 0;
static uint32_t cartRetryAfterMs = 0;

// ================= WALNUT-CGB =================

static struct gb_s gb;

// ================= WI-FI CONTROLLER =================

#ifndef WIFI_AP_SSID
#define WIFI_AP_SSID        "ESP32-GBC"
#endif

// WPA2 with a per-device password is the default. Set WIFI_AP_OPEN to 1 only
// when you deliberately want an unsecured access point (for example on an
// isolated bench). Open mode is INSECURE: anyone nearby can connect and
// control the device.
#ifndef WIFI_AP_OPEN
#define WIFI_AP_OPEN        0
#endif

// Optional compile-time credential override, used only when building with
// -DWIFI_AP_OPEN=0. No universal password is stored in this repository. When
// undefined, a per-device password is generated on first boot and persisted
// in NVS.
//   -DESP32_GBC_AP_PASSWORD='"your-own-password"'
#ifndef ESP32_GBC_AP_PASSWORD
#define ESP32_GBC_AP_PASSWORD_IS_SET 0
#else
#define ESP32_GBC_AP_PASSWORD_IS_SET 1
#endif

#define WIFI_AP_NVS_NAMESPACE     "esp32gbc"
#define WIFI_AP_NVS_PASSWORD_KEY  "ap_pass"
#define WIFI_AP_PASSWORD_MIN_LEN  8
#define WIFI_AP_PASSWORD_MAX_LEN  32
#define WIFI_AP_PASSWORD_LEN      12

#define HTTP_SERVER_PORT    80
#define WEBSOCKET_PORT      81
#define WS_DEBUG_INPUT      0
#define WS_MAX_FRAME        128
#define WS_MAX_HEADER       768

// Walnut-CGB button bits. Input is active-low in gb.direct.joypad:
// a set bit in inputMask means "pressed", so joypad = ~inputMask.
//   A 0x01, B 0x02, SELECT 0x04, START 0x08,
//   RIGHT 0x10, LEFT 0x20, UP 0x40, DOWN 0x80
static const uint8_t WS_GUID[37] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

static WebServer httpServer(HTTP_SERVER_PORT);
static WiFiServer wsServer(WEBSOCKET_PORT);

enum WsState : uint8_t {
  WS_IDLE = 0,
  WS_HANDSHAKING,
  WS_CONNECTED
};

static WsState wsState = WS_IDLE;
static WiFiClient wsClient;
static char wsHandshakeBuf[WS_MAX_HEADER];
static size_t wsHandshakeLen = 0;
static uint32_t wsHandshakeStartMs = 0;
static uint8_t wsFrameBuf[256];
static size_t wsFrameLen = 0;
static uint32_t wsLastPingMs = 0;
static uint32_t wsLastPongMs = 0;
static uint32_t wsLastRejectLogMs = 0;

static bool networkReady = false;
static bool spiffsReady = false;
static uint8_t inputMask = 0;

#if WIFI_AP_OPEN == 0
static char apPassword[WIFI_AP_PASSWORD_MAX_LEN + 1];
#endif
static char apIpText[16] = "192.168.4.1";

static void clearInputMask(const char *reason) {
  inputMask = 0;

  if (emulatorReady) {
    gb.direct.joypad = 0xFF;
  }

  if (reason != nullptr) {
    Serial.printf("[INPUT] cleared (%s)\n", reason);
  }
}

static void setInputMask(uint8_t mask) {
  if (mask == inputMask) {
    return;
  }

  inputMask = mask;

  if (emulatorReady) {
    gb.direct.joypad = (uint8_t)~inputMask;
  }

#if WS_DEBUG_INPUT
  Serial.printf("[INPUT] mask 0x%02X\n", inputMask);
#endif
}

static bool wsSendFrame(uint8_t opcode, const uint8_t *payload, size_t len) {
  if (wsState != WS_CONNECTED || !wsClient.connected() || len > 125) {
    return false;
  }

  uint8_t header[2];
  header[0] = (uint8_t)(0x80 | (opcode & 0x0F));
  header[1] = (uint8_t)len;

  if (wsClient.write(header, 2) != 2) {
    return false;
  }

  if (len && wsClient.write(payload, len) != len) {
    return false;
  }

  return true;
}

static bool wsExtractHeader(const char *request, const char *name,
                            char *out, size_t outSize) {
  out[0] = '\0';

  const size_t nameLen = strlen(name);
  const char *line = request;

  while (line && *line) {
    const char *lineEnd = strstr(line, "\r\n");
    if (lineEnd == nullptr) {
      lineEnd = line + strlen(line);
    }

    if ((size_t)(lineEnd - line) > nameLen &&
        line[nameLen] == ':' &&
        strncasecmp(line, name, nameLen) == 0) {

      const char *value = line + nameLen + 1;
      while (value < lineEnd && (*value == ' ' || *value == '\t')) {
        value++;
      }

      size_t n = 0;
      while (value < lineEnd && *value != '\r' && *value != '\n' &&
             n + 1 < outSize) {
        out[n++] = *value++;
      }

      out[n] = '\0';
      return n > 0;
    }

    if (*lineEnd == '\0') {
      break;
    }

    line = lineEnd + 2;
  }

  return false;
}

static bool wsValueContains(const char *value, const char *token) {
  const size_t tokenLen = strlen(token);

  if (tokenLen == 0) {
    return true;
  }

  for (const char *p = value; *p; p++) {
    if (strncasecmp(p, token, tokenLen) == 0) {
      return true;
    }
  }

  return false;
}

// Browsers send Origin on WebSocket upgrades. Native/CLI clients may omit it.
// When present, only allow the controller page origin served by this AP.
static bool wsOriginAllowed(const char *origin) {
  if (origin == nullptr || origin[0] == '\0') {
    return true;
  }

  const char *authority = nullptr;

  if (strncasecmp(origin, "http://", 7) == 0) {
    authority = origin + 7;
  } else if (strncasecmp(origin, "https://", 8) == 0) {
    authority = origin + 8;
  } else {
    return false;
  }

  const char *slash = strchr(authority, '/');
  size_t hostLen = slash ? (size_t)(slash - authority) : strlen(authority);
  const char *colon = (const char *)memchr(authority, ':', hostLen);

  if (colon != nullptr) {
    hostLen = (size_t)(colon - authority);
  }

  if (hostLen == 0 || hostLen >= sizeof(apIpText)) {
    return false;
  }

  char host[sizeof(apIpText)];
  memcpy(host, authority, hostLen);
  host[hostLen] = '\0';

  return strcasecmp(host, apIpText) == 0;
}

static void wsDisconnect(const char *reason, bool sendClose);

static void wsRejectHandshake(const char *status, const char *reason) {
  if (wsClient.connected()) {
    const char *body = "WebSocket upgrade rejected\n";
    wsClient.printf(
      "HTTP/1.1 %s\r\n"
      "Connection: close\r\n"
      "Content-Type: text/plain\r\n"
      "Content-Length: %u\r\n"
      "\r\n"
      "%s",
      status,
      (unsigned)strlen(body),
      body
    );
  }

  wsDisconnect(reason, false);
}

static void wsDisconnect(const char *reason, bool sendClose) {
  if (sendClose && wsState == WS_CONNECTED) {
    const uint8_t normalClose[2] = {0x03, 0xE8};
    wsSendFrame(0x08, normalClose, sizeof(normalClose));
  }

  wsClient.stop();
  wsState = WS_IDLE;
  wsHandshakeLen = 0;
  wsFrameLen = 0;

  Serial.printf("[WS] client disconnected (%s)\n",
                reason ? reason : "unknown");

  clearInputMask(reason);
}

static void wsCompleteHandshake() {
  char key[64];
  char value[96];

  if (strncmp(wsHandshakeBuf, "GET ", 4) != 0) {
    wsRejectHandshake("405 Method Not Allowed", "websocket upgrade is not GET");
    return;
  }

  if (!wsExtractHeader(wsHandshakeBuf, "Upgrade", value, sizeof(value)) ||
      !wsValueContains(value, "websocket")) {
    wsRejectHandshake("400 Bad Request", "missing websocket upgrade header");
    return;
  }

  if (!wsExtractHeader(wsHandshakeBuf, "Connection", value, sizeof(value)) ||
      !wsValueContains(value, "upgrade")) {
    wsRejectHandshake("400 Bad Request", "missing connection upgrade header");
    return;
  }

  if (!wsExtractHeader(wsHandshakeBuf, "Sec-WebSocket-Version", value,
                       sizeof(value)) ||
      strcmp(value, "13") != 0) {
    wsRejectHandshake("426 Upgrade Required", "unsupported websocket version");
    return;
  }

  if (!wsExtractHeader(wsHandshakeBuf, "Sec-WebSocket-Key", key, sizeof(key)) ||
      strlen(key) < 16 || strlen(key) > 48) {
    wsRejectHandshake("400 Bad Request", "missing or invalid websocket key");
    return;
  }

  if (wsExtractHeader(wsHandshakeBuf, "Origin", value, sizeof(value)) &&
      !wsOriginAllowed(value)) {
    wsRejectHandshake("403 Forbidden", "websocket origin rejected");
    return;
  }

  SHA1Builder sha;
  sha.begin();
  sha.add((const uint8_t *)key, strlen(key));
  sha.add(WS_GUID, sizeof(WS_GUID) - 1);
  sha.calculate();

  uint8_t digest[20];
  sha.getBytes(digest);

  String accept = base64::encode(digest, sizeof(digest));

  wsClient.print(F("HTTP/1.1 101 Switching Protocols\r\n"
                   "Upgrade: websocket\r\n"
                   "Connection: Upgrade\r\n"
                   "Sec-WebSocket-Accept: "));
  wsClient.print(accept);
  wsClient.print(F("\r\n\r\n"));

  wsState = WS_CONNECTED;
  wsHandshakeLen = 0;
  wsFrameLen = 0;
  wsLastPingMs = millis();
  wsLastPongMs = millis();

  clearInputMask("new controller connected");

  Serial.print("[WS] client connected: ");
  Serial.println(wsClient.remoteIP());
}

static int wsHexNibble(uint8_t c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static void wsHandleFrame(uint8_t opcode, const uint8_t *payload, size_t len) {
  switch (opcode) {
    case 0x02:  // Binary control packet: one byte pressed-button mask.
      if (len >= 1) {
        setInputMask(payload[0]);
      }
      break;

    case 0x01:  // Optional debug text packet: two hex digits.
      if (len == 2) {
        int hi = wsHexNibble(payload[0]);
        int lo = wsHexNibble(payload[1]);
        if (hi >= 0 && lo >= 0) {
          setInputMask((uint8_t)((hi << 4) | lo));
        }
      }
      break;

    case 0x08:  // Close
      wsDisconnect("client closed connection", true);
      break;

    case 0x09:  // Ping
      wsSendFrame(0x0A, payload, len);
      break;

    case 0x0A:  // Pong
      wsLastPongMs = millis();
      break;

    default:
      break;
  }
}

static bool wsParseOneFrame() {
  if (wsFrameLen < 2) {
    return false;
  }

  const uint8_t b0 = wsFrameBuf[0];
  const uint8_t b1 = wsFrameBuf[1];

  if ((b0 & 0x70) != 0) {
    wsDisconnect("reserved websocket bits set", true);
    return false;
  }

  const bool fin = (b0 & 0x80) != 0;
  const uint8_t opcode = b0 & 0x0F;
  const bool isControl = (opcode & 0x08) != 0;
  const bool masked = (b1 & 0x80) != 0;
  uint32_t len = b1 & 0x7F;
  size_t pos = 2;

  if (opcode == 0x00) {
    wsDisconnect("fragmented websocket frames unsupported", true);
    return false;
  }

  if (isControl) {
    if (opcode != 0x08 && opcode != 0x09 && opcode != 0x0A) {
      wsDisconnect("unsupported websocket control opcode", true);
      return false;
    }
    if (!fin) {
      wsDisconnect("fragmented websocket control frame", true);
      return false;
    }
  } else if (opcode != 0x01 && opcode != 0x02) {
    wsDisconnect("unsupported websocket data opcode", true);
    return false;
  }

  if (len == 126) {
    if (wsFrameLen < 4) {
      return false;
    }
    len = ((uint32_t)wsFrameBuf[2] << 8) | wsFrameBuf[3];
    pos = 4;
  } else if (len == 127) {
    wsDisconnect("64-bit websocket frame rejected", true);
    return false;
  }

  if (isControl && len > 125) {
    wsDisconnect("oversized websocket control frame", true);
    return false;
  }

  if (!masked) {
    wsDisconnect("unmasked client frame", true);
    return false;
  }

  if (wsFrameLen < pos + 4) {
    return false;
  }

  const uint8_t maskKey[4] = {
    wsFrameBuf[pos + 0],
    wsFrameBuf[pos + 1],
    wsFrameBuf[pos + 2],
    wsFrameBuf[pos + 3]
  };
  pos += 4;

  if (len > WS_MAX_FRAME) {
    wsDisconnect("websocket frame too large", true);
    return false;
  }

  if (wsFrameLen < pos + len) {
    return false;
  }

  uint8_t payload[WS_MAX_FRAME];
  for (uint32_t i = 0; i < len; i++) {
    payload[i] = wsFrameBuf[pos + i] ^ maskKey[i & 3];
  }

  const size_t consumed = pos + len;
  memmove(wsFrameBuf, wsFrameBuf + consumed, wsFrameLen - consumed);
  wsFrameLen -= consumed;

  if (!fin || opcode == 0x00) {
    wsDisconnect("fragmented websocket frames unsupported", true);
    return false;
  }

  wsHandleFrame(opcode, payload, len);

  return wsState == WS_CONNECTED && wsFrameLen >= 2;
}

static void serviceWebSocket() {
  if (!networkReady) {
    return;
  }

  if (wsServer.hasClient()) {
    WiFiClient incoming = wsServer.accept();

    if (incoming) {
      if (wsState != WS_IDLE) {
        incoming.stop();

        if (millis() - wsLastRejectLogMs >= 5000) {
          wsLastRejectLogMs = millis();
          Serial.println("[WS] extra client rejected (single controller policy)");
        }
      } else {
        incoming.setNoDelay(true);
        wsClient = incoming;
        wsState = WS_HANDSHAKING;
        wsHandshakeLen = 0;
        wsHandshakeStartMs = millis();
        Serial.println("[WS] client TCP connected, waiting for handshake");
      }
    }
  }

  if (wsState == WS_HANDSHAKING) {
    while (wsClient.available() > 0 &&
           wsHandshakeLen < sizeof(wsHandshakeBuf) - 1) {
      int ch = wsClient.read();
      if (ch < 0) {
        break;
      }

      wsHandshakeBuf[wsHandshakeLen++] = (char)ch;

      if (wsHandshakeLen >= 4 &&
          memcmp(wsHandshakeBuf + wsHandshakeLen - 4, "\r\n\r\n", 4) == 0) {
        break;
      }
    }

    wsHandshakeBuf[wsHandshakeLen] = '\0';

    if (wsHandshakeLen >= 4 &&
        memcmp(wsHandshakeBuf + wsHandshakeLen - 4, "\r\n\r\n", 4) == 0) {
      wsCompleteHandshake();
    } else if (wsHandshakeLen >= sizeof(wsHandshakeBuf) - 1) {
      wsDisconnect("websocket handshake too large", false);
    } else if (!wsClient.connected() ||
               millis() - wsHandshakeStartMs > 3000) {
      wsDisconnect("websocket handshake timeout", false);
    }

    return;
  }

  if (wsState != WS_CONNECTED) {
    return;
  }

  if (!wsClient.connected()) {
    wsDisconnect("TCP connection closed", false);
    return;
  }

  const uint32_t now = millis();

  if (now - wsLastPingMs >= 15000) {
    wsSendFrame(0x09, nullptr, 0);
    wsLastPingMs = now;

    if (now - wsLastPongMs > 45000) {
      wsDisconnect("websocket heartbeat timeout", true);
      return;
    }
  }

  // Read a bounded amount per emulated frame so networking cannot starve
  // the emulator loop.
  int budget = 96;
  while (budget-- > 0 && wsClient.available() > 0) {
    int ch = wsClient.read();
    if (ch < 0) {
      break;
    }

    if (wsFrameLen >= sizeof(wsFrameBuf)) {
      wsDisconnect("websocket receive overflow", true);
      return;
    }

    wsFrameBuf[wsFrameLen++] = (uint8_t)ch;
  }

  while (wsState == WS_CONNECTED && wsParseOneFrame()) {
    // Consume all complete frames currently buffered.
  }
}

static void serviceNetwork() {
  if (!networkReady) {
    return;
  }

  httpServer.handleClient();
  serviceWebSocket();
}

static void logMac(const uint8_t *mac) {
  Serial.printf("%02X:%02X:%02X:%02X:%02X:%02X",
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static void onWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  switch (event) {
    case ARDUINO_EVENT_WIFI_AP_START:
      Serial.println("[WiFi] event: AP started");
      break;

    case ARDUINO_EVENT_WIFI_AP_STOP:
      Serial.println("[WiFi] event: AP stopped");
      break;

    case ARDUINO_EVENT_WIFI_AP_STACONNECTED:
      Serial.print("[WiFi] event: station connected ");
      logMac(info.wifi_ap_staconnected.mac);
      Serial.println();
      break;

    case ARDUINO_EVENT_WIFI_AP_STADISCONNECTED:
      Serial.print("[WiFi] event: station disconnected ");
      logMac(info.wifi_ap_stadisconnected.mac);
      Serial.printf(" reason=%u\n",
                    (unsigned)info.wifi_ap_stadisconnected.reason);
      break;

    case ARDUINO_EVENT_WIFI_AP_STAIPASSIGNED:
      Serial.println("[WiFi] event: station got IP");
      break;

    default:
      break;
  }
}

#if WIFI_AP_OPEN == 0
static bool generateApPassword(char *out, size_t outSize) {
  static const char alphabet[] =
    "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";

  if (outSize < WIFI_AP_PASSWORD_LEN + 1) {
    return false;
  }

  for (size_t i = 0; i < WIFI_AP_PASSWORD_LEN; i++) {
    out[i] = alphabet[esp_random() % (sizeof(alphabet) - 1)];
  }

  out[WIFI_AP_PASSWORD_LEN] = '\0';
  return true;
}

static bool loadOrCreateApPassword() {
  apPassword[0] = '\0';

#if ESP32_GBC_AP_PASSWORD_IS_SET
  const char *configured = ESP32_GBC_AP_PASSWORD;
  const size_t len = strlen(configured);

  if (len < WIFI_AP_PASSWORD_MIN_LEN || len > WIFI_AP_PASSWORD_MAX_LEN) {
    Serial.println("[WiFi] ERROR: ESP32_GBC_AP_PASSWORD must be 8-32 chars; AP disabled");
    return false;
  }

  memcpy(apPassword, configured, len + 1);
  Serial.println("[WiFi] using compile-time AP password");
  return true;
#else
  Preferences prefs;

  if (!prefs.begin(WIFI_AP_NVS_NAMESPACE, false)) {
    Serial.println("[WiFi] ERROR: NVS unavailable; cannot load AP password");
    return false;
  }

  const size_t storedLen = prefs.getString(
    WIFI_AP_NVS_PASSWORD_KEY, apPassword, sizeof(apPassword)
  );

  if (storedLen >= WIFI_AP_PASSWORD_MIN_LEN &&
      storedLen <= WIFI_AP_PASSWORD_MAX_LEN) {
    prefs.end();
    Serial.println("[WiFi] using stored per-device AP password");
    return true;
  }

  if (!generateApPassword(apPassword, sizeof(apPassword))) {
    prefs.end();
    Serial.println("[WiFi] ERROR: password generation failed; AP disabled");
    return false;
  }

  if (prefs.putString(WIFI_AP_NVS_PASSWORD_KEY, apPassword) !=
      WIFI_AP_PASSWORD_LEN) {
    prefs.end();
    apPassword[0] = '\0';
    Serial.println("[WiFi] ERROR: could not persist AP password; AP disabled");
    return false;
  }

  prefs.end();
  Serial.println("[WiFi] generated a new per-device AP password (stored in NVS)");
  return true;
#endif
}
#endif  // WIFI_AP_OPEN == 0

static void setupNetwork() {
  const size_t freeBeforeWifi = ESP.getFreeHeap();
  const size_t internalBeforeWifi =
    heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  const size_t largestBeforeWifi =
    heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);

  Serial.printf("[WiFi] AP starting (free heap %lu, internal %lu, "
                "largest internal %lu)...\n",
                (unsigned long)freeBeforeWifi,
                (unsigned long)internalBeforeWifi,
                (unsigned long)largestBeforeWifi);

  // Never risk the emulator's heap for the optional controller link.
  if (freeBeforeWifi < 50000) {
    Serial.println("[WiFi] skipped: not enough free heap; emulator continues");
    return;
  }

  WiFi.persistent(false);
  WiFi.onEvent(onWiFiEvent);

  if (!WiFi.mode(WIFI_AP)) {
    Serial.println("[WiFi] mode(WIFI_AP) FAILED; emulator continues without controller");
    return;
  }

  IPAddress localIp(192, 168, 4, 1);
  IPAddress gateway(192, 168, 4, 1);
  IPAddress subnet(255, 255, 255, 0);

  if (!WiFi.softAPConfig(localIp, gateway, subnet)) {
    Serial.println("[WiFi] softAPConfig failed; using default AP settings");
  }

#if WIFI_AP_OPEN
  Serial.println("[WiFi] WARNING: open AP with no password; this is INSECURE");
  const bool apStarted = WiFi.softAP(WIFI_AP_SSID, (const char *)NULL, 1, 0, 4);
#else
  if (!loadOrCreateApPassword()) {
    Serial.println("[WiFi] refusing to start an unprotected fallback AP");
    return;
  }

  const bool apStarted = WiFi.softAP(WIFI_AP_SSID, apPassword, 1, 0, 4);
#endif

  if (!apStarted) {
    Serial.println("[WiFi] AP start FAILED; not falling back to open mode");
    return;
  }

  WiFi.setSleep(false);

  const String apIp = WiFi.softAPIP().toString();

  if (apIp.length() > 0 && apIp != "0.0.0.0") {
    snprintf(apIpText, sizeof(apIpText), "%s", apIp.c_str());
  }

  httpServer.on("/", HTTP_GET, []() {
    httpServer.sendHeader("Cache-Control",
                          "no-store, no-cache, must-revalidate, max-age=0");
    httpServer.sendHeader("Connection", "close");
    httpServer.send_P(200, "text/html", CONTROLLER_PAGE);
  });

  httpServer.onNotFound([]() {
    httpServer.send(404, "text/plain", "Not found");
  });

  httpServer.begin();
  wsServer.begin();
  wsServer.setNoDelay(true);

  networkReady = true;

  Serial.println("[WiFi] AP started");
  Serial.print("[WiFi] SSID: ");
  Serial.println(WIFI_AP_SSID);
#if WIFI_AP_OPEN
  Serial.println("[WiFi] Security: OPEN (no password)");
#else
  Serial.println("[WiFi] Security: WPA2-PSK");
  Serial.printf("[WiFi] AP password: %s\n", apPassword);
#endif
  Serial.print("[WiFi] IP: ");
  Serial.println(apIpText);
  Serial.printf("[WiFi] Controller URL: http://%s\n", apIpText);
  Serial.printf("[WiFi] WebSocket URL: ws://%s:81\n", apIpText);
  Serial.println("[HTTP] server started on port 80");
  Serial.println("[WS] server started on port 81");
  Serial.printf("[WiFi] free heap after AP start: %lu (internal %lu, "
                "largest internal %lu)\n",
                (unsigned long)ESP.getFreeHeap(),
                (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

// ================= ROM STORAGE =================

bool initRomStorage() {
  const esp_partition_t *part = esp_partition_find_first(
    ESP_PARTITION_TYPE_DATA,
    ESP_PARTITION_SUBTYPE_ANY,
    GAME_PARTITION_LABEL
  );

  if (part == nullptr) {
    Serial.println("ROM partition 'game' not found! Check partitions.csv");
    return false;
  }

  RomMeta meta;

  // The ROM is written straight into the raw partition by
  // tools/flash_rom.py. Metadata is written last and acts as the validity
  // marker, so a partially written ROM is never mapped.
  if (esp_partition_read(part, ROM_META_OFFSET, &meta,
                         sizeof(meta)) != ESP_OK ||
      meta.magic != ROM_META_MAGIC ||
      meta.romSize < ROM_SIGNATURE_OFFSET + ROM_SIGNATURE_LENGTH ||
      meta.romSize > (uint32_t)MAX_ROM_BANKS * ROM_BANK_SIZE ||
      (uint64_t)ROM_DATA_OFFSET + meta.romSize > part->size) {
    Serial.println("ROM not found or metadata is invalid.");
    Serial.println("Flash one with:");
    Serial.println("  python tools/flash_rom.py --port <PORT> game.gb");
    return false;
  }

  uint8_t flashSignature[ROM_SIGNATURE_LENGTH];

  if (esp_partition_read(part, ROM_DATA_OFFSET + ROM_SIGNATURE_OFFSET,
                         flashSignature, sizeof(flashSignature)) != ESP_OK ||
      memcmp(flashSignature, meta.signature,
             ROM_SIGNATURE_LENGTH) != 0) {
    Serial.println("ROM signature mismatch; re-flash the ROM.");
    return false;
  }

  romSize = meta.romSize;
  romBankCount = (romSize + ROM_BANK_SIZE - 1) / ROM_BANK_SIZE;
  memcpy(romSignature, meta.signature, ROM_SIGNATURE_LENGTH);

  Serial.printf(
    "ROM found in flash: %lu bytes (%lu banks)\n",
    (unsigned long)romSize,
    (unsigned long)romBankCount
  );

  const void *mapped = nullptr;
  esp_err_t err = esp_partition_mmap(
    part,
    ROM_DATA_OFFSET,
    romSize,
    ESP_PARTITION_MMAP_DATA,
    &mapped,
    &romMmapHandle
  );

  if (err != ESP_OK || mapped == nullptr) {
    Serial.printf("ROM mmap FAILED: 0x%x\n", err);
    return false;
  }

  romMapped = (const uint8_t *)mapped;

  Serial.printf("ROM mapped at %p (%lu bytes)\n",
                romMapped, (unsigned long)romSize);

  return true;
}

// ================= ROM READ CALLBACKS =================
//
// Walnut-CGB asks the front-end for 8, 16 and 32-bit reads. The ROM lives in
// memory-mapped flash, so an aligned pointer read is a cached flash access.
// Unaligned addresses fall back to byte assembly because ESP32 data-bus
// longs must be naturally aligned.

static inline uint8_t romByteAt(const uint_fast32_t address) {
  if (address >= romSize) {
    return 0xFF;
  }
  return romMapped[address];
}

uint8_t romRead(struct gb_s *gb,
                 const uint_fast32_t address) {
  (void)gb;
  stats.romReads++;
  return romByteAt(address);
}

uint16_t romRead16(struct gb_s *gb,
                   const uint_fast32_t address) {
  (void)gb;
  stats.romReads += 2;

  if ((uint64_t)address + 1 < romSize) {
    const uint8_t *p = romMapped + address;
    if (((uintptr_t)p & 1) == 0) {
      return *(const uint16_t *)p;
    }
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
  }

  return (uint16_t)romByteAt(address) |
         ((uint16_t)romByteAt(address + 1) << 8);
}

uint32_t romRead32(struct gb_s *gb,
                   const uint_fast32_t address) {
  (void)gb;
  stats.romReads += 4;

  if ((uint64_t)address + 3 < romSize) {
    const uint8_t *p = romMapped + address;
    if (((uintptr_t)p & 3) == 0) {
      return *(const uint32_t *)p;
    }
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
  }

  return (uint32_t)romByteAt(address) |
         ((uint32_t)romByteAt(address + 1) << 8) |
         ((uint32_t)romByteAt(address + 2) << 16) |
         ((uint32_t)romByteAt(address + 3) << 24);
}

// ================= CART RAM PERSISTENCE =================

static uint32_t cartSaveSize() {
  return cartSaveSupported ? cartSaveRequired : 0;
}

// Resolve the cartridge RAM size once, after gb_init(). The RAM itself is
// allocated from the heap (never truncated). Persistence is enabled only when
// the SPIFFS partition can hold the full transactional save (active, temporary
// and backup copies).
static bool allocateCartRAM(uint32_t size) {
  if (cartRAM != nullptr) {
    free(cartRAM);
    cartRAM = nullptr;
    cartRAMCapacity = 0;
  }

  if (size == 0) {
    return true;
  }

  if (size > CART_RAM_HARD_LIMIT) {
    Serial.printf("[CART] ERROR: cartridge RAM is %u bytes; core limit is %u bytes\n",
                  (unsigned)size, (unsigned)CART_RAM_HARD_LIMIT);
    return false;
  }

  if (ESP.getFreeHeap() < size + CART_RAM_HEAP_RESERVE) {
    Serial.printf("[CART] ERROR: %u bytes of cartridge RAM would leave too little heap (free %u)\n",
                  (unsigned)size, (unsigned)ESP.getFreeHeap());
    return false;
  }

  cartRAM = (uint8_t *)malloc(size);
  if (cartRAM == nullptr) {
    Serial.printf("[CART] ERROR: could not allocate %u bytes of cartridge RAM (largest block %u)\n",
                  (unsigned)size,
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    return false;
  }

  cartRAMCapacity = size;
  memset(cartRAM, 0xFF, size);
  return true;
}

static bool cartSaveStorageFits(uint32_t size) {
  if (!spiffsReady || size == 0) {
    return false;
  }

  // Peak usage during commit is roughly active + temporary + backup.
  const uint64_t needed =
    (uint64_t)size * 3ULL + CART_SAVE_STORAGE_MARGIN;

  return needed <= (uint64_t)SPIFFS.totalBytes();
}

static bool initCartSaveCapacity() {
  size_t size = 0;
  cartSaveRequired = 0;
  cartSaveSupported = false;

  if (gb_get_save_size_s(&gb, &size) != 0) {
    Serial.println("[SAVE] ERROR: ROM reports an invalid cartridge RAM size");
    Serial.println("[SAVE] persistence disabled");
    return false;
  }

  if (!allocateCartRAM((uint32_t)size)) {
    Serial.println("[CART] game cannot run without its cartridge RAM");
    return false;
  }

  if (size == 0) {
    cartSaveSupported = true;
    Serial.println("[SAVE] cartridge has no battery-backed RAM");
    return true;
  }

  cartSaveRequired = (uint32_t)size;
  Serial.printf("[CART] cartridge RAM: %u bytes allocated\n",
                (unsigned)size);

  if (!cartSaveStorageFits(cartSaveRequired)) {
    Serial.printf("[SAVE] persistence disabled: %u-byte save does not fit the SPIFFS partition\n",
                  (unsigned)cartSaveRequired);
    Serial.println("[SAVE] the game will run, but progress will not survive power-off");
    return true;
  }

  cartSaveSupported = true;
  Serial.printf("[SAVE] persistence enabled (%u bytes)\n",
                (unsigned)size);
  return true;
}

static void cartSavePathFor(const char *suffix,
                            char *buffer, size_t bufferSize) {
  uint32_t hash = 2166136261UL;  // FNV-1a over the ROM signature.

  for (size_t i = 0; i < ROM_SIGNATURE_LENGTH; i++) {
    hash ^= romSignature[i];
    hash *= 16777619UL;
  }

  snprintf(buffer, bufferSize, CART_SAVE_PREFIX "%08lX%s",
           (unsigned long)hash, suffix);
}

static void cartSavePath(char *buffer, size_t bufferSize) {
  cartSavePathFor(CART_SAVE_SUFFIX, buffer, bufferSize);
}

static void cartSaveTempPath(char *buffer, size_t bufferSize) {
  cartSavePathFor(CART_SAVE_TEMP_SUFFIX, buffer, bufferSize);
}

static void cartSaveBackupPath(char *buffer, size_t bufferSize) {
  cartSavePathFor(CART_SAVE_BACKUP_SUFFIX, buffer, bufferSize);
}

static bool cartSaveHeaderValid(const CartSaveHeader &header,
                                uint32_t expectedSize) {
  return header.magic == CART_SAVE_MAGIC &&
         header.version == CART_SAVE_VERSION &&
         header.dataSize == expectedSize &&
         memcmp(header.romSignature, romSignature,
                ROM_SIGNATURE_LENGTH) == 0;
}

// A file is a valid save only when the header, ROM signature and exact
// payload length all match. Temporary and backup names are never accepted as
// active save files by the loader.
static bool cartSaveFileValid(const char *path, uint32_t expectedSize) {
  if (!spiffsReady || expectedSize == 0) {
    return false;
  }

  File file = SPIFFS.open(path, "r");

  if (!file) {
    return false;
  }

  CartSaveHeader header;
  bool valid = false;

  if (file.read((uint8_t *)&header, sizeof(header)) == sizeof(header) &&
      cartSaveHeaderValid(header, expectedSize)) {
    valid = file.size() == (size_t)sizeof(header) + expectedSize;
  }

  file.close();
  return valid;
}

// Move a verified source file into the active slot while preserving the old
// active save in the backup slot until the rename succeeds.
static bool commitCartSaveFile(const char *source,
                               const char *activePath,
                               const char *backupPath,
                               uint32_t expectedSize) {
  const bool activeValid = cartSaveFileValid(activePath, expectedSize);
  const bool activeExists = SPIFFS.exists(activePath);

  if (activeValid) {
    // The active save is at least as new as any leftover backup, so the old
    // backup slot can be reused. The active file itself is moved, not erased.
    if (SPIFFS.exists(backupPath) && !SPIFFS.remove(backupPath)) {
      return false;
    }
  } else if (activeExists) {
    // An invalid active file cannot be loaded. Keep any valid backup.
    if (!SPIFFS.remove(activePath)) {
      return false;
    }
  }

  if (activeValid) {
    if (!SPIFFS.rename(activePath, backupPath)) {
      return false;
    }
  }

  if (!SPIFFS.rename(source, activePath)) {
    // Roll back immediately when possible. The backup is never deleted here.
    if (activeValid && !SPIFFS.exists(activePath)) {
      if (!SPIFFS.rename(backupPath, activePath)) {
        Serial.println("[SAVE] CRITICAL: rollback failed; backup retained");
      }
    }
    return false;
  }

  // A complete replacement now exists. The previous save is no longer needed.
  if (SPIFFS.exists(backupPath)) {
    SPIFFS.remove(backupPath);
  }

  return true;
}

static void recoverCartSave() {
  if (!spiffsReady || !cartSaveSupported) {
    return;
  }

  const uint32_t expectedSize = cartSaveSize();

  if (expectedSize == 0) {
    return;
  }

  char activePath[CART_SAVE_PATH_MAX];
  char tempPath[CART_SAVE_PATH_MAX];
  char backupPath[CART_SAVE_PATH_MAX];

  cartSavePath(activePath, sizeof(activePath));
  cartSaveTempPath(tempPath, sizeof(tempPath));
  cartSaveBackupPath(backupPath, sizeof(backupPath));

  const bool tempValid = cartSaveFileValid(tempPath, expectedSize);

  // A complete temporary file means the previous commit was interrupted after
  // the new payload was fully written. Finish that transaction first.
  if (tempValid) {
    Serial.println("[SAVE] found complete temporary save; finishing interrupted commit");

    if (commitCartSaveFile(tempPath, activePath, backupPath, expectedSize)) {
      Serial.println("[SAVE] interrupted save transaction recovered");
      return;
    }

    Serial.println("[SAVE] temporary save promotion failed; preserving copies");
  }

  if (cartSaveFileValid(activePath, expectedSize)) {
    if (!tempValid) {
      if (SPIFFS.exists(tempPath)) {
        SPIFFS.remove(tempPath);
      }
      if (SPIFFS.exists(backupPath)) {
        SPIFFS.remove(backupPath);
      }
    }

    Serial.println("[SAVE] active save is valid");
    return;
  }

  if (cartSaveFileValid(backupPath, expectedSize)) {
    Serial.println("[SAVE] active save missing/corrupt; restoring backup");

    if (SPIFFS.exists(activePath) && !SPIFFS.remove(activePath)) {
      Serial.println("[SAVE] could not remove invalid active save");
      return;
    }

    if (SPIFFS.rename(backupPath, activePath)) {
      Serial.println("[SAVE] backup restored");
      if (!tempValid && SPIFFS.exists(tempPath)) {
        SPIFFS.remove(tempPath);
      }
    } else {
      Serial.println("[SAVE] backup restore FAILED; backup left intact");
    }

    return;
  }

  if (!tempValid) {
    if (SPIFFS.exists(activePath)) {
      SPIFFS.remove(activePath);
    }
    if (SPIFFS.exists(tempPath)) {
      SPIFFS.remove(tempPath);
    }
    if (SPIFFS.exists(backupPath)) {
      SPIFFS.remove(backupPath);
    }
    Serial.println("[SAVE] no valid save found; starting fresh");
  } else {
    Serial.println("[SAVE] no active save; complete temporary save retained");
  }
}

static void loadCartRAM() {

  if (!spiffsReady) {
    Serial.println("[SAVE] SPIFFS unavailable; save persistence disabled");
    return;
  }

  if (!cartSaveSupported) {
    Serial.printf("[SAVE] persistence disabled; game runs with %u bytes of cartridge RAM\n",
                  (unsigned)cartRAMCapacity);
    return;
  }

  const uint32_t saveSize = cartSaveSize();

  if (saveSize == 0) {
    Serial.println("[SAVE] cartridge has no battery-backed RAM; nothing to load");
    return;
  }

  recoverCartSave();

  char savePath[CART_SAVE_PATH_MAX];
  cartSavePath(savePath, sizeof(savePath));

  File file = SPIFFS.open(savePath, "r");

  if (!file) {
    Serial.printf("[SAVE] no save file for this ROM (%s); starting fresh\n",
                  savePath);
    return;
  }

  CartSaveHeader header;
  const size_t headerRead = file.read((uint8_t *)&header, sizeof(header));
  const size_t expectedFileSize =
    (size_t)sizeof(header) + (size_t)saveSize;

  if (headerRead != sizeof(header) ||
      !cartSaveHeaderValid(header, saveSize) ||
      file.size() != expectedFileSize) {
    Serial.println("[SAVE] save file invalid, truncated, or for another ROM; ignored");
    file.close();
    return;
  }

  const size_t dataRead = file.read(cartRAM, saveSize);
  file.close();


  Serial.printf("[SAVE] loaded %u of %u bytes\n",
                (unsigned)dataRead,
                (unsigned)saveSize);
}

// Automatic compaction used to format SPIFFS and restore only the active save
// from RAM. A power loss during formatting or restoration could destroy every
// user save, so this firmware disables destructive maintenance entirely.
static void compactSpiffsIfNeeded() {
  if (!spiffsReady) {
    return;
  }

  size_t fileBytes = 0;
  File dir = SPIFFS.open("/");

  if (!dir) {
    return;
  }

  File entry = dir.openNextFile();

  while (entry) {
    fileBytes += entry.size();
    entry.close();
    entry = dir.openNextFile();
  }

  dir.close();

  const size_t used = SPIFFS.usedBytes();

  if (used > fileBytes + (128UL * 1024UL)) {
    Serial.printf(
      "[SPIFFS] allocated %lu, live files %lu; automatic compaction disabled to protect saves\n",
      (unsigned long)used,
      (unsigned long)fileBytes
    );
  }
}

static void abortCartSave(const char *reason) {
  if (cartSaveFile) {
    cartSaveFile.close();
  }

  if (spiffsReady && cartSaveTempPathBuf[0] != '\0') {
    SPIFFS.remove(cartSaveTempPathBuf);
  }

  cartSaveState = CART_SAVE_BACKOFF;
  cartRetryAfterMs = millis() + CART_SAVE_RETRY_MS;

  Serial.printf("[SAVE] %s failed; retry in %u s\n",
                reason,
                (unsigned)(CART_SAVE_RETRY_MS / 1000));
}

static bool beginCartSave() {
  const uint32_t saveSize = cartSaveSize();

  if (saveSize == 0 || !spiffsReady) {
    cartDirty = false;
    return false;
  }

  CartSaveHeader header;
  memset(&header, 0, sizeof(header));
  header.magic = CART_SAVE_MAGIC;
  header.version = CART_SAVE_VERSION;
  memcpy(header.romSignature, romSignature, ROM_SIGNATURE_LENGTH);
  header.dataSize = saveSize;

  cartSavePath(cartSavePathBuf, sizeof(cartSavePathBuf));
  cartSaveTempPath(cartSaveTempPathBuf, sizeof(cartSaveTempPathBuf));

  cartSaveFile = SPIFFS.open(cartSaveTempPathBuf, "w");

  if (!cartSaveFile) {
    abortCartSave("open");
    return false;
  }

  if (cartSaveFile.write((const uint8_t *)&header,
                         sizeof(header)) != sizeof(header)) {
    abortCartSave("header write");
    return false;
  }

  cartSaveOffset = 0;
  cartSaveTotal = saveSize;
  cartSaveSeq = cartWriteSeq;
  cartSaveStartMs = millis();
  cartSaveState = CART_SAVE_WRITING;

  return true;
}

// Write the save in small chunks across frames so a 32 KB save does not
// freeze the game. The previous save stays intact until the final commit.
static void serviceSave() {
  switch (cartSaveState) {
    case CART_SAVE_IDLE:
      if (!cartDirty) {
        return;
      }

      if ((uint32_t)(millis() - cartLastWriteMs) < CART_SAVE_DEBOUNCE_MS) {
        return;
      }

      if ((int32_t)(millis() - cartRetryAfterMs) < 0) {
        return;
      }

      beginCartSave();
      return;

    case CART_SAVE_WRITING: {
      const uint32_t remaining = cartSaveTotal - cartSaveOffset;
      const size_t chunk = remaining > CART_SAVE_CHUNK_BYTES
        ? CART_SAVE_CHUNK_BYTES
        : (size_t)remaining;

      if (cartSaveFile.write(cartRAM + cartSaveOffset, chunk) != chunk) {
        abortCartSave("data write");
        return;
      }

      cartSaveOffset += chunk;

      if (cartSaveOffset >= cartSaveTotal) {
        cartSaveFile.close();
        cartSaveState = CART_SAVE_COMMIT;
      }

      return;
    }

    case CART_SAVE_COMMIT: {
      char backupPath[CART_SAVE_PATH_MAX];
      cartSaveBackupPath(backupPath, sizeof(backupPath));

      if (!cartSaveFileValid(cartSaveTempPathBuf, cartSaveTotal)) {
        abortCartSave("temp verification");
        return;
      }

      if (!commitCartSaveFile(cartSaveTempPathBuf, cartSavePathBuf,
                              backupPath, cartSaveTotal)) {
        abortCartSave("commit");
        return;
      }

      cartSaveState = CART_SAVE_IDLE;
      cartLastFlushMs = millis();

      // Only clear dirty if the game has not written more SRAM meanwhile.
      if (cartWriteSeq == cartSaveSeq) {
        cartDirty = false;
      }

      Serial.printf("[SAVE] wrote %u bytes to %s in %lu ms\n",
                    (unsigned)cartSaveTotal,
                    cartSavePathBuf,
                    (unsigned long)(cartLastFlushMs - cartSaveStartMs));
      return;
    }

    case CART_SAVE_BACKOFF:
      if ((int32_t)(millis() - cartRetryAfterMs) >= 0) {
        cartSaveState = CART_SAVE_IDLE;
      }
      return;
  }
}

// ================= CARTRIDGE RAM =================

uint8_t cartRAMRead(struct gb_s *gb,
                    const uint_fast32_t address) {
  (void)gb;

  if (cartRAM == nullptr || address >= cartRAMCapacity) {
    return 0xFF;
  }

  return cartRAM[address];
}

void cartRAMWrite(struct gb_s *gb,
                  const uint_fast32_t address,
                  const uint8_t value) {
  (void)gb;

  if (cartRAM == nullptr || address >= cartRAMCapacity) {
    return;
  }

  if (cartRAM[address] == value) {
    return;
  }

  cartRAM[address] = value;
  cartDirty = true;
  cartWriteSeq++;
  cartLastWriteMs = millis();
}

// ================= ERROR CALLBACK =================

void gbError(struct gb_s *gb,
             const enum gb_error_e error,
             const uint16_t address) {

  (void)gb;

  Serial.printf(
    "Walnut-CGB ERROR: %d at address 0x%04X\n",
    error,
    address
  );
}

// ================= LCD CALLBACK =================

void drawGameBoyLine(struct gb_s *gb,
                     const uint8_t *pixels,
                     const uint_fast8_t line) {

  // Only the middle 128 of the 144 GB scanlines fit the display.
  if (line < GB_CROP_TOP ||
      line >= (GB_CROP_TOP + TFT_HEIGHT)) {
    return;
  }

  uint32_t renderStartUs = micros();

  if (gb->cgb.cgbMode) {
    // Game Boy Color: the core has already converted the current BG/OAM
    // palettes to RGB565. Pixel values index that 64-entry fixed palette.
    const uint16_t *palette = gb->cgb.fixPalette;
    for (int i = 0; i < GB_SCREEN_WIDTH; i++) {
      scanlineBuffer[i] = palette[pixels[i] & 0x3F];
    }
  } else {
    // DMG: the low two bits are the four-shade greyscale index.
    for (int i = 0; i < GB_SCREEN_WIDTH; i++) {
      scanlineBuffer[i] = gbPalette[pixels[i] & 0x03];
    }
  }

  // The address window was opened once per frame in loop(). This appends
  // exactly one 160-pixel row to the ST7735 GRAM. The ESP32 SPI driver
  // performs the 16-bit little-to-big-endian swap internally.
  tft.writePixels(scanlineBuffer, GB_SCREEN_WIDTH);

  stats.renderTimeUs += micros() - renderStartUs;
}

// ================= REPORTING =================

void reportStats() {

  uint32_t now = millis();
  uint32_t elapsedMs = now - reportStartMs;

  if (elapsedMs == 0) {
    return;
  }

  double elapsedSeconds = elapsedMs / 1000.0;
  double fps = frameCount / elapsedSeconds;

  uint64_t avgFrameUs = frameCount
    ? stats.totalFrameUs / frameCount
    : 0;

  uint64_t avgRenderUs = frameCount
    ? stats.renderTimeUs / frameCount
    : 0;

  double renderPercent = stats.totalFrameUs
    ? 100.0 * (double)stats.renderTimeUs / (double)stats.totalFrameUs
    : 0.0;

  Serial.printf(
    "FPS %.2f | frames %lu | avg frame %llu us | render %llu us (%.1f%%) | "
    "heap %lu (min %lu, largest %lu)\n",
    fps,
    (unsigned long)frameCount,
    (unsigned long long)avgFrameUs,
    (unsigned long long)avgRenderUs,
    renderPercent,
    (unsigned long)ESP.getFreeHeap(),
    (unsigned long)ESP.getMinFreeHeap(),
    (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)
  );

  Serial.printf(
    "  ROM: %s | mmap %lu bytes | reads %lu\n",
    emulatorReady && gb.cgb.cgbMode ? "Game Boy Color" : "Game Boy (DMG)",
    (unsigned long)romSize,
    (unsigned long)stats.romReads
  );

  const char *saveStateName =
    cartSaveState == CART_SAVE_WRITING ? "writing" :
    cartSaveState == CART_SAVE_COMMIT  ? "commit"  :
    cartSaveState == CART_SAVE_BACKOFF ? "retry"   : "idle";

  if (!spiffsReady) {
    Serial.println("  SAVE: disabled (SPIFFS unavailable)");
  } else if (!cartSaveSupported && cartSaveRequired > 0) {
    Serial.printf(
      "  SAVE: disabled (%u-byte cartridge RAM, %u bytes allocated)\n",
      (unsigned)cartSaveRequired,
      (unsigned)cartRAMCapacity
    );
  } else {
    Serial.printf(
      "  SAVE: %u bytes | dirty %s | %s | last flush %lus ago\n",
      (unsigned)cartSaveSize(),
      cartDirty ? "yes" : "no",
      saveStateName,
      (unsigned long)((millis() - cartLastFlushMs) / 1000UL)
    );
  }

  Serial.printf(
    "  NET: AP %s | stations %u | WS %s | input 0x%02X\n",
    networkReady ? "up" : "off",
    networkReady ? WiFi.softAPgetStationNum() : 0,
    wsState == WS_CONNECTED ? "connected" :
      (wsState == WS_HANDSHAKING ? "handshake" : "idle"),
    inputMask
  );

  // Reset diagnostics for the next interval
  frameCount = 0;
  memset(&stats, 0, sizeof(stats));
  reportStartMs = now;
}

// ================= SETUP =================

static bool spiffsPartitionIsBlank() {
  const esp_partition_t *part = esp_partition_find_first(
    ESP_PARTITION_TYPE_DATA,
    ESP_PARTITION_SUBTYPE_ANY,
    "spiffs"
  );

  if (part == nullptr) {
    return false;
  }

  uint8_t probe[32];

  if (esp_partition_read(part, 0, probe, sizeof(probe)) != ESP_OK) {
    return false;
  }

  for (size_t i = 0; i < sizeof(probe); i++) {
    if (probe[i] != 0xFF) {
      return false;
    }
  }

  return true;
}

void setup() {

  Serial.begin(115200);
  delay(1000);

  Serial.println();
  Serial.println("==============================");
  Serial.printf("ESP32-GBC v%s (Walnut-CGB)\n", ESP32_GBC_VERSION);
  Serial.println("==============================");

  // TFT initialization
  SPI.begin(TFT_SCLK, -1, TFT_MOSI, TFT_CS);

  tft.initR(INITR_BLACKTAB);
  tft.setSPISpeed(TFT_SPI_HZ);
  tft.setRotation(1);
  tft.fillScreen(ST77XX_BLACK);

  Serial.printf("TFT initialized (SPI %lu Hz).\n",
                (unsigned long)TFT_SPI_HZ);

  // Format only a genuinely blank SPIFFS partition (fresh install). Never
  // format a partition that has data on it: doing so would destroy user saves.
  spiffsReady = false;

  if (!SPIFFS.begin(false)) {
    if (spiffsPartitionIsBlank()) {
      Serial.println("SPIFFS is blank; formatting...");

      if (SPIFFS.begin(true)) {
        spiffsReady = true;
      } else {
        Serial.println("SPIFFS format FAILED!");
      }
    } else {
      Serial.println("SPIFFS mount failed; refusing to format a non-blank partition");
      Serial.println("Save persistence disabled to protect existing data");
    }
  } else {
    spiffsReady = true;
  }

  if (spiffsReady) {
    Serial.println("SPIFFS mounted.");
    Serial.printf("SPIFFS: %lu used / %lu total bytes\n",
                  (unsigned long)SPIFFS.usedBytes(),
                  (unsigned long)SPIFFS.totalBytes());
  }

  if (!initRomStorage()) {
    Serial.println("ROM storage initialization FAILED!");
    return;
  }

  // Old firmware versions used these global names. They are not valid
  // per-ROM saves in this firmware, but leave them untouched rather than
  // deleting possible user data during boot maintenance.
  if (spiffsReady) {
    if (SPIFFS.exists("/save.sav")) {
      Serial.println("[SAVE] legacy /save.sav present; leaving it untouched");
    }

    if (SPIFFS.exists(CART_SAVE_LEGACY_TEMP_PATH)) {
      Serial.println("[SAVE] legacy /save.tmp present; leaving it untouched");
    }
  }

  // Initialize Walnut-CGB
  Serial.println("Initializing Walnut-CGB...");

  auto initResult = gb_init(
    &gb,
    romRead,
    romRead16,
    romRead32,
    cartRAMRead,
    cartRAMWrite,
    gbError,
    NULL
  );

  if (initResult != GB_INIT_NO_ERROR) {
    Serial.printf("GB initialization failed: %d\n", initResult);
    if (initResult == GB_INIT_INVALID_CHECKSUM) {
      Serial.println("ROM header checksum is invalid (homebrew/hack?); a valid dump is required.");
    } else if (initResult == GB_INIT_CARTRIDGE_UNSUPPORTED) {
      Serial.println("Cartridge MBC type is not supported by Walnut-CGB.");
    }
    return;
  }

  Serial.printf("Walnut-CGB initialized successfully (%s mode).\n",
                gb.cgb.cgbMode ? "Game Boy Color" : "Game Boy DMG");

  char romTitle[17];
  gb_get_rom_name(&gb, romTitle);
  Serial.printf("ROM title: %s\n", romTitle);

  if (!initCartSaveCapacity()) {
    Serial.println("Cartridge RAM initialization FAILED!");
    return;
  }

  loadCartRAM();
  compactSpiffsIfNeeded();
  cartLastFlushMs = millis();

  gb_init_lcd(&gb, drawGameBoyLine);

  Serial.println("LCD callback configured.");

  emulatorReady = true;

  // Wi-Fi failure is non-fatal: the emulator continues without a controller.
  setupNetwork();

  Serial.println("Benchmark starting...");

  memset(&stats, 0, sizeof(stats));

  reportStartMs = millis();
}

// ================= MAIN LOOP =================

void loop() {

  if (!emulatorReady) {
    delay(1000);
    return;
  }

  // Service HTTP and WebSocket without blocking; then apply the latest
  // controller state before the emulator samples JOYP for this frame.
  serviceNetwork();
  gb.direct.joypad = (uint8_t)~inputMask;

  uint32_t frameStartUs = micros();

  // Frame-skip works exactly like the reference Walnut ports: tell the core
  // to suppress drawing on skipped frames so only emulation runs.
  const bool shouldDraw =
    (frameSkip == 0) || ((frameCounter % (frameSkip + 1)) == 0);
  gb.direct.frame_skip = !shouldDraw;
  gb.display.frame_skip_count = shouldDraw ? 1 : 0;

  if (shouldDraw) {
    // Open the full-screen GRAM window once. The LCD callback then appends
    // exactly 128 rows (GB lines 8..135) in order, with no per-line window
    // commands and no per-line SPI transaction.
    tft.startWrite();
    tft.setAddrWindow(0, 0, TFT_WIDTH, TFT_HEIGHT);
  }

  // Run one emulated Game Boy / Game Boy Color frame.
  gb_run_frame_dualfetch(&gb);

  if (shouldDraw) {
    tft.endWrite();
  }

  // Mirror the game's own SRAM save to flash once its writes settle.
  serviceSave();

  frameCounter++;

  const uint32_t frameTimeUs = micros() - frameStartUs;
  stats.totalFrameUs += frameTimeUs;

  // Cap the loop at the DMG/CGB refresh rate without ever delaying when the
  // emulator is already slower than real time.
  if (GBC_FRAME_PACING && frameTimeUs < GBC_TARGET_FRAME_US) {
    delayMicroseconds(GBC_TARGET_FRAME_US - frameTimeUs);
  }

  frameCount++;

  // Report every 3 seconds
  if (millis() - reportStartMs >= 3000) {
    reportStats();
  }
}
