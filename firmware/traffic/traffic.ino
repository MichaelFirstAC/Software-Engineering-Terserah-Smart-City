/*
  Smart City prototype - NODE 2 of 2 (Arduino Uno R3 #2)
  Team B5BC8 "Terserah" - COMP6100001 Software Engineering

  This board runs:
    3. Smart traffic light: overhead HC-SR04 A (D9/D10) + B (D11/D12)
                            -> direction A R/Y/G (A1/A2/A3), direction B R/Y/G (A4/A5/D7)
  Node 1 (streetlight_parking.ino) runs the streetlight and parking on a second Uno.
  Both boards report to the same Python dashboard over their own USB cable (9600 baud).

  Rest on green: a green is held while nobody waits on the red lane (max 60 s).
  Serial commands (dashboard boxes, or Serial Monitor at 9600 baud, line ending "Newline"):
    RA=7.95 lane A: count a car when A reads 2..7.95 cm (allowed 3-100, decimals OK)
    RB=8.2  lane B: same for B (each sensor can sit at a different height)
    R=8     set both lanes at once
    The values are saved in EEPROM, so they survive a reset or power-off.

  Fail-safe default: invalid readings count as "no car", so timing falls back to the
  standard cycle, and the 60 s cap always hands over the green in the end.
*/

#include <EEPROM.h>

// ---------------- Pins ----------------
const uint8_t TA_TRIG = 9,  TA_ECHO = 10;   // direction A sensor
const uint8_t TB_TRIG = 11, TB_ECHO = 12;   // direction B sensor
const uint8_t A_R = A1, A_Y = A2, A_G = A3; // direction A lights
const uint8_t B_R = A4, B_Y = A5, B_G = 7;  // direction B lights

// ---------------- Tunable constants ----------------
// Traffic
// Traffic sensors hang over each lane on a gantry, pointing DOWN.
// Empty road reads about MOUNT_CM; a car underneath reads MOUNT_CM - car height.
// Measure your own mount height and toy-car height, then set DETECT_A / DETECT_B halfway between.
const int  MOUNT_CM  = 12;              // sensor height above the road (measure on the model)
const float DETECT_DEFAULT = 10.0;      // vehicle present if 2..10 cm (car roof), road = ~12 cm
float DETECT_A = DETECT_DEFAULT;        // lane A live value in cm: change from the dashboard ("RA=" command)
float DETECT_B = DETECT_DEFAULT;        // lane B live value ("RB=" command); both kept in EEPROM
// EEPROM layout: byte 0 = format marker, bytes 4-7 = DETECT_A (float), bytes 8-11 = DETECT_B (float)
const int  EE_MAGIC_ADDR = 0, EE_A_ADDR = 4, EE_B_ADDR = 8;
const uint8_t EE_MAGIC_V1 = 0xD7;       // older sketch: one whole-cm value at address 1
const uint8_t EE_MAGIC_V2 = 0xD8;       // older sketch: whole-cm A at 1, B at 2
const uint8_t EE_MAGIC    = 0xD9;       // current: decimal values per lane
const int  MEDIAN_OF = 3;               // pings per reading; the middle one is kept (1 = no filter)
const int  WINDOW    = 10;              // readings kept per direction
const int  LEAD_MIN  = 3;               // score lead needed for extension
const unsigned long BASE_GREEN_MS = 10000UL;
const unsigned long EXT_MS        = 5000UL;   // base + ext = 15 s cap
const unsigned long YELLOW_MS     = 2000UL;
// Rest on green: if nobody waits on the red lane, the green lane keeps its green.
const unsigned long MAX_REST_MS   = 60000UL;  // safety cap: switch anyway after 60 s of green

// Serial
const unsigned long HEARTBEAT_MS = 1000UL;    // resend status (resync after reconnect)
const unsigned long DETAIL_MS    = 250UL;     // numbers/countdowns are refreshed at most 4 times a second

// ---------------- Traffic state ----------------
// Each direction runs red -> yellow -> green -> yellow -> red.
// A_YELLOW / B_YELLOW = that direction is about to stop (green -> yellow -> red)
// A_READY  / B_READY  = that direction is about to go   (red -> yellow -> green)
// The other direction always shows red during any yellow, so both are never moving.
enum Phase { A_GREEN, A_YELLOW, B_READY, B_GREEN, B_YELLOW, A_READY };
Phase phase = A_GREEN;
unsigned long phaseStart = 0;
unsigned long greenLen = BASE_GREEN_MS;
bool extended = false;
bool resting  = false;   // green held because the other lane is empty
bool winA[WINDOW], winB[WINDOW];
uint8_t winIdx = 0;
float distA = -1, distB = -1;   // cm with decimals, -1 = no echo

// ---------------- Serial reporting ----------------
String lastTR, lastTRkey;
unsigned long lastTRsent = 0;
unsigned long lastHeartbeat = 0;

