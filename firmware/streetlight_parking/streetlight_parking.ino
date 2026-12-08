/*
  Smart City prototype - NODE 1 of 2 (Arduino Uno R3 #1)
  Team B5BC8 "Terserah" - COMP6100001 Software Engineering

  This board runs:
    1. Smart streetlight : LDR (A0) + PIR (D2) -> lamp LED (D8)
    2. Smart parking     : HC-SR04 (D3/D4)     -> green LED (D5) / red LED (D6)
  Node 2 (traffic.ino) runs the traffic light on a second Uno.
  Both boards report to the same Python dashboard over their own USB cable (9600 baud).

  Fail-safe defaults: light OFF, parking FREE.

  Serial commands (Serial Monitor, 9600 baud, line ending "Newline"):
    T=350   set the dark threshold (50-900)
    DARK    DEBUG: pretend the LDR reads 100 (night)
    LIGHT   DEBUG: pretend the LDR reads 900 (day)
    L=250   DEBUG: pretend the LDR reads any value 0-1023
    AUTO    go back to the real LDR
    CLR     clear the PIR fault now (it comes back if the PIR stays HIGH another 60 s)
    CAR     DEBUG: pretend the parking sensor reads 4 cm (car in the bay)
    EMPTY   DEBUG: pretend the parking sensor reads 30 cm (empty bay)
    D=6     DEBUG: pretend the parking sensor reads any distance 0-400 cm
    PAUTO   go back to the real parking sensor
*/

// ---------------- Pins ----------------
const uint8_t PIN_LDR     = A0;
const uint8_t PIN_PIR     = 2;
const uint8_t PIN_STL_LED = 8;

const uint8_t PK_TRIG = 3, PK_ECHO = 4, PK_GREEN = 5, PK_RED = 6;

// ---------------- Tunable constants ----------------
// Streetlight
int DARK_ON  = 250;                     // dark when LDR < DARK_ON  (change with "T=")
int DARK_OFF = 300;                     // light again when LDR > DARK_OFF (hysteresis)
const unsigned long PIR_WARMUP_MS = 30000UL;  // ignore PIR after boot
const unsigned long PIR_MIN_HIGH_MS = 300UL;  // PIR must stay HIGH this long to count as motion (filters short false blips)
const unsigned long HOLD_MS       = 10000UL;  // keep light on after last motion
const unsigned long PIR_STUCK_MS  = 60000UL;  // PIR HIGH this long = fault -> light OFF

// Parking
const int  PK_OCC_CM  = 8;              // occupied if distance < 8 cm
const int  PK_FREE_CM = 12;             // free if distance >= 12 cm (or invalid)
const int  PK_CONFIRM = 3;              // consecutive readings needed to change state

// Serial
const unsigned long HEARTBEAT_MS = 1000UL;    // resend status (resync after reconnect)
const unsigned long DETAIL_MS    = 250UL;     // numbers/countdowns are refreshed at most 4 times a second

// ---------------- Streetlight state ----------------
bool isDark = false;
bool stlOn = false;
bool pirFault = false;
unsigned long lastMotion = 0;
unsigned long pirHighSince = 0;
bool pirWasHigh = false;
int ldrValue = 0;
int distOverride = -1;  // DEBUG: -1 = use the real parking sensor, 0..400 = fake distance in cm
int ldrOverride = -1;   // DEBUG: -1 = use the real LDR, 0..1023 = fake reading (set from Serial)

// ---------------- Parking state ----------------
bool parkOccupied = false;
int  parkCount = 0;          // consecutive readings disagreeing with current state
int  parkDist = -1;

// ---------------- Serial reporting ----------------
String lastSL, lastPK, lastSLkey, lastPKkey;
unsigned long lastSLsent = 0, lastPKsent = 0;
unsigned long lastHeartbeat = 0;

