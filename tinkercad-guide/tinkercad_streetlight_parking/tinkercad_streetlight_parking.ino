// TINKERCAD-ONLY COPY: uses Tinkercad's 3-pin ultrasonic sensor (SIG pin).
// For the real build with 4-pin HC-SR04 sensors, use the sketch in firmware/ instead.
/*
  Smart City prototype - NODE 1 of 2 (Arduino Uno R3 #1)
  Team B5BC8 "Terserah" - COMP6100001 Software Engineering

  This board runs:
    1. Smart streetlight : LDR (A0) + PIR (D2) -> lamp LED (D8)
    2. Smart parking     : ultrasonic SIG D3 (4-pin: D3/D4) -> green LED (D5) / red LED (D6)
  Node 2 (traffic.ino) runs the traffic light on a second Uno.
  Both boards report to the same Python dashboard over their own USB cable (9600 baud).

  Fail-safe defaults: light OFF, parking FREE.
*/

// ---------------- Sensor type ----------------
// Ultrasonic sensor type:
//   1 = 3-pin Parallax PING))) (GND, 5V, SIG) - the default "Ultrasonic Distance Sensor" in Tinkercad
//   0 = 4-pin HC-SR04 (VCC, TRIG, ECHO, GND)
// With the 3-pin sensor, SIG is used for both trigger and echo, so TRIG and ECHO are the same pin.
#define USE_PING 1

// ---------------- Pins ----------------
const uint8_t PIN_LDR     = A0;
const uint8_t PIN_PIR     = 2;
const uint8_t PIN_STL_LED = 8;

#if USE_PING
const uint8_t PK_TRIG = 3, PK_ECHO = 3;   // 3-pin sensor: SIG on D3
#else
const uint8_t PK_TRIG = 3, PK_ECHO = 4;   // 4-pin sensor: TRIG D3, ECHO D4
#endif
const uint8_t PK_GREEN = 5, PK_RED = 6;

// ---------------- Tunable constants ----------------
// Streetlight
int DARK_ON  = 300;                     // dark when LDR < DARK_ON  (change with "T=")
int DARK_OFF = 400;                     // light again when LDR > DARK_OFF (hysteresis)
const unsigned long PIR_WARMUP_MS = 30000UL;  // ignore PIR after boot
const unsigned long HOLD_MS       = 10000UL;  // keep light on after last motion
const unsigned long PIR_STUCK_MS  = 60000UL;  // PIR HIGH this long = fault -> light OFF

// Parking
const int  PK_OCC_CM  = 15;             // occupied if distance < 15 cm
const int  PK_FREE_CM = 20;             // free if distance >= 20 cm (or invalid)
const int  PK_CONFIRM = 3;              // consecutive readings needed to change state

// Serial
const unsigned long HEARTBEAT_MS = 1000UL;    // resend status (resync after reconnect)

// ---------------- Streetlight state ----------------
bool isDark = false;
bool stlOn = false;
bool pirFault = false;
unsigned long lastMotion = 0;
unsigned long pirHighSince = 0;
bool pirWasHigh = false;
int ldrValue = 0;

// ---------------- Parking state ----------------
bool parkOccupied = false;
int  parkCount = 0;          // consecutive readings disagreeing with current state
int  parkDist = -1;

// ---------------- Serial reporting ----------------
String lastSL, lastPK;
unsigned long lastHeartbeat = 0;

// =====================================================
// Sensor interface helper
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

// =====================================================
// Module 1: Smart streetlight
// =====================================================
void updateStreetlight(unsigned long now) {
  ldrValue = analogRead(PIN_LDR);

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
    lastMotion = now;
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
  parkDist = readCm(PK_TRIG, PK_ECHO);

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
  String sl = String("SL,ldr=") + ldrValue + ",dark=" + (isDark ? 1 : 0) +
              ",led=" + (stlOn ? 1 : 0) + ",fault=" + (pirFault ? 1 : 0);
  String pk = String("PK,dist=") + parkDist + ",state=" + (parkOccupied ? "OCC" : "FREE");

  bool beat = (now - lastHeartbeat >= HEARTBEAT_MS);
  // send on change, or all lines on heartbeat (resync after reconnect)
  if (beat || sl != lastSL) { Serial.println(sl); lastSL = sl; }
  if (beat || pk != lastPK) { Serial.println(pk); lastPK = pk; }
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
