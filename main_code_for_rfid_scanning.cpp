#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <ESP32Servo.h>
#include <esp_task_wdt.h>

// -------------------------------------------------------
// G5 Library Kiosk
// Microcontroller : ESP32-S3 N16R8
// Stepper Driver  : TB6600 (800 steps/rev, Common Anode)
// Stepper Motor   : NEMA 23
// RFID            : TX only — RFID TX → ESP32 RX only
// -------------------------------------------------------

// --- RTC Memory Storage ---
RTC_DATA_ATTR int transactionCount = 0;

// --- Pin Arrangement ---
#define LCD_SDA       8
#define LCD_SCL       9
#define STEP_PIN      10    // TB6600 PUL-
#define DIR_PIN       11    // TB6600 DIR-
#define SERVO_PIN     13
#define RFID_USER_RX  16    // RFID Module 1 TX → ESP32 Pin 16
#define RFID_BOOK_RX  17    // RFID Module 2 TX → ESP32 Pin 17
#define TRIG1         6     // Ultrasonic 1 — Book presence
#define ECHO1         7
#define TRIG2         3     // Ultrasonic 2 — Hand clearance
#define ECHO2         4
#define BTN_UP        14
#define BTN_DOWN      21
#define BTN_LEFT      38
#define BTN_RIGHT     39
#define BTN_SELECT    40

// --- Timing Constants ---
#define GATE_TIMEOUT_MS   60000UL   // 1 minute gate open
#define SCAN_TIMEOUT_MS   60000UL   // 1 minute scan wait
#define DEBOUNCE_MS       300UL
#define WDT_TIMEOUT_MS    90000     // 90s watchdog matches timeouts

// -------------------------------------------------------
// TB6600 Stepper Settings
// Common Anode: PUL+ DIR+ tied to 5V
// ESP32 drives PUL- DIR- (active LOW pulse)
// Idle state = HIGH on both pins
// -------------------------------------------------------
#define STEPS_PER_SLOT    400
#define STEP_DELAY_US     800
#define STEPS_PER_BATCH   10

// --- LCD Object ---
LiquidCrystal_I2C lcd(0x27, 16, 2);

// --- Servo Object ---
Servo gateServo;

// --- State Machine ---
enum KioskState {
  MENU_NAV,
  AUTH_USER,
  WAIT_BOOK,
  SCAN_BOOK,
  ROTATE_ARRAY
};
KioskState currentState = MENU_NAV;

// --- Global Variables ---
String userId             = "";
String bookId             = "";
unsigned long stateTimer  = 0;

// --- LCD Flags ---
bool lcdMenuDrawn         = false;
bool scanMsgShown         = false;

// --- Rotation Flags ---
bool rotatingDisplayed    = false;
bool isRotating           = false;
int  stepsRemaining       = 0;

// -------------------------------------------------------
// READ RFID
// Handles \r\n  \n  no terminator  raw bytes
// Returns clean UPPERCASE string within 200ms
// TX = -1 so ESP32 never sends to RFID module
// -------------------------------------------------------
String readRFID(HardwareSerial &port) {
  String result = "";
  unsigned long start = millis();

  while (millis() - start < 200) {
    while (port.available() > 0) {
      char c = (char)port.read();
      if (c == '\r' || c == '\n' || c == ' ') continue;
      if (isprint(c)) result += c;
    }
    if (result.length() > 0 && !port.available()) break;
    delay(5);
  }

  result.trim();
  result.toUpperCase();
  return result;
}

// -------------------------------------------------------
// ULTRASONIC DISTANCE
// Returns 999.0 if nothing detected
// -------------------------------------------------------
float getDistance(int trig, int echo) {
  digitalWrite(trig, LOW);
  delayMicroseconds(2);
  digitalWrite(trig, HIGH);
  delayMicroseconds(10);
  digitalWrite(trig, LOW);
  long duration = pulseIn(echo, HIGH, 20000);
  return (duration == 0) ? 999.0f : (duration * 0.034f / 2.0f);
}

// -------------------------------------------------------
// GO TO MENU
// Resets ALL variables and flags cleanly
// -------------------------------------------------------
void goToMenu() {
  userId            = "";
  bookId            = "";
  lcdMenuDrawn      = false;
  scanMsgShown      = false;
  rotatingDisplayed = false;
  isRotating        = false;
  stepsRemaining    = 0;
  currentState      = MENU_NAV;
}

