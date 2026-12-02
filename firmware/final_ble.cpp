/*
 * ============================================================
 *  KupiTEG - Fase 1: PROGRAM GABUNGAN + BLUETOOTH (BLE)
 *  HP tersambung lewat BLE (nama alat "KupiTEG-01"), tanpa WiFi.
 *  Aplikasi: buka web KupiTEG di Chrome Android, tekan "Hubungkan alat".
 *  Jalankan ini SETELAH tes 1-9 lulus semua.
 *  Universitas Syiah Kuala
 *  Board : ESP32 DevKit V1 (30 pin)  ->  pilih "ESP32 Dev Module"
 * ============================================================
 *
 *  Kode ini menggabungkan SEMUA tahap uji di PDF dalam satu program:
 *    Tahap 1 : I2C Scanner otomatis saat menyala (cek INA219 di 0x40)
 *    Tahap 2 : Baca MAX31856 (Type-K), DS18B20, NTC 100k + kontrol kipas
 *    Bonus   : Baca INA219 (tegangan/arus/daya TEG)
 *
 *  Library yang wajib di-install (Library Manager):
 *    - Adafruit MAX31856      (by Adafruit)
 *    - Adafruit INA219        (by Adafruit)
 *    - OneWire                (by Paul Stoffregen)
 *    - DallasTemperature      (by Miles Burton)
 *    (Adafruit BusIO akan ikut terpasang otomatis)
 *
 *  PEMETAAN PIN (sesuai Tabel Pinout di PDF):
 *    MAX31856 : CS=D5, SCK=D18, SDI(MOSI)=D23, SDO(MISO)=D19, VIN=3V3
 *    INA219   : SDA=D21, SCL=D22, VCC=3V3
 *    DS18B20  : Data=D4  (resistor 4.7k dari Data ke 3V3)
 *    NTC 100k : 3V3 -> NTC -> D32 -> resistor 10k -> GND
 *    IRLZ44N  : Gate=D27, Drain=kabel hitam kipas, Source=GND
 *    MT3608   : VIN+ dari jalur +BAT (setelah saklar), VOUT+ 12V -> kabel merah kipas
 *    XY-UP    : IN dari jalur +BAT (setelah saklar), OUT 5.0V -> pin VIN ESP32
 *    Baterai  : TP4056 OUT+ -> saklar -> +BAT ; +BAT -> 10k -> D34 -> 10k -> GND
 *    (Saat upload lewat USB laptop, saklar baterai harus OFF.)
 *
 *  PERINTAH LEWAT SERIAL MONITOR (115200 baud, akhiri dengan Enter):
 *    f0 .. f100  -> set kecepatan kipas manual dalam persen (contoh: f50)
 *    a           -> mode kipas OTOMATIS (berdasarkan suhu sisi dingin DS18B20)
 *    s           -> ulangi I2C scan
 *    h           -> tampilkan bantuan
 * ============================================================
 */

#include <Arduino.h>

// ============================================================
//  PILIH SENSOR SUHU BIJI (Type-K):
//    1 = MAX6675  (CS=D5, SCK=D18, SO=D19)          <-- dipakai sekarang
//    0 = MAX31856 (CS=D5, SCK=D18, SDI=D23, SDO=D19)
// ============================================================
#define PAKAI_MAX6675 1

#include <SPI.h>
#include <Wire.h>
#include <Adafruit_MAX31856.h>
#include <Adafruit_INA219.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLE2902.h>

// ============================================================
//  BLE (Nordic UART Service): TX = data ke HP, RX = perintah dari HP
//  Format data (1 baris tiap detik, diakhiri \n):
//  K1,biji,status,dingin,ntc,teg_v,teg_ma,teg_mw,ina_ok,kipas,auto,uptime,bat_v,bat_pct
//  Perintah dari HP sama dengan Serial: f0..f100, a, s, h
// ============================================================
#define BLE_NAMA  "KupiTEG-01"

// ============================================================
//  BATERAI 18650: +BAT -> 10k -> D34 -> 10k -> GND  (pembagi 1/2)
//  Boleh juga 100k + 100k: yang penting KEDUA resistor nilainya sama.
//  Kalau pembagi belum dipasang, baterai dianggap "tidak terpasang".
// ============================================================
#define BAT_PIN       34
#define BAT_PEMBAGI   2.0f      // (10k + 10k) / 10k  -> tegangan dibagi 2
#define BAT_KOREKSI   1.00f     // ubah kalau beda dengan multimeter (mis. 1.03)
#define NUS_SVC   "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
#define NUS_RX    "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
#define NUS_TX    "6e400003-b5a3-f393-e0a9-e50e24dcca9e"

