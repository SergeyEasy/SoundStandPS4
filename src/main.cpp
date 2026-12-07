// ============================================================
// Звуковой стенд: DFPlayer + DualSense (Bluepad32) + AP + OTA
// Первая загрузка по USB, дальше — OTA через http://192.168.4.1/update
// ============================================================

#include <Arduino.h>
#include <Bluepad32.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ElegantOTA.h>
#include "DFRobotDFPlayerMini.h"

// ---------- Точка доступа ----------
const char* AP_SSID = "mashinka";
const char* AP_PASS = "12345678";

// ---------- DFPlayer ----------
#define DF_RX_PIN 16   // RX ESP <- TX DFPlayer (напрямую)
#define DF_TX_PIN 17   // TX ESP -> RX DFPlayer (через 1 кОм)
#define DF_BUSY_PIN 18 // LOW = играет, HIGH = закончил/тихо

// ---------- Треки ----------
// /ADVERT/0001.mp3 — сигнал, 0002.mp3 — голос
// /mp3/0001.mp3 — сирена, 0002.mp3 ... 0007.mp3 — музыка
#define ADVERT_SIGNAL 1
#define ADVERT_VOICE 2
#define TR_SIREN 1
#define TR_MUSIC_FIRST 2
#define TR_ADVERT_TOTAL 2 // файлов в /ADVERT — менять вместе с картой!

int musicTotal = 6; // запасное значение до чтения счётчика

HardwareSerial dfSerial(2);
DFRobotDFPlayerMini df;
bool dfOk = false;
WebServer server(80);

// ---------- Лог для веб-страницы ----------
String webLog = "";
unsigned long lastWebLog = 0;

void webLogAdd(String msg) {
  Serial.println(msg);
  webLog = msg;
  lastWebLog = millis();
}

// ---------- Состояние ----------
int volume = 20;
int currentTrack = TR_MUSIC_FIRST;
bool musicOn = false;
bool musicPaused = false;
bool sirenOn = false;
bool serviceActive = false;
unsigned long serviceStart = 0;
unsigned long hornTime = 0; // время последнего нажатия L2 для «сигнал → голос»

bool busWasLow = false; // BUS был LOW — значит трек реально играл

// таймеры долгого нажатия стрелок
unsigned long leftPressMs = 0, rightPressMs = 0;
bool leftLongDone = false, rightLongDone = false;

bool prevL1 = false, prevL2 = false,
     prevUp = false, prevDown = false,
     prevLeft = false, prevRight = false;

ControllerPtr ctl = nullptr;

// ---------- Колбэки Bluepad32 ----------
void onConnected(ControllerPtr controller) {
  ctl = controller;
  webLogAdd("Геймпад подключён");
}

void onDisconnected(ControllerPtr controller) {
  if (ctl == controller) ctl = nullptr;
  webLogAdd("Геймпад отключён");
}

// ---------- Служебные действия ----------
// Служебный звук — через advertise: модуль сам ставит музыку на паузу
// и потом возвращает её на ТО ЖЕ место (без перезапуска с начала)
void playService(int advertTrack) {
  if (sirenOn) { df.stop(); sirenOn = false; }
  df.advertise(advertTrack);
  serviceActive = true;
  serviceStart = millis();
}

void stopSirenAndResume() {
  df.stop();
  sirenOn = false;
  busWasLow = false;
  if (musicOn && !musicPaused) {
    df.start();
    webLogAdd("Сирена ВЫКЛ, музыка продолжается");
  } else {
    webLogAdd("Сирена ВЫКЛ");
  }
}

int nextTrack() {
  currentTrack = (currentTrack >= musicTotal + TR_MUSIC_FIRST - 1) ? TR_MUSIC_FIRST : currentTrack + 1;
  return currentTrack;
}

int prevTrack() {
  currentTrack = (currentTrack <= TR_MUSIC_FIRST) ? musicTotal + TR_MUSIC_FIRST - 1 : currentTrack - 1;
  return currentTrack;
}

