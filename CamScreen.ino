// Видео с камеры на маленьком экране: ESP32-C3 + 1.8" ST7735S 160x128.
// Плата: LuatOS / AirM2M CORE ESP32-C3 (все нужные выводы — в левом ряду).
//
// Raspberry Pi (esp_cam, порт 1111) отдаёт по адресу /esp?w=160&h=128
// готовый JPEG нужного размера. ESP32 в цикле забирает кадр и рисует его.
// Если Pi или камера не отвечают — на экране «нет сигнала».
//
// Подключение экрана (разъём J2) к плате (подписи на обороте платы):
//   VCC   -> 3.3V        (если экран тусклый или белый — попробуй +5V)
//   GND   -> GND
//   CS    -> IO07
//   RESET -> IO03
//   A0    -> IO05        (A0 = DC, команда/данные)
//   SDA   -> IO06        (SDA = MOSI, данные SPI)
//   SCK   -> IO04
//   LED   -> IO10        (подсветка, яркость задаётся BRIGHTNESS)
// Разъём J4 (SD-карта) не нужен. IO11 не трогать (питание флеш-памяти),
// IO02/IO08/IO09 — выводы загрузки, IO12/IO13 — светодиоды на плате.
//
// Пароль Wi-Fi и пароль прошивки по воздуху — в secrets.h.
// Плата в Arduino IDE: «ESP32C3 Dev Module», USB CDC On Boot: Enabled
// (лог идёт в USB), Flash Mode: DIO.
//
// Прошивка по воздуху (OTA): первый раз прошей по USB, дальше в Arduino IDE
// Tools → Port → сетевой порт «esp32-camscreen at 192.168.31.x» и обычная загрузка.
// Partition Scheme: «Minimal SPIFFS (1.9MB APP with OTA)» — в «Default» прошивка
// занимает 94% и скоро перестанет помещаться. Схему меняют только по USB.

#include <WiFi.h>
#include <ArduinoOTA.h>
#include <HTTPClient.h>
#include <LovyanGFX.hpp>
#include "secrets.h"

// ---------------------------------------------------------------- настройки

const char* FRAME_URL = "http://192.168.31.16:1111/esp?w=160&h=128";
const uint8_t BRIGHTNESS = 200;     // 0–255

// Если картинка сдвинута, с полосой по краю, в негативе или синий вместо
// красного — поправь эти значения (у разных партий ST7735S они отличаются).
const int  PANEL_OFFSET_X = 0;      // попробуй 2, если слева/сверху мусор
const int  PANEL_OFFSET_Y = 0;      // попробуй 1
const bool PANEL_INVERT   = false;  // true, если цвета в негативе
const bool PANEL_BGR      = false;  // true, если красный и синий перепутаны
const uint8_t ROTATION    = 1;      // 1 или 3 — горизонтально, 0 или 2 — вертикально

// ---------------------------------------------------------------- экран

class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ST7735S _panel;
  lgfx::Bus_SPI _bus;
  lgfx::Light_PWM _light;

 public:
  LGFX() {
    {
      auto cfg = _bus.config();
      cfg.spi_host = SPI2_HOST;
      cfg.spi_mode = 0;
      cfg.freq_write = 27000000;
      cfg.freq_read = 16000000;
      cfg.spi_3wire = true;         // MISO у экрана нет
      cfg.use_lock = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk = 4;
      cfg.pin_mosi = 6;
      cfg.pin_miso = -1;
      cfg.pin_dc = 5;
      _bus.config(cfg);
      _panel.setBus(&_bus);
    }
    {
      auto cfg = _panel.config();
      cfg.pin_cs = 7;
      cfg.pin_rst = 3;
      cfg.pin_busy = -1;
      cfg.memory_width = 128;
      cfg.memory_height = 160;
      cfg.panel_width = 128;
      cfg.panel_height = 160;
      cfg.offset_x = PANEL_OFFSET_X;
      cfg.offset_y = PANEL_OFFSET_Y;
      cfg.offset_rotation = 0;
      cfg.readable = false;
      cfg.invert = PANEL_INVERT;
      cfg.rgb_order = PANEL_BGR;
      cfg.dlen_16bit = false;
      cfg.bus_shared = false;
      _panel.config(cfg);
    }
    {
      auto cfg = _light.config();
      cfg.pin_bl = 10;
      cfg.invert = false;
      cfg.freq = 12000;
      cfg.pwm_channel = 0;
      _light.config(cfg);
      _panel.setLight(&_light);
    }
    setPanel(&_panel);
  }
};

LGFX lcd;

// ---------------------------------------------------------------- кадры

static uint8_t* jpgBuf = nullptr;
static const size_t JPG_MAX = 32 * 1024;   // кадр 160x128 весит 4–10 КБ