// =====================================================
// Sensor interface helpers
// =====================================================
float readCm(uint8_t trig, uint8_t echo) {
  digitalWrite(trig, LOW);
  delayMicroseconds(2);
  digitalWrite(trig, HIGH);
  delayMicroseconds(10);
  digitalWrite(trig, LOW);
  unsigned long d = pulseIn(echo, HIGH, 12000UL);  // ~2 m max
  if (d == 0) return -1;                           // invalid / no echo
  return d / 58.0;                                 // echo time (us) -> cm, keeps the decimals
}

// Median of MEDIAN_OF pings: one wild echo (e.g. 8, 3, 8) can't move the reading.
// "no echo" (-1) counts as a very large value, so it only wins if most pings got no echo.
float readMedianCm(uint8_t trig, uint8_t echo) {
  float v[5];
  int n = (MEDIAN_OF < 1) ? 1 : (MEDIAN_OF > 5 ? 5 : MEDIAN_OF);
  for (int i = 0; i < n; i++) {
    if (i > 0) delay(8);                         // let the last ping's echo die out
    float d = readCm(trig, echo);
    v[i] = (d < 0) ? 9999 : d;
  }
  for (int i = 1; i < n; i++) {                  // insertion sort (tiny array)
    float k = v[i]; int j = i - 1;
    while (j >= 0 && v[j] > k) { v[j + 1] = v[j]; j--; }
    v[j + 1] = k;
  }
  float m = v[n / 2];
  return (m >= 9999) ? -1 : m;
}

int countTrue(const bool *w) {
  int c = 0;
  for (int i = 0; i < WINDOW; i++) if (w[i]) c++;
  return c;
}

// =====================================================
// Module 3: Smart traffic light
// =====================================================
void setTraffic(Phase p) {
  bool aGreen  = (p == A_GREEN);
  bool aYellow = (p == A_YELLOW || p == A_READY);
  bool bGreen  = (p == B_GREEN);
  bool bYellow = (p == B_YELLOW || p == B_READY);
  digitalWrite(A_G, aGreen  ? HIGH : LOW);
  digitalWrite(A_Y, aYellow ? HIGH : LOW);
  digitalWrite(A_R, (!aGreen && !aYellow) ? HIGH : LOW);
  digitalWrite(B_G, bGreen  ? HIGH : LOW);
  digitalWrite(B_Y, bYellow ? HIGH : LOW);
  digitalWrite(B_R, (!bGreen && !bYellow) ? HIGH : LOW);
}

void sampleTraffic(bool isA) {
  if (isA) {
    distA = readMedianCm(TA_TRIG, TA_ECHO);
    winA[winIdx] = (distA >= 2 && distA <= DETECT_A);   // invalid = no vehicle
  } else {
    distB = readMedianCm(TB_TRIG, TB_ECHO);
    winB[winIdx] = (distB >= 2 && distB <= DETECT_B);
    winIdx = (winIdx + 1) % WINDOW;                       // advance after both sampled
  }
}

void changePhase(Phase p, unsigned long now) {
  phase = p;
  phaseStart = now;
  if (p == A_GREEN || p == B_GREEN) {
    greenLen = BASE_GREEN_MS;
    extended = false;
    resting  = false;
  }
  setTraffic(p);
}

// Called when a green has run its time. Returns true if the green should end now.
//   - other lane empty (score 0)  -> rest on green (no switch), up to MAX_REST_MS in total
//   - other lane has a car        -> one +5 s extension if this lane leads by LEAD_MIN, else switch
bool greenDone(int mine, int other, unsigned long elapsed) {
  if (elapsed >= MAX_REST_MS) return true;            // safety cap (e.g. a sensor that never sees the car)
  if (other == 0) { resting = true; return false; }   // nobody waiting on red: keep green
  resting = false;
  if (!extended && (mine - other) >= LEAD_MIN && elapsed < BASE_GREEN_MS + EXT_MS) {
    greenLen = BASE_GREEN_MS + EXT_MS;               // busy lane leads: extend once
    extended = true;
    return false;
  }
  return true;                                        // a car is waiting on red: give it its turn
}

void updateTraffic(unsigned long now) {
  unsigned long elapsed = now - phaseStart;
  int scoreA = countTrue(winA);
  int scoreB = countTrue(winB);

  switch (phase) {
    case A_GREEN:
      if (elapsed >= greenLen && greenDone(scoreA, scoreB, elapsed)) changePhase(A_YELLOW, now);
      break;
    case A_YELLOW:
      if (elapsed >= YELLOW_MS) changePhase(B_READY, now);   // A now red, B shows yellow
      break;
    case B_READY:
      if (elapsed >= YELLOW_MS) changePhase(B_GREEN, now);
      break;
    case B_GREEN:
      if (elapsed >= greenLen && greenDone(scoreB, scoreA, elapsed)) changePhase(B_YELLOW, now);
      break;
    case B_YELLOW:
      if (elapsed >= YELLOW_MS) changePhase(A_READY, now);   // B now red, A shows yellow
      break;
    case A_READY:
      if (elapsed >= YELLOW_MS) changePhase(A_GREEN, now);
      break;
  }
}

