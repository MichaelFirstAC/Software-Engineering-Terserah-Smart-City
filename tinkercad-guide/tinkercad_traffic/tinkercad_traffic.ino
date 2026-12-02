// TINKERCAD-ONLY COPY: uses Tinkercad's 3-pin ultrasonic sensor (SIG pin).
// For the real build with 4-pin HC-SR04 sensors, use the sketch in firmware/ instead.
/*
  Smart City prototype - NODE 2 of 2 (Arduino Uno R3 #2)
  Team B5BC8 "Terserah" - COMP6100001 Software Engineering

  This board runs:
    3. Smart traffic light: overhead ultrasonic A (SIG D9) + B (SIG D11)  [4-pin: D9/D10, D11/D12]
                            -> direction A R/Y/G (A1/A2/A3), direction B R/Y/G (A4/A5/D7)
  Node 1 (streetlight_parking.ino) runs the streetlight and parking on a second Uno.
  Both boards report to the same Python dashboard over their own USB cable (9600 baud).

  Fail-safe default: standard timing (no extension) when readings are invalid.
*/

// ---------------- Sensor type ----------------
// Ultrasonic sensor type:
//   1 = 3-pin Parallax PING))) (GND, 5V, SIG) - the default "Ultrasonic Distance Sensor" in Tinkercad
//   0 = 4-pin HC-SR04 (VCC, TRIG, ECHO, GND)
// With the 3-pin sensor, SIG is used for both trigger and echo, so TRIG and ECHO are the same pin.
#define USE_PING 1

// ---------------- Pins ----------------
#if USE_PING
const uint8_t TA_TRIG = 9,  TA_ECHO = 9;    // lane A sensor SIG on D9
const uint8_t TB_TRIG = 11, TB_ECHO = 11;   // lane B sensor SIG on D11
#else
const uint8_t TA_TRIG = 9,  TA_ECHO = 10;   // lane A sensor TRIG D9, ECHO D10
const uint8_t TB_TRIG = 11, TB_ECHO = 12;   // lane B sensor TRIG D11, ECHO D12
#endif
const uint8_t A_R = A1, A_Y = A2, A_G = A3; // direction A lights
const uint8_t B_R = A4, B_Y = A5, B_G = 7;  // direction B lights

// ---------------- Tunable constants ----------------
// Traffic
// Traffic sensors hang over each lane on a gantry, pointing DOWN.
// Empty road reads about MOUNT_CM; a car underneath reads MOUNT_CM - car height.
// Measure your own mount height and toy-car height, then set DETECT_CM halfway between.
const int  MOUNT_CM  = 12;              // sensor height above the road (measure on the model)
const int  DETECT_CM = 10;              // vehicle present if 2..10 cm (car roof), road = ~12 cm
const int  WINDOW    = 10;              // readings kept per direction
const int  LEAD_MIN  = 3;               // score lead needed for extension
const unsigned long BASE_GREEN_MS = 10000UL;
const unsigned long EXT_MS        = 5000UL;   // base + ext = 15 s cap
const unsigned long YELLOW_MS     = 2000UL;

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
bool winA[WINDOW], winB[WINDOW];
uint8_t winIdx = 0;
int distA = -1, distB = -1;

// ---------------- Serial reporting ----------------
String lastTR, lastTRkey;
unsigned long lastTRsent = 0;
unsigned long lastHeartbeat = 0;

// =====================================================
// Sensor interface helpers
// =====================================================
int readCm(uint8_t trig, uint8_t echo) {
  pinMode(trig, OUTPUT);
  digitalWrite(trig, LOW);
  delayMicroseconds(2);
  digitalWrite(trig, HIGH);
  delayMicroseconds(USE_PING ? 5 : 10);
  digitalWrite(trig, LOW);
  pinMode(echo, INPUT);                            // 3-pin: switch SIG to listen for the echo
  unsigned long d = pulseIn(echo, HIGH, 12000UL);  // ~2 m max
  if (d == 0) return -1;                           // invalid / no echo
  return (int)(d / 58UL);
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
    distA = readCm(TA_TRIG, TA_ECHO);
    winA[winIdx] = (distA >= 2 && distA <= DETECT_CM);   // invalid = no vehicle
  } else {
    distB = readCm(TB_TRIG, TB_ECHO);
    winB[winIdx] = (distB >= 2 && distB <= DETECT_CM);
    winIdx = (winIdx + 1) % WINDOW;                       // advance after both sampled
  }
}

void changePhase(Phase p, unsigned long now) {
  phase = p;
  phaseStart = now;
  if (p == A_GREEN || p == B_GREEN) {
    greenLen = BASE_GREEN_MS;
    extended = false;
  }
  setTraffic(p);
}

void updateTraffic(unsigned long now) {
  unsigned long elapsed = now - phaseStart;
  int scoreA = countTrue(winA);
  int scoreB = countTrue(winB);

  switch (phase) {
    case A_GREEN:
      if (elapsed >= greenLen) {
        // extend once if A leads by LEAD_MIN or more (tie / small gap = standard timing)
        if (!extended && (scoreA - scoreB) >= LEAD_MIN) {
          greenLen = BASE_GREEN_MS + EXT_MS;
          extended = true;
        } else {
          changePhase(A_YELLOW, now);
        }
      }
      break;
    case A_YELLOW:
      if (elapsed >= YELLOW_MS) changePhase(B_READY, now);   // A now red, B shows yellow
      break;
    case B_READY:
      if (elapsed >= YELLOW_MS) changePhase(B_GREEN, now);
      break;
    case B_GREEN:
      if (elapsed >= greenLen) {
        if (!extended && (scoreB - scoreA) >= LEAD_MIN) {
          greenLen = BASE_GREEN_MS + EXT_MS;
          extended = true;
        } else {
          changePhase(B_YELLOW, now);
        }
      }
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
  unsigned long len = isGreen ? greenLen : YELLOW_MS;
  unsigned long left = (elapsed < len) ? len - elapsed : 0;

  // phase / extension changes are sent at once; scores, distances and the countdown at most every DETAIL_MS
  String trKey = String(phaseName(phase)) + (extended ? 1 : 0);
  String tr = String("TR,phase=") + phaseName(phase) + ",a=" + countTrue(winA) +
              ",b=" + countTrue(winB) + ",ext=" + (extended ? 1 : 0) + ",left=" + left +
              ",green=" + greenLen + ",da=" + distA + ",db=" + distB + ",det=" + DETECT_CM;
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

  pinMode(TA_TRIG, OUTPUT); pinMode(TA_ECHO, INPUT);
  pinMode(TB_TRIG, OUTPUT); pinMode(TB_ECHO, INPUT);
  pinMode(A_R, OUTPUT); pinMode(A_Y, OUTPUT); pinMode(A_G, OUTPUT);
  pinMode(B_R, OUTPUT); pinMode(B_Y, OUTPUT); pinMode(B_G, OUTPUT);

  for (int i = 0; i < WINDOW; i++) { winA[i] = false; winB[i] = false; }
  changePhase(A_GREEN, millis());

  Serial.println("BOOT,node2_traffic");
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
}