// ---------------- Pin Definisi ----------------
#define KIPAS_PIN     27
#define NTC_PIN       32
#define DS18B20_PIN   4
#define MAX_CS_PIN    5
#define I2C_SDA_PIN   21
#define I2C_SCL_PIN   22

// ---------------- Parameter NTC ----------------
// Ganti NTC_BETA sesuai datasheet NTC kamu (umumnya 3950)
#define NTC_R_FIXED   10000.0f   // resistor 10k dari D32 ke GND
#define NTC_R0        100000.0f  // NTC 100k @ 25 C
#define NTC_T0        298.15f    // 25 C dalam Kelvin
#define NTC_BETA      3950.0f
#define VCC_MV        3300.0f

// ---------------- Parameter Kipas (PWM) ----------------
#define PWM_FREQ      25000      // 25 kHz -> tidak berdengung
#define PWM_RES       8          // 8 bit -> 0..255
#define PWM_CHANNEL   0          // hanya dipakai di ESP32 core 2.x

// Mode otomatis: kipas mulai berputar di AUTO_T_MIN, penuh di AUTO_T_MAX (sisi dingin)
#define AUTO_T_MIN    30.0f
#define AUTO_T_MAX    45.0f
#define AUTO_MIN_PCT  40         // kipas 12V biasanya tidak mau mulai di bawah ~30-40%

#define INTERVAL_MS   1000

// INA219 (modul biru/ungu standar memakai shunt R100 = 0.1 ohm)
#define INA_RSHUNT_OHM   0.1f
#define INA_SAMPEL       25       // jumlah bacaan yang dirata-rata tiap detik
#define INA_ARUS_NOL_MA  0.03f    // arus di bawah ini dianggap 0 (derau)

// ---------------- Objek Sensor ----------------
#if !PAKAI_MAX6675
Adafruit_MAX31856 maxthermo = Adafruit_MAX31856(MAX_CS_PIN);  // Hardware SPI (D18/D19/D23)
#endif
Adafruit_INA219   ina219(0x40);
OneWire           oneWire(DS18B20_PIN);
DallasTemperature sensors(&oneWire);

bool maxOK = false;
bool inaOK = false;
int  dsCount = 0;

bool autoMode = false;
int  fanPct   = 100;   // sesuai PDF: kipas menyala penuh saat uji awal

String inputBuf = "";

float batV = NAN;     // tegangan baterai (V), dirata-rata halus
int   batPct = -1;    // -1 = baterai/pembagi belum terpasang

// Perkiraan % baterai Li-ion 1 sel dari tegangan (saat beban ringan)
int persenLiIon(float v) {
  const float V[] = {3.30, 3.50, 3.61, 3.67, 3.71, 3.75, 3.79, 3.85, 3.92, 4.00, 4.10, 4.20};
  const int   P[] = {0,    5,    10,   20,   30,   40,   50,   60,   70,   80,   90,   100};
  if (v <= V[0]) return 0;
  if (v >= V[11]) return 100;
  for (int i = 1; i < 12; i++) {
    if (v <= V[i]) return P[i-1] + (int)((v - V[i-1]) / (V[i] - V[i-1]) * (P[i] - P[i-1]) + 0.5f);
  }
  return 100;
}

void bacaBaterai() {
  uint32_t total = 0;
  for (int i = 0; i < 16; i++) { total += analogReadMilliVolts(BAT_PIN); delayMicroseconds(200); }
  float v = (total / 16.0f) / 1000.0f * BAT_PEMBAGI * BAT_KOREKSI;
  if (v < 2.5f || v > 4.6f) { batV = NAN; batPct = -1; return; }   // belum terpasang / salah sambung
  batV = isnan(batV) ? v : (batV * 0.8f + v * 0.2f);                // haluskan supaya tidak loncat
  batPct = persenLiIon(batV);
}

BLEServer*         bleServer = nullptr;
BLECharacteristic* bleTx     = nullptr;
volatile bool bleTerhubung = false;
bool          bleSebelumnya = false;
volatile uint16_t bleConnId = 0;
String        bleBuf = "";
volatile bool bleAdaData = false;
portMUX_TYPE  bleMux = portMUX_INITIALIZER_UNLOCKED;
unsigned long lastPrint = 0;