// =====================================================
// Sensor interface helper
// =====================================================
int readCm(uint8_t trig, uint8_t echo) {
  digitalWrite(trig, LOW);
  delayMicroseconds(2);
  digitalWrite(trig, HIGH);
  delayMicroseconds(10);
  digitalWrite(trig, LOW);
  unsigned long d = pulseIn(echo, HIGH, 12000UL);  // ~2 m max
  if (d == 0) return -1;                           // invalid / no echo
  return (int)(d / 58UL);
}

// =====================================================
// Module 1: Smart streetlight
// =====================================================
void updateStreetlight(unsigned long now) {
  ldrValue = (ldrOverride >= 0) ? ldrOverride : analogRead(PIN_LDR);

  // darkness with hysteresis
  if (!isDark && ldrValue < DARK_ON)  isDark = true;
  if (isDark  && ldrValue > DARK_OFF) isDark = false;

  // PIR (ignored during warm-up)
  bool pir = digitalRead(PIN_PIR) == HIGH;
  if (now < PIR_WARMUP_MS) pir = false;

  if (pir) {
    if (!pirWasHigh) pirHighSince = now;
    pirWasHigh = true;
    if (now - pirHighSince > PIR_STUCK_MS) pirFault = true;   // stuck HIGH
    if (now - pirHighSince >= PIR_MIN_HIGH_MS) lastMotion = now;   // ignore blips shorter than 300 ms
  } else {
    pirWasHigh = false;
    pirFault = false;
  }

  bool recentMotion = (lastMotion != 0) && (now - lastMotion < HOLD_MS);
  stlOn = isDark && recentMotion && !pirFault;   // dark AND motion (with hold)
  digitalWrite(PIN_STL_LED, stlOn ? HIGH : LOW);
}

// =====================================================
// Module 2: Smart parking
// =====================================================
void updateParking() {
  parkDist = (distOverride >= 0) ? distOverride : readCm(PK_TRIG, PK_ECHO);
  // a fake reading still goes through the 3-reading confirmation below, like a real car would

  bool wantOcc;
  if (parkDist < 0) {
    wantOcc = false;                       // invalid -> fail-safe FREE
  } else if (parkDist < PK_OCC_CM) {
    wantOcc = true;
  } else if (parkDist >= PK_FREE_CM) {
    wantOcc = false;
  } else {
    wantOcc = parkOccupied;                // dead band: keep current state
  }

  if (wantOcc != parkOccupied) {
    parkCount++;
    if (parkCount >= PK_CONFIRM) {
      parkOccupied = wantOcc;
      parkCount = 0;
    }
  } else {
    parkCount = 0;
  }

  digitalWrite(PK_GREEN, parkOccupied ? LOW : HIGH);
  digitalWrite(PK_RED,   parkOccupied ? HIGH : LOW);
}

// =====================================================
// Serial Communication Module
// =====================================================
void report(unsigned long now) {
  bool pirIn = digitalRead(PIN_PIR) == HIGH;                       // raw PIR pin, even during warm-up
  unsigned long warm = (now < PIR_WARMUP_MS) ? PIR_WARMUP_MS - now : 0;
  unsigned long hold = (lastMotion != 0 && now - lastMotion < HOLD_MS) ? HOLD_MS - (now - lastMotion) : 0;

  // "key" fields: a change here is sent at once. Detail fields (numbers, countdowns) at most every DETAIL_MS.
  String slKey = String(isDark ? 1 : 0) + (stlOn ? 1 : 0) + (pirFault ? 1 : 0) + (ldrOverride >= 0 ? 1 : 0) + (pirIn ? 1 : 0) + (warm > 0 ? 1 : 0);
  String sl = String("SL,ldr=") + ldrValue + ",forced=" + (ldrOverride >= 0 ? 1 : 0) + ",dark=" + (isDark ? 1 : 0) +
              ",led=" + (stlOn ? 1 : 0) + ",fault=" + (pirFault ? 1 : 0) + ",pir=" + (pirIn ? 1 : 0) +
              ",warm=" + warm + ",hold=" + hold + ",ton=" + DARK_ON + ",toff=" + DARK_OFF;
  String pkKey = String(parkOccupied ? 1 : 0) + parkCount + (distOverride >= 0 ? 1 : 0);
  String pk = String("PK,dist=") + parkDist + ",forced=" + (distOverride >= 0 ? 1 : 0) + ",state=" + (parkOccupied ? "OCC" : "FREE") +
              ",cnt=" + parkCount + ",need=" + PK_CONFIRM + ",occ=" + PK_OCC_CM + ",free=" + PK_FREE_CM;

  bool beat = (now - lastHeartbeat >= HEARTBEAT_MS);
  if (beat || slKey != lastSLkey || (now - lastSLsent >= DETAIL_MS && sl != lastSL)) {
    Serial.println(sl); lastSL = sl; lastSLkey = slKey; lastSLsent = now;
  }
  if (beat || pkKey != lastPKkey || (now - lastPKsent >= DETAIL_MS && pk != lastPK)) {
    Serial.println(pk); lastPK = pk; lastPKkey = pkKey; lastPKsent = now;
  }
  if (beat) lastHeartbeat = now;
}