// =====================================================
// Serial Communication Module
// =====================================================
const char* phaseName(Phase p) {
  switch (p) {
    case A_GREEN:  return "A_GREEN";
    case A_YELLOW: return "A_YELLOW";
    case B_READY:  return "B_READY";
    case B_GREEN:  return "B_GREEN";
    case B_YELLOW: return "B_YELLOW";
    default:       return "A_READY";
  }
}

void report(unsigned long now) {
  unsigned long elapsed = now - phaseStart;
  bool isGreen = (phase == A_GREEN || phase == B_GREEN);
  unsigned long len = isGreen ? (resting ? MAX_REST_MS : greenLen) : YELLOW_MS;  // resting: time to the safety cap
  unsigned long left = (elapsed < len) ? len - elapsed : 0;

  // phase / extension changes are sent at once; scores, distances and the countdown at most every DETAIL_MS
  String trKey = String(phaseName(phase)) + (extended ? 1 : 0) + (resting ? 1 : 0);
  String tr = String("TR,phase=") + phaseName(phase) + ",a=" + countTrue(winA) +
              ",b=" + countTrue(winB) + ",ext=" + (extended ? 1 : 0) + ",rest=" + (resting ? 1 : 0) + ",left=" + left +
              ",green=" + greenLen + ",da=" + String(distA, 1) + ",db=" + String(distB, 1) +
              ",deta=" + String(DETECT_A, 2) + ",detb=" + String(DETECT_B, 2);
  bool beat = (now - lastHeartbeat >= HEARTBEAT_MS);
  if (beat || trKey != lastTRkey || (now - lastTRsent >= DETAIL_MS && tr != lastTR)) {
    Serial.println(tr); lastTR = tr; lastTRkey = trKey; lastTRsent = now;
    if (beat) lastHeartbeat = now;
  }
}

// =====================================================
// Arduino entry points
// =====================================================
void setup() {
  Serial.begin(9600);

  // load the saved detect range (the Uno resets every time the dashboard opens its port)
  uint8_t magic = EEPROM.read(EE_MAGIC_ADDR);
  float a = -1, b = -1;
  if (magic == EE_MAGIC) {                       // current format: decimals per lane
    EEPROM.get(EE_A_ADDR, a);
    EEPROM.get(EE_B_ADDR, b);
  } else if (magic == EE_MAGIC_V2) {             // older: whole cm per lane
    a = EEPROM.read(1); b = EEPROM.read(2);
  } else if (magic == EE_MAGIC_V1) {             // older: one whole-cm value for both
    a = b = EEPROM.read(1);
  }
  if (a >= 3 && a <= 100) DETECT_A = a;          // also rejects garbage / NaN
  if (b >= 3 && b <= 100) DETECT_B = b;

  pinMode(TA_TRIG, OUTPUT); pinMode(TA_ECHO, INPUT);
  pinMode(TB_TRIG, OUTPUT); pinMode(TB_ECHO, INPUT);
  pinMode(A_R, OUTPUT); pinMode(A_Y, OUTPUT); pinMode(A_G, OUTPUT);
  pinMode(B_R, OUTPUT); pinMode(B_Y, OUTPUT); pinMode(B_G, OUTPUT);

  for (int i = 0; i < WINDOW; i++) { winA[i] = false; winB[i] = false; }
  changePhase(A_GREEN, millis());

  Serial.println("BOOT,node2_traffic");
}

// Reads "RA=<cm>", "RB=<cm>" or "R=<cm>" lines (decimals OK) from the dashboard / Serial Monitor.
void handleSerial() {
  static String buf;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      bool setA = buf.startsWith("RA="), setB = buf.startsWith("RB="), setBoth = buf.startsWith("R=");
      if (setA || setB || setBoth) {
        float v = buf.substring(setBoth ? 2 : 3).toFloat();
        if (v >= 3 && v <= 100) {
          if (setA || setBoth) DETECT_A = v;
          if (setB || setBoth) DETECT_B = v;
          EEPROM.put(EE_A_ADDR, DETECT_A);       // put() only rewrites bytes that changed
          EEPROM.put(EE_B_ADDR, DETECT_B);
          EEPROM.update(EE_MAGIC_ADDR, EE_MAGIC);
          Serial.print("ACK,car counted at A 2-"); Serial.print(DETECT_A, 2);
          Serial.print(" cm, B 2-"); Serial.print(DETECT_B, 2); Serial.println(" cm (saved)");
        } else {
          Serial.println("ERR,range 3-100 (e.g. RA=7.95)");
        }
      }
      buf = "";
    } else if (buf.length() < 16) {
      buf += c;
    }
  }
}

void loop() {
  static unsigned long lastSense = 0;
  static uint8_t slot = 0;
  unsigned long now = millis();

  // one ultrasonic read per 60 ms, alternating A and B (avoids cross-talk)
  if (now - lastSense >= 60) {
    lastSense = now;
    sampleTraffic(slot == 0);
    slot = (slot + 1) % 2;
  }

  updateTraffic(now);
  report(now);
  handleSerial();
}