// ============================================================
//  Kipas
// ============================================================
void fanBegin() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(KIPAS_PIN, PWM_FREQ, PWM_RES);
#else
  ledcSetup(PWM_CHANNEL, PWM_FREQ, PWM_RES);
  ledcAttachPin(KIPAS_PIN, PWM_CHANNEL);
#endif
}

void fanSet(int pct) {
  pct = constrain(pct, 0, 100);
  fanPct = pct;
  uint32_t duty = (uint32_t)pct * 255 / 100;
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(KIPAS_PIN, duty);
#else
  ledcWrite(PWM_CHANNEL, duty);
#endif
}

int fanAutoPct(float tDingin) {
  if (tDingin == DEVICE_DISCONNECTED_C) return 100;  // sensor error -> aman, kipas penuh
  if (tDingin <= AUTO_T_MIN) return 0;
  if (tDingin >= AUTO_T_MAX) return 100;
  float r = (tDingin - AUTO_T_MIN) / (AUTO_T_MAX - AUTO_T_MIN);
  return AUTO_MIN_PCT + (int)(r * (100 - AUTO_MIN_PCT));
}

// ============================================================
//  Tahap 1: I2C Scanner
// ============================================================
void i2cScan() {
  Serial.println(F("\n--- I2C Scanner (SDA=D21, SCL=D22) ---"));
  int found = 0;
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      Serial.printf("  Perangkat ditemukan di 0x%02X", addr);
      if (addr == 0x40) Serial.print(F("  <-- INA219 OK"));
      Serial.println();
      found++;
    }
  }
  if (found == 0) {
    Serial.println(F("  TIDAK ADA perangkat I2C. Cek kabel SDA/SCL, VCC 3V3, GND INA219."));
  }
  Serial.println(F("--------------------------------------"));
}

// ============================================================
//  NTC 100k -> suhu (Celsius) pakai persamaan Beta
// ============================================================
float bacaNTC(uint32_t &mvOut, float &rOut) {
  // rata-rata 16 sampel supaya stabil
  uint32_t sum = 0;
  for (int i = 0; i < 16; i++) {
    sum += analogReadMilliVolts(NTC_PIN);
    delayMicroseconds(200);
  }
  uint32_t mv = sum / 16;
  mvOut = mv;

  if (mv < 5 || mv >= (uint32_t)(VCC_MV - 5)) {  // terbuka / short
    rOut = NAN;
    return NAN;
  }
  // Rangkaian: 3V3 -> NTC -> D32 -> 10k -> GND
  // V = Vcc * Rfix / (Rntc + Rfix)  ->  Rntc = Rfix * (Vcc/V - 1)
  float rNtc = NTC_R_FIXED * (VCC_MV / (float)mv - 1.0f);
  rOut = rNtc;
  float invT = (1.0f / NTC_T0) + (1.0f / NTC_BETA) * logf(rNtc / NTC_R0);
  return (1.0f / invT) - 273.15f;
}

// ============================================================
//  MAX6675: baca 16 bit langsung (bit-bang, tanpa library)
//  return: 0 = OK, 1 = chip tidak menjawab, 2 = probe terbuka
// ============================================================
int bacaMAX6675(float &suhu) {
  uint16_t v = 0;
  digitalWrite(MAX_CS_PIN, LOW);
  delayMicroseconds(10);
  for (int i = 15; i >= 0; i--) {
    digitalWrite(18, HIGH);
    delayMicroseconds(10);
    v = (v << 1) | digitalRead(19);
    digitalWrite(18, LOW);
    delayMicroseconds(10);
  }
  digitalWrite(MAX_CS_PIN, HIGH);
  if (v == 0xFFFF || v == 0x0000 || (v & 0x8002)) return 1;
  if (v & 0x0004) return 2;
  suhu = (v >> 3) * 0.25f;
  return 0;
}

// ============================================================
//  Cetak fault MAX31856
// ============================================================
void cetakFaultMAX(uint8_t fault) {
  if (fault & MAX31856_FAULT_CJRANGE) Serial.print(F(" [CJ range]"));
  if (fault & MAX31856_FAULT_TCRANGE) Serial.print(F(" [TC range]"));
  if (fault & MAX31856_FAULT_CJHIGH)  Serial.print(F(" [CJ high]"));
  if (fault & MAX31856_FAULT_CJLOW)   Serial.print(F(" [CJ low]"));
  if (fault & MAX31856_FAULT_TCHIGH)  Serial.print(F(" [TC high]"));
  if (fault & MAX31856_FAULT_TCLOW)   Serial.print(F(" [TC low]"));
  if (fault & MAX31856_FAULT_OVUV)    Serial.print(F(" [Over/Under Voltage]"));
  if (fault & MAX31856_FAULT_OPEN)    Serial.print(F(" [Probe TERBUKA - cek T+/T-]"));
}