// Optional command: "T=350" sets dark threshold (50..900); band stays +100
void handleSerial() {
  static String buf;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (buf.startsWith("T=")) {
        int v = buf.substring(2).toInt();
        if (v >= 50 && v <= 900) {
          DARK_ON = v;
          DARK_OFF = v + 100;
          Serial.print("ACK,T=");
          Serial.println(v);
        } else {
          Serial.println("ERR,T range 50-900");
        }
      }
      // ---- DEBUG: fake the LDR for testing without covering it ----
      else if (buf == "DARK")  { ldrOverride = 100; Serial.println("ACK,LDR forced dark (100)"); }
      else if (buf == "LIGHT") { ldrOverride = 900; Serial.println("ACK,LDR forced light (900)"); }
      else if (buf == "AUTO")  { ldrOverride = -1;  Serial.println("ACK,LDR back to real sensor"); }
      else if (buf == "CLR")   { pirFault = false; pirHighSince = millis(); Serial.println("ACK,PIR fault cleared (60 s stuck timer restarted)"); }
      // ---- DEBUG: fake the parking sensor for testing without a car ----
      else if (buf == "CAR")   { distOverride = 4;  Serial.println("ACK,parking forced car (4 cm)"); }
      else if (buf == "EMPTY") { distOverride = 30; Serial.println("ACK,parking forced empty (30 cm)"); }
      else if (buf == "PAUTO") { distOverride = -1; Serial.println("ACK,parking back to real sensor"); }
      else if (buf.startsWith("D=")) {
        int v = buf.substring(2).toInt();
        if (v >= 0 && v <= 400) { distOverride = v; Serial.print("ACK,parking forced "); Serial.print(v); Serial.println(" cm"); }
        else Serial.println("ERR,D range 0-400");
      }
      else if (buf.startsWith("L=")) {
        int v = buf.substring(2).toInt();
        if (v >= 0 && v <= 1023) { ldrOverride = v; Serial.print("ACK,LDR forced "); Serial.println(v); }
        else Serial.println("ERR,L range 0-1023");
      }
      buf = "";
    } else if (buf.length() < 16) {
      buf += c;
    }
  }
}

// =====================================================
// Arduino entry points
// =====================================================
void setup() {
  Serial.begin(9600);

  pinMode(PIN_PIR, INPUT);
  pinMode(PIN_STL_LED, OUTPUT);
  pinMode(PK_TRIG, OUTPUT); pinMode(PK_ECHO, INPUT);
  pinMode(PK_GREEN, OUTPUT); pinMode(PK_RED, OUTPUT);

  // fail-safe start state
  digitalWrite(PIN_STL_LED, LOW);
  digitalWrite(PK_GREEN, HIGH);
  digitalWrite(PK_RED, LOW);

  Serial.println("BOOT,node1_streetlight_parking");
}

void loop() {
  static unsigned long lastSense = 0;
  unsigned long now = millis();

  updateStreetlight(now);
  handleSerial();

  // parking sensor read every 60 ms
  if (now - lastSense >= 60) {
    lastSense = now;
    updateParking();
  }

  report(now);
}