void playMusicTrack(int track) {
  if (track < TR_MUSIC_FIRST || track > musicTotal + TR_MUSIC_FIRST - 1) return;
  if (sirenOn) { df.stop(); sirenOn = false; }
  df.playMp3Folder(track);
  musicOn = true;
  musicPaused = false;
  busWasLow = false;
}

String buildStatusPage() {
  String page = "<!DOCTYPE html><html><head><meta charset='utf-8'>";
  page += "<meta name='viewport' content='width=device-width, initial-scale=1'>";
  page += "<meta http-equiv='refresh' content='2'>";
  page += "<title>Машинка — статус</title></head>";
  page += "<body style='font-family:sans-serif; text-align:center; margin-top:40px'>";
  page += "<h2>&#128666; Машинка</h2><div style='font-size:20px; line-height:1.8'>";

  page += "<b>Геймпад:</b> " + String(ctl && ctl->isConnected() ? "&#9989; подключён" : "&#10060; нет") + "<br>";
  page += "<b>DFPlayer:</b> " + String(dfOk ? "OK" : "не отвечает") + "<br>";
  page += "<b>Музыка:</b> ";
  if (!musicOn) page += "выкл";
  else if (musicPaused) page += "пауза";
  else page += "играет";
  page += "<br><b>Трек:</b> " + String(currentTrack) + " из " + String(musicTotal + TR_MUSIC_FIRST - 1) + "<br>";
  page += "<b>Громкость:</b> " + String(volume) + "<br>";
  page += "<b>Сирена:</b> " + String(sirenOn ? "&#128386; ВКЛ" : "выкл") + "<br>";
  page += "<b>Занят BUS:</b> " + String(digitalRead(DF_BUSY_PIN) == LOW ? "играет звук" : "тихо") + "<br>";
  page += "<b>IP точки доступа:</b> " + WiFi.softAPIP().toString() + "<br>";

  page += "<hr style='margin:20px 0'>";
  page += "<b>Последнее событие:</b><br>" + webLog + "<br>";
  page += "<hr style='margin:20px 0'>";
  page += "<a href='/update' style='font-size:18px'>Обновление прошивки</a>";
  page += "</div></body></html>";
  return page;
}

void setup() {
  Serial.begin(115200);
  pinMode(DF_BUSY_PIN, INPUT);

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);
  webLogAdd("AP запущена, IP: " + WiFi.softAPIP().toString());

  server.begin();
  ElegantOTA.begin(&server);
  server.on("/", []() {
    server.send(200, "text/html", buildStatusPage());
  });
  ElegantOTA.setAutoReboot(true);

  dfSerial.begin(9600, SERIAL_8N1, DF_RX_PIN, DF_TX_PIN);
  delay(1000);
  dfOk = df.begin(dfSerial);
  if (dfOk) {
    df.volume(volume);
    int n = df.readFileCounts();
    if (n >= TR_ADVERT_TOTAL + 1 + TR_MUSIC_FIRST) {
      musicTotal = n - TR_ADVERT_TOTAL - (TR_MUSIC_FIRST - 1);
      webLogAdd("На карте файлов: " + String(n) + ", музыкальных: " + String(musicTotal));
    } else {
      webLogAdd("Счётчик не прочитан, музыкальных: " + String(musicTotal));
    }
  } else {
    webLogAdd("DFPlayer: НЕ ОТВЕЧАЕТ");
  }

  BP32.setup(&onConnected, &onDisconnected);
  BP32.enableVirtualDevice(false);
  webLogAdd("Жду геймпад (жмите кнопку PS)...");
}