// ============================================================
//  Perintah Serial
// ============================================================
void cetakBantuan() {
  Serial.println(F("\nPerintah: f0..f100 = kipas manual (%), a = kipas otomatis, s = I2C scan, h = bantuan\n"));
}

void prosesPerintah(String cmd) {
  cmd.trim();
  cmd.toLowerCase();
  if (cmd.length() == 0) return;

  if (cmd.charAt(0) == 'f') {
    int v = cmd.substring(1).toInt();
    autoMode = false;
    fanSet(v);
    Serial.printf(">> Kipas MANUAL %d%%\n", fanPct);
  } else if (cmd == "a") {
    autoMode = true;
    Serial.printf(">> Kipas OTOMATIS (%.0f C -> mulai, %.0f C -> penuh)\n", AUTO_T_MIN, AUTO_T_MAX);
  } else if (cmd == "s") {
    i2cScan();
  } else if (cmd == "h") {
    cetakBantuan();
  } else {
    Serial.println(F(">> Perintah tidak dikenal. Ketik h"));
  }
}

class KupiServerCb : public BLEServerCallbacks {
  void onConnect(BLEServer *s, esp_ble_gatts_cb_param_t *p) override {
    bleConnId = p->connect.conn_id;
    bleTerhubung = true;
  }
  void onDisconnect(BLEServer *s) override { bleTerhubung = false; }
};

class KupiRxCb : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *c) override {
    String v = String(c->getValue().c_str());
    portENTER_CRITICAL(&bleMux);
    bleBuf += v;
    if (bleBuf.length() > 64) bleBuf = bleBuf.substring(bleBuf.length() - 64);
    bleAdaData = true;
    portEXIT_CRITICAL(&bleMux);
  }
};

void bleMulai() {
  BLEDevice::init(BLE_NAMA);
  BLEDevice::setMTU(185);
  bleServer = BLEDevice::createServer();
  bleServer->setCallbacks(new KupiServerCb());
  BLEService *svc = bleServer->createService(NUS_SVC);
  bleTx = svc->createCharacteristic(NUS_TX, BLECharacteristic::PROPERTY_NOTIFY | BLECharacteristic::PROPERTY_READ);
  bleTx->addDescriptor(new BLE2902());
  BLECharacteristic *rx = svc->createCharacteristic(NUS_RX, BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  rx->setCallbacks(new KupiRxCb());
  svc->start();
  BLEAdvertising *adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(NUS_SVC);
  adv->setScanResponse(true);
  BLEDevice::startAdvertising();
  Serial.printf("[BLE] Siap. Nama alat \"%s\" - hubungkan dari aplikasi KupiTEG\n", BLE_NAMA);
}

// perintah dari HP (dipanggil di loop, bukan di callback BLE)
void bleProsesPerintah() {
  if (!bleAdaData) return;
  String buf;
  portENTER_CRITICAL(&bleMux);
  buf = bleBuf; bleBuf = ""; bleAdaData = false;
  portEXIT_CRITICAL(&bleMux);
  int mulai = 0;
  for (int i = 0; i <= (int)buf.length(); i++) {
    if (i == (int)buf.length() || buf.charAt(i) == '\n' || buf.charAt(i) == ';') {
      String c = buf.substring(mulai, i);
      if (c.length()) { Serial.printf("[BLE] Perintah dari HP: %s\n", c.c_str()); prosesPerintah(c); }
      mulai = i + 1;
    }
  }
}

void bleCekKoneksi() {
  if (bleTerhubung && !bleSebelumnya) Serial.println(F("[BLE] HP tersambung"));
  if (!bleTerhubung && bleSebelumnya) {
    Serial.println(F("[BLE] HP terputus - menunggu sambungan lagi"));
    delay(200);
    BLEDevice::startAdvertising();
  }
  bleSebelumnya = bleTerhubung;
}

String angkaAtauKosong(float v, int d, bool ada) { return (ada && !isnan(v)) ? String(v, d) : String(""); }

void bleKirim(const String &baris) {
  if (!bleTerhubung || !bleTx) return;
  int mtu = bleServer->getPeerMTU(bleConnId);
  int potong = constrain(mtu - 3, 20, 180);
  for (int i = 0; i < (int)baris.length(); i += potong) {
    String bagian = baris.substring(i, min((int)baris.length(), i + potong));
    bleTx->setValue((uint8_t *)bagian.c_str(), bagian.length());
    bleTx->notify();
    delay(4);
  }
}

void bacaSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      prosesPerintah(inputBuf);
      inputBuf = "";
    } else if (inputBuf.length() < 20) {
      inputBuf += c;
    }
  }
}