// -------------------------------------------------------
// SETUP
// -------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("=============================");
  Serial.println("  G5 Library Kiosk Starting  ");
  Serial.println("=============================");

  // -------------------------------------------------------
  // RFID Serial Ports
  // TX = -1 : ESP32 does NOT send to RFID (one way only)
  // RFID Module TX → ESP32 RX pin
  // -------------------------------------------------------
  Serial2.begin(9600, SERIAL_8N1, RFID_USER_RX, -1);
  Serial1.begin(9600, SERIAL_8N1, RFID_BOOK_RX, -1);
  delay(100);
  while (Serial1.available()) Serial1.read();
  while (Serial2.available()) Serial2.read();
  Serial.println("RFID ready — RX only (TX = -1)");

  // --- LCD ---
  Wire.begin(LCD_SDA, LCD_SCL);
  lcd.init();
  lcd.backlight();
  Serial.println("LCD ready");

  // -------------------------------------------------------
  // TB6600 Stepper — Common Anode
  // PUL+ → 5V   PUL- → Pin 10
  // DIR+ → 5V   DIR- → Pin 11
  // Both idle HIGH — step pulse is active LOW
  // -------------------------------------------------------
  pinMode(STEP_PIN, OUTPUT);
  pinMode(DIR_PIN,  OUTPUT);
  digitalWrite(STEP_PIN, HIGH);
  digitalWrite(DIR_PIN,  HIGH);
  Serial.println("Stepper ready — Common Anode idle HIGH");
  Serial.println("Steps per slot: " + String(STEPS_PER_SLOT));

  // --- Servo ---
  ESP32PWM::allocateTimer(0);
  gateServo.setPeriodHertz(50);
  gateServo.attach(SERVO_PIN, 500, 2400);
  gateServo.write(0);
  Serial.println("Servo ready — gate closed");

  // --- Ultrasonic ---
  pinMode(TRIG1, OUTPUT); pinMode(ECHO1, INPUT);
  pinMode(TRIG2, OUTPUT); pinMode(ECHO2, INPUT);
  digitalWrite(TRIG1, LOW);
  digitalWrite(TRIG2, LOW);
  Serial.println("Ultrasonic sensors ready");

  // --- Buttons ---
  pinMode(BTN_UP,     INPUT_PULLUP);
  pinMode(BTN_DOWN,   INPUT_PULLUP);
  pinMode(BTN_LEFT,   INPUT_PULLUP);
  pinMode(BTN_RIGHT,  INPUT_PULLUP);
  pinMode(BTN_SELECT, INPUT_PULLUP);
  Serial.println("Buttons ready");

  // --- Watchdog Timer ---
  esp_task_wdt_config_t wdt_config = {
    .timeout_ms     = WDT_TIMEOUT_MS,
    .idle_core_mask = 0,
    .trigger_panic  = true
  };
  esp_task_wdt_reconfigure(&wdt_config);
  esp_task_wdt_add(NULL);
  Serial.println("Watchdog ready — 90s timeout");

  // --- Startup Screen ---
  lcd.clear();
  lcd.setCursor(2, 0); lcd.print("G5 LIBRARY");
  lcd.setCursor(3, 1); lcd.print("KIOSK v1.0");
  delay(1500);
  lcd.clear();

  Serial.println("Setup complete — entering loop");
  Serial.println("=============================");
}