void loop() {
  server.handleClient();
  ElegantOTA.loop();
  BP32.update();

  if (!dfOk) { delay(10); return; }

  // --- Служебный звук кончился? Возвращаем музыку на то же место ---
  if (serviceActive && millis() - serviceStart > 300 &&
      digitalRead(DF_BUSY_PIN) == HIGH) {
    serviceActive = false;
    df.stopAdvertise();
    busWasLow = false;
    webLogAdd("Служебный звук кончился, музыка продолжается");
  }
  // страховка: если момент окончания по BUS не поймали
  if (serviceActive && millis() - serviceStart > 20000) {
    serviceActive = false;
    df.stopAdvertise();
    busWasLow = false;
    webLogAdd("Служебный звук кончился (по таймауту)");
  }

  // --- Музыка кончилась? Автопереход на следующий трек ---
  bool busLow = (digitalRead(DF_BUSY_PIN) == LOW);
  if (musicOn && !musicPaused && !sirenOn && !serviceActive) {
    if (busLow) {
      busWasLow = true;
    } else if (busWasLow) {
      busWasLow = false;
      playMusicTrack(nextTrack());
      webLogAdd("Трек кончился, играем: " + String(currentTrack));
    }
  }

  if (ctl && ctl->isConnected()) {
    unsigned long now = millis();

    // ---------- L2: сигнал, повтор за 2 с -> голос ----------
    bool l2 = ctl->l2();
    if (l2 && !prevL2) {
      if (hornTime != 0 && (now - hornTime) < 2000) {
        playService(ADVERT_VOICE);
        webLogAdd("Голос: разойдитесь, едет полиция");
        hornTime = 0;
      } else {
        playService(ADVERT_SIGNAL);
        webLogAdd("Сигнал");
        hornTime = now;
      }
    }
    prevL2 = l2;

    // ---------- L1: сирена вкл/выкл ----------
    bool l1 = ctl->l1();
    if (l1 && !prevL1) {
      if (!sirenOn) {
        if (serviceActive) serviceActive = false;
        if (musicOn && !musicPaused) df.pause();
        df.playMp3Folder(TR_SIREN);
        sirenOn = true;
        webLogAdd("Сирена ВКЛ");
      } else {
        stopSirenAndResume();
      }
    }
    prevL1 = l1;

    // ---------- Стрелки: громкость, треки, пауза ----------
    uint8_t dpad = ctl->dpad();
    bool left  = dpad & DPAD_LEFT;
    bool right = dpad & DPAD_RIGHT;

    // Влево: короткое — трек назад, удержание от 1 с — пауза/продолжить
    if (left && !prevLeft) { leftPressMs = now; leftLongDone = false; }
    if (left && !leftLongDone && musicOn && !sirenOn && !serviceActive &&
        now - leftPressMs >= 1000) {
      leftLongDone = true;
      if (!musicPaused) { df.pause(); musicPaused = true; webLogAdd("Пауза"); }
      else { df.start(); musicPaused = false; busWasLow = false; webLogAdd("Продолжаем"); }
    }
    if (!left && prevLeft && !leftLongDone && now - leftPressMs < 1000) {
      playMusicTrack(prevTrack());
      webLogAdd("Трек: " + String(currentTrack));
    }
    prevLeft = left;

    // Вправо: короткое — трек вперёд, удержание — пауза/продолжить
    if (right && !prevRight) { rightPressMs = now; rightLongDone = false; }
    if (right && !rightLongDone && musicOn && !sirenOn && !serviceActive &&
        now - rightPressMs >= 1000) {
      rightLongDone = true;
      if (!musicPaused) { df.pause(); musicPaused = true; webLogAdd("Пауза"); }
      else { df.start(); musicPaused = false; busWasLow = false; webLogAdd("Продолжаем"); }
    }
    if (!right && prevRight && !rightLongDone && now - rightPressMs < 1000) {
      playMusicTrack(nextTrack());
      webLogAdd("Трек: " + String(currentTrack));
    }
    prevRight = right;

    // Вверх/вниз: громкость
    bool up    = dpad & DPAD_UP;
    bool down  = dpad & DPAD_DOWN;
    if ((up && !prevUp) || (down && !prevDown)) {
      if (up) volume = min(30, volume + 2);
      if (down) volume = max(0, volume - 2);
      df.volume(volume);
      webLogAdd("Громкость: " + String(volume));
    }
    prevUp = up;
    prevDown = down;
  }

  delay(10);
}