// ============================================================
//  SETUP
// ============================================================
void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println(F("\n\n==== KupiTEG Fase 1 - Uji Breadboard ===="));

  // Kipas: nyala penuh (uji MT3608 + MOSFET), sama seperti draf PDF
  fanBegin();
  fanSet(100);
  Serial.println(F("[KIPAS] PWM D27 aktif, kipas 100%"));

  // ADC NTC (attenuasi 11 dB = rentang ~0-3.1V, default ESP32)
  analogReadResolution(12);

  // I2C + INA219
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
  i2cScan();
  inaOK = ina219.begin(&Wire);
  Serial.println(inaOK ? F("[INA219] OK") : F("[INA219] GAGAL - tidak terdeteksi di 0x40"));

#if PAKAI_MAX6675
  // MAX6675 (CS=D5, SCK=D18, SO=D19)
  pinMode(MAX_CS_PIN, OUTPUT); digitalWrite(MAX_CS_PIN, HIGH);
  pinMode(18, OUTPUT);         digitalWrite(18, LOW);
  pinMode(19, INPUT_PULLUP);
  delay(500);
  {
    float t;
    maxOK = (bacaMAX6675(t) != 1);
  }
  Serial.println(maxOK ? F("[MAX6675] OK - Type-K")
                       : F("[MAX6675] GAGAL - chip tidak menjawab. Jalankan TES 6C (env t6c_max6675)."));
#else
  // MAX31856 (Hardware SPI: SCK=18, MISO=19, MOSI=23)
  SPI.begin(18, 19, 23, MAX_CS_PIN);
  maxthermo.begin();
  maxthermo.setThermocoupleType(MAX31856_TCTYPE_K);
  maxthermo.setConversionMode(MAX31856_CONTINUOUS);
  delay(300);
  {
    // begin() selalu "berhasil", jadi cek sungguhan: suhu chip (CJ) harus masuk akal
    float cj = maxthermo.readCJTemperature();
    maxOK = !(cj == 0.0f || cj < -20.0f || cj > 85.0f);
  }
  if (maxOK) {
    Serial.println(F("[MAX31856] OK - Type-K, mode kontinu"));
  } else {
    Serial.println(F("[MAX31856] GAGAL - chip tidak menjawab. Jalankan TES 6 (env t6_max31856)."));
  }
#endif

  // DS18B20
  sensors.begin();
  sensors.setResolution(12);
  sensors.setWaitForConversion(true);
  dsCount = sensors.getDeviceCount();
  Serial.printf("[DS18B20] ditemukan %d sensor%s\n", dsCount,
                dsCount == 0 ? " - cek kabel kuning D4 & resistor 4.7k ke 3V3" : "");

  cetakBantuan();
  Serial.println(F("Format: Biji(TypeK) | Dingin(DS18B20) | NTC | TEG(INA219) | Kipas"));
  bleMulai();
}