// -------------------------------------------------------
// MAIN LOOP
// -------------------------------------------------------
void loop() {
  esp_task_wdt_reset();

  switch (currentState) {

    // -------------------------------------------------------
    case MENU_NAV:
      if (!lcdMenuDrawn) {
        lcd.clear();
        lcd.setCursor(0, 0); lcd.print("1. RETURN BOOK  ");
        lcd.setCursor(0, 1); lcd.print("TRANS: ");
        lcd.print(transactionCount);
        lcdMenuDrawn = true;
        Serial.println("Menu shown. Transactions: "
                       + String(transactionCount));
      }

      if (digitalRead(BTN_SELECT) == LOW) {
        delay(DEBOUNCE_MS);
        if (digitalRead(BTN_SELECT) == LOW) {
          while (Serial1.available()) Serial1.read();
          while (Serial2.available()) Serial2.read();
          lcd.clear();
          lcd.setCursor(0, 0); lcd.print("SCAN STUDENT ID");
          lcd.setCursor(0, 1); lcd.print("USE RFID CARD  ");
          lcdMenuDrawn = false;
          currentState = AUTH_USER;
          Serial.println("BTN → State: AUTH_USER");
        }
      }
      break;

    // -------------------------------------------------------
    case AUTH_USER:
      if (Serial2.available()) {
        userId = readRFID(Serial2);
        Serial.println("User RFID: [" + userId + "]");

        if (userId.length() == 0) {
          lcd.clear();
          lcd.setCursor(0, 0); lcd.print("INVALID SCAN");
          lcd.setCursor(0, 1); lcd.print("TRY AGAIN");
          delay(2000);
          lcd.clear();
          lcd.setCursor(0, 0); lcd.print("SCAN STUDENT ID");
          lcd.setCursor(0, 1); lcd.print("USE RFID CARD  ");
          break;
        }

        Serial.println("User OK: " + userId);
        lcd.clear();
        String displayId = userId.length() > 12
                           ? userId.substring(0, 12) : userId;
        lcd.setCursor(0, 0); lcd.print("ID:" + displayId);
        lcd.setCursor(0, 1); lcd.print("OPENING GATE...");

        gateServo.write(90);
        stateTimer   = millis();
        currentState = WAIT_BOOK;
        Serial.println("Gate open → State: WAIT_BOOK");
      }
      break;

    // -------------------------------------------------------
    case WAIT_BOOK:
      // --- Timeout check ---
      if (millis() - stateTimer > GATE_TIMEOUT_MS) {
        gateServo.write(0);
        lcd.clear();
        lcd.setCursor(0, 0); lcd.print("TIMEOUT!");
        lcd.setCursor(0, 1); lcd.print("TRY AGAIN");
        Serial.println("Timeout → closing gate → MENU");
        delay(2000);
        goToMenu();
        break;
      }

      // --- Show countdown on row 0 ---
      {
        unsigned long elapsed  = millis() - stateTimer;
        unsigned long remainMs = (elapsed < GATE_TIMEOUT_MS)
                                 ? GATE_TIMEOUT_MS - elapsed : 0;
        int remainSec = remainMs / 1000;
        lcd.setCursor(0, 0);
        String timeMsg = "GATE OPEN " + String(remainSec) + "s  ";
        while (timeMsg.length() < 16) timeMsg += " ";
        lcd.print(timeMsg);
      }

      // --- Book detection ---
      if (getDistance(TRIG1, ECHO1) < 10.0f) {

        // CHANGED: Hand must be > 35cm away (was 20cm)
        if (getDistance(TRIG2, ECHO2) > 35.0f) {
          gateServo.write(0);
          delay(300);
          while (Serial1.available()) Serial1.read();

          lcd.clear();
          lcd.setCursor(0, 0); lcd.print("BOOK DETECTED!");
          lcd.setCursor(0, 1); lcd.print("SCAN RFID TAG  ");

          scanMsgShown = false;
          stateTimer   = millis();
          currentState = SCAN_BOOK;
          Serial.println("Book placed → State: SCAN_BOOK");

        } else {
          // Show exact hand distance so user knows how far to move
          lcd.setCursor(0, 1);
          float handDist = getDistance(TRIG2, ECHO2);
          String msg = "HAND:" + String((int)handDist)
                       + "cm MOVE BACK";
          while (msg.length() < 16) msg += " ";
          lcd.print(msg);
          Serial.println("Hand too close: " + String(handDist) + "cm");
        }

      } else {
        lcd.setCursor(0, 1); lcd.print("PLACE BOOK...   ");
      }
      break;

    // -------------------------------------------------------
    case SCAN_BOOK:

      // CHANGED: Check RFID FIRST — instant response if tag present
      // Scan is continuous — no delay waiting
      if (Serial1.available()) {
        bookId = readRFID(Serial1);
        Serial.println("Book RFID: [" + bookId + "]");

        if (bookId.length() > 0) {
          // Valid scan — proceed immediately
          Serial.println("Book OK: " + bookId);
          Serial.println("LOG → User: " + userId
                         + " | Book: " + bookId);

          lcd.clear();
          lcd.setCursor(0, 0); lcd.print("BOOK ACCEPTED!");
          lcd.setCursor(0, 1); lcd.print("STORING...      ");

          currentState = ROTATE_ARRAY;
          Serial.println("State: ROTATE_ARRAY");
          break; // Exit immediately — no waiting
        }
        // Empty scan — keep waiting
        scanMsgShown = false;
      }

      // Timeout — only if NO valid scan received
      if (millis() - stateTimer > SCAN_TIMEOUT_MS) {
        lcd.clear();
        lcd.setCursor(0, 0); lcd.print("SCAN TIMEOUT!");
        lcd.setCursor(0, 1); lcd.print("TRY AGAIN");
        Serial.println("Scan timeout → MENU");
        delay(2000);
        goToMenu();
        break;
      }

      // Show countdown while waiting for scan
      {
        unsigned long elapsed  = millis() - stateTimer;
        unsigned long remainMs = (elapsed < SCAN_TIMEOUT_MS)
                                 ? SCAN_TIMEOUT_MS - elapsed : 0;
        int remainSec = remainMs / 1000;
        lcd.setCursor(0, 0); lcd.print("SCAN BOOK TAG   ");
        lcd.setCursor(0, 1);
        String waitMsg = "WAITING " + String(remainSec) + "s...  ";
        while (waitMsg.length() < 16) waitMsg += " ";
        lcd.print(waitMsg);
      }
      break;

    // -------------------------------------------------------
    case ROTATE_ARRAY:

      // STEP 1: Show LCD first — break so screen refreshes
      if (!rotatingDisplayed) {
        lcd.clear();
        lcd.setCursor(0, 0); lcd.print("RETURN COMPLETE!");
        lcd.setCursor(0, 1); lcd.print("ROTATING...     ");
        Serial.println("Rotating " + String(STEPS_PER_SLOT)
                       + " steps at " + String(STEP_DELAY_US) + "us");
        stepsRemaining    = STEPS_PER_SLOT;
        isRotating        = true;
        rotatingDisplayed = true;
        break;
      }

      // STEP 2: Run multiple steps per loop — fast and non blocking
      if (isRotating && stepsRemaining > 0) {
        int batch = min(STEPS_PER_BATCH, stepsRemaining);

        for (int i = 0; i < batch; i++) {
          digitalWrite(DIR_PIN,  LOW);          // CW direction
          delayMicroseconds(5);                 // DIR setup time
          digitalWrite(STEP_PIN, LOW);          // Pulse start
          delayMicroseconds(STEP_DELAY_US);     // Hold
          digitalWrite(STEP_PIN, HIGH);         // Pulse end
          delayMicroseconds(STEP_DELAY_US);     // Gap
        }

        stepsRemaining -= batch;
        esp_task_wdt_reset();

        // Update LCD progress bar every 50 steps
        if (stepsRemaining % 50 == 0) {
          int progress = map(stepsRemaining,
                             STEPS_PER_SLOT, 0, 0, 12);
          String bar = "[";
          for (int i = 0; i < 12; i++) {
            bar += (i < progress) ? "#" : "-";
          }
          bar += "]";
          lcd.setCursor(0, 0); lcd.print("RETURN COMPLETE!");
          lcd.setCursor(0, 1); lcd.print(bar + "  ");
          Serial.println("Steps left: " + String(stepsRemaining));
        }
        break;
      }

      // STEP 3: Rotation complete
      if (isRotating && stepsRemaining == 0) {
        isRotating = false;
        transactionCount++;

        Serial.println("Rotation done!");
        Serial.println("Transactions: " + String(transactionCount));
        Serial.println("User: " + userId + " | Book: " + bookId);

        lcd.clear();
        lcd.setCursor(0, 0); lcd.print("  STORED OK!    ");
        lcd.setCursor(0, 1); lcd.print(" THANK YOU :)   ");
        delay(5000);
        goToMenu();
        Serial.println("State → MENU_NAV");
      }
      break;
  }
}