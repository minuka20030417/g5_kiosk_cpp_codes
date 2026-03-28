/* * G5 Library Kiosk - Absolute Positioning Test
 * Logic: Type '1' for Slot 1, '4' for Slot 4, etc.
 * Wiring: PUL- (GPIO 10), DIR- (GPIO 11), PUL+/DIR+ to 5V
 */

const int STEP_PIN = 10; 
const int DIR_PIN  = 11; 

int currentSlot = 1;      // Tracking current physical position
const int stepsPerSlot = 133; 

void setup() {
  Serial.begin(115200);
  
  // S3 Power-up stability delay
  delay(2000); 

  pinMode(STEP_PIN, OUTPUT);
  pinMode(DIR_PIN, OUTPUT);
  
  // Set to HIGH (Idle state for Common Anode)
  digitalWrite(STEP_PIN, HIGH);
  digitalWrite(DIR_PIN, HIGH);

  Serial.println("\n--- G5 SLOT SELECTOR ONLINE ---");
  Serial.println("Ensure Slot 1 is manually aligned before starting.");
  Serial.println("Type a slot number (1-6):");
}

void loop() {
  if (Serial.available() > 0) {
    char incomingByte = Serial.read();
    
    // Ignore newline/carriage return characters
    if (incomingByte == '\n' || incomingByte == '\r') return;

    int targetSlot = incomingByte - '0'; 

    if (targetSlot >= 1 && targetSlot <= 6) {
      executeMovement(targetSlot);
    } else {
      Serial.println("Error: Use digits 1 to 6.");
    }
  }
}

void executeMovement(int target) {
  if (target == currentSlot) {
    Serial.printf("Already at Slot %d\n", target);
    return;
  }

  int slotsToMove = target - currentSlot;
  
  // Direction Logic
  if (slotsToMove > 0) {
    digitalWrite(DIR_PIN, LOW); // Clockwise
    Serial.printf("Moving Forward to Slot %d...\n", target);
  } else {
    digitalWrite(DIR_PIN, HIGH); // Counter-Clockwise
    Serial.printf("Moving Backward to Slot %d...\n", target);
    slotsToMove = -slotsToMove; // Convert to positive for the loop
  }

  int totalSteps = slotsToMove * stepsPerSlot;

  for (int x = 0; x < totalSteps; x++) {
    digitalWrite(STEP_PIN, LOW);
    delayMicroseconds(1500); // 1.5ms pulse is very reliable for TB6600
    digitalWrite(STEP_PIN, HIGH);
    delayMicroseconds(1500);
  }

  currentSlot = target; 
  Serial.println("Position Reached.");
}