// ============================================================
//  LOOP
// ============================================================
void loop() {
  bacaSerial();
  bleProsesPerintah();

  if (millis() - lastPrint < INTERVAL_MS) return;
  lastPrint = millis();

  // --- DS18B20 (sisi dingin) ---
  sensors.requestTemperatures();
  float suhuDingin = sensors.getTempCByIndex(0);

  // --- NTC 100k ---
  uint32_t ntcMv; float ntcR;
  float suhuNTC = bacaNTC(ntcMv, ntcR);

  // --- MAX31856 Type-K (biji kopi / sisi panas) ---
  float suhuBiji = NAN, suhuCJ = NAN;
  uint8_t fault = 0;
#if PAKAI_MAX6675
  int st6675 = maxOK ? bacaMAX6675(suhuBiji) : 1;
#else
  if (maxOK) {
    suhuBiji = maxthermo.readThermocoupleTemperature();
    suhuCJ   = maxthermo.readCJTemperature();
    fault    = maxthermo.readFault();
  }
#endif

  // --- INA219 (output TEG) ---
  // Dibaca 25x lalu dirata-rata, arus dihitung dari tegangan shunt (I = Vshunt / Rshunt)
  // dan daya = V x I. Register daya bawaan INA219 hanya naik per 2 mW, terlalu kasar
  // untuk TEG yang dayanya cuma sepersekian mW.
  float busV = 0, shuntMv = 0, arusMa = 0, dayaMw = 0;
  if (inaOK) {
    float sb = 0, ss = 0;
    for (int i = 0; i < INA_SAMPEL; i++) {
      sb += ina219.getBusVoltage_V();
      ss += ina219.getShuntVoltage_mV();
      delay(2);                                   // tunggu konversi ADC INA219 berikutnya (~0.5 ms)
    }
    busV    = sb / INA_SAMPEL;
    shuntMv = ss / INA_SAMPEL;
    arusMa  = shuntMv / INA_RSHUNT_OHM;           // mV / ohm = mA
    if (fabsf(arusMa) < INA_ARUS_NOL_MA) arusMa = 0;   // buang derau di sekitar nol
    float vTeg = busV + shuntMv / 1000.0f;
    dayaMw  = vTeg * arusMa;                      // V x mA = mW
    if (dayaMw < 0) dayaMw = 0;
  }

  // --- Kipas otomatis ---
  if (autoMode) fanSet(fanAutoPct(suhuDingin));

  // --- Cetak ---
  Serial.print(F("Biji: "));
#if PAKAI_MAX6675
  if (st6675 == 1)       Serial.print(F("ERR"));
  else if (st6675 == 2)  Serial.print(F("FAULT [Probe TERBUKA]"));
  else                   Serial.printf("%.2f C", suhuBiji);
  (void)fault; (void)suhuCJ;
#else
  if (!maxOK)            Serial.print(F("ERR"));
  else if (fault)        { Serial.print(F("FAULT")); cetakFaultMAX(fault); }
  else                   Serial.printf("%.2f C (CJ %.1f)", suhuBiji, suhuCJ);
#endif

  Serial.print(F(" | Dingin: "));
  if (suhuDingin == DEVICE_DISCONNECTED_C) Serial.print(F("ERR"));
  else                                     Serial.printf("%.2f C", suhuDingin);

  Serial.print(F(" | NTC: "));
  if (isnan(suhuNTC)) Serial.printf("ERR (%lu mV)", (unsigned long)ntcMv);
  else                Serial.printf("%.1f C (%lu mV, %.1f kOhm)", suhuNTC, (unsigned long)ntcMv, ntcR / 1000.0f);

  Serial.print(F(" | TEG: "));
  if (!inaOK) Serial.print(F("ERR"));
  else        Serial.printf("%.3f V, %.2f mA, %.3f mW", busV + shuntMv / 1000.0f, arusMa, dayaMw);

  bacaBaterai();
  if (batPct >= 0) Serial.printf(" | Kipas: %d%% %s | Baterai: %.2f V %d%%\n", fanPct, autoMode ? "(auto)" : "(manual)", batV, batPct);
  else             Serial.printf(" | Kipas: %d%% %s | Baterai: -\n", fanPct, autoMode ? "(auto)" : "(manual)");

  // --- Kirim ke HP lewat BLE ---
  bleCekKoneksi();
#if PAKAI_MAX6675
  int stBiji = st6675;                                   // 0 ok, 1 error, 2 probe terbuka
#else
  int stBiji = (!maxOK) ? 1 : (fault ? 2 : 0);
#endif
  bool adaDingin = (suhuDingin != DEVICE_DISCONNECTED_C);
  String baris = String("K1,") + angkaAtauKosong(suhuBiji, 2, stBiji == 0) + "," +
                 (stBiji == 0 ? "ok" : (stBiji == 2 ? "probe_terbuka" : "error")) + "," +
                 angkaAtauKosong(suhuDingin, 2, adaDingin) + "," + angkaAtauKosong(suhuNTC, 1, true) + "," +
                 String(busV + shuntMv / 1000.0f, 3) + "," + String(arusMa, 2) + "," + String(dayaMw, 3) + "," +
                 (inaOK ? "1" : "0") + "," + String(fanPct) + "," + (autoMode ? "1" : "0") + "," +
                 String((unsigned long)(millis() / 1000)) + "," +
                 (batPct >= 0 ? String(batV, 2) : String("")) + "," +
                 (batPct >= 0 ? String(batPct) : String("")) + "\n";
  bleKirim(baris);
}