HTTPClient http;
WiFiClient tcp;
uint32_t lastOk = 0;
bool showingError = false;

void showMessage(const char* line1, const char* line2 = nullptr) {
  lcd.fillScreen(TFT_BLACK);
  lcd.setFont(&fonts::lgfxJapanGothic_12);   // в JIS есть кириллица
  lcd.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  lcd.setTextDatum(middle_center);
  int cy = lcd.height() / 2;
  lcd.drawString(line1, lcd.width() / 2, line2 ? cy - 8 : cy);
  if (line2) lcd.drawString(line2, lcd.width() / 2, cy + 8);
}

// Возвращает размер JPEG в jpgBuf или 0 при ошибке.
size_t fetchFrame() {
  if (!http.begin(tcp, FRAME_URL)) return 0;
  http.setReuse(true);                // держим соединение — быстрее
  // 8 с: после простоя Pi 5 заново подключается к камере, первый кадр — до 6 с
  http.setTimeout(8000);
  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("Кадр: ошибка HTTP %d\n", code);
    http.end();
    return 0;
  }
  int len = http.getSize();
  if (len <= 0 || (size_t)len > JPG_MAX) {
    http.end();
    return 0;
  }
  WiFiClient* s = http.getStreamPtr();
  size_t got = 0;
  uint32_t t0 = millis();
  while (got < (size_t)len && millis() - t0 < 8000) {
    int n = s->read(jpgBuf + got, len - got);
    if (n > 0) got += n;
    else delay(1);
  }
  // соединение не закрываем (setReuse), просто отпускаем запрос
  http.end();
  return got == (size_t)len ? got : 0;
}

void connectWiFi() {
  showMessage("Подключаюсь", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  // У многих SuperMini слабая антенна и без этого Wi-Fi не подключается
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(250);
  if (WiFi.status() == WL_CONNECTED)
    Serial.printf("Wi-Fi: %s, IP %s, RSSI %d\n", WIFI_SSID,
                  WiFi.localIP().toString().c_str(), WiFi.RSSI());
  else
    Serial.printf("Wi-Fi: не подключился, статус %d\n", WiFi.status());
}

// ---------------------------------------------------------------- OTA

bool otaStarted = false;

void setupOTA() {
  ArduinoOTA.setHostname(OTA_HOSTNAME);
  if (strlen(OTA_PASS) > 0) ArduinoOTA.setPassword(OTA_PASS);

  ArduinoOTA.onStart([]() {
    http.end();
    tcp.stop();
    showMessage("Обновление", "прошивки...");
  });
  ArduinoOTA.onProgress([](unsigned int done, unsigned int total) {
    int w = lcd.width() - 20;
    int y = lcd.height() / 2 + 22;
    lcd.drawRect(10, y, w, 8, TFT_LIGHTGREY);
    lcd.fillRect(11, y + 1, (w - 2) * done / total, 6, TFT_GREEN);
  });
  ArduinoOTA.onEnd([]() { showMessage("Готово", "перезагрузка"); });
  ArduinoOTA.onError([](ota_error_t e) {
    showMessage("Ошибка OTA", e == OTA_AUTH_ERROR ? "неверный пароль" : "");
    delay(2000);
    lastOk = millis();
    showingError = true;
  });
  ArduinoOTA.begin();
  otaStarted = true;
}

// ---------------------------------------------------------------- основное

void setup() {
  Serial.begin(115200);
  delay(1500);                        // дать USB-порту подключиться к компьютеру
  Serial.println("\nCamScreen: старт");
  lcd.init();
  lcd.setRotation(ROTATION);
  lcd.setBrightness(BRIGHTNESS);
  Serial.println("Экран инициализирован");
  jpgBuf = (uint8_t*)malloc(JPG_MAX);
  connectWiFi();
  if (WiFi.status() == WL_CONNECTED) setupOTA();
  lastOk = millis();
}

void loop() {
  if (otaStarted) ArduinoOTA.handle();
  else if (WiFi.status() == WL_CONNECTED) setupOTA();

  if (WiFi.status() != WL_CONNECTED) {
    showMessage("Нет Wi-Fi", WIFI_SSID);
    showingError = true;
    connectWiFi();
    return;
  }

  size_t len = fetchFrame();
  if (len) {
    lcd.drawJpg(jpgBuf, len, 0, 0, lcd.width(), lcd.height());
    lastOk = millis();
    showingError = false;
    return;
  }

  // кадра нет — подождём пару секунд, прежде чем пугать надписью
  if (!showingError && millis() - lastOk > 3000) {
    showMessage("нет сигнала", "с камеры");
    showingError = true;
  }
  delay(500);
}
