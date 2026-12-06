#include <Wire.h>              // I2C library, needed for the compass
#include <LiquidCrystal.h>

// Initialized with specific pins: (RS, E, D4, D5, D6, D7)
LiquidCrystal lcd(37, 36, 35, 34, 33, 32);

// Motor pins
#define Motor_forward    0
#define Motor_return     1
#define Motor_L_dir_pin  8
#define Motor_R_dir_pin  7
#define Motor_L_pwm_pin  10
#define Motor_R_pwm_pin  9

// Encoder settings
const byte ENC_L_PIN = 2;
const byte ENC_R_PIN = 3;
const float PULSES_PER_CM_R = 13.24; 
const float PULSES_PER_CM_L = 13.24;

// Motor power settings
int DRIVE_PWM = 83;          // driving speed (0-255)
const float leftPwmFactor  = 0.95; // Multiply Left Motor power (e.g., 0.92 = 92% power)
const float rightPwmFactor = 1.00; // Multiply Right Motor power (e.g., 1.00 = 100% power)

// Compass settings
const byte CMPS14_ADDRESS = 0x60;   // I2C address of the compass
const byte REG_HEADING_8  = 0x01;   // register with the 8-bit heading (0-255)
int headingOffset = -1;             // Raw bearing when the car is pointed north at startup

// Turning settings
const int offset = 4;               // allowed heading error: +/- 4 degrees
const int TURN_PWM = 120;           // spin speed while turning, changed to 235 from 255 so trying harder actually does something.
const int LOOP_DELAY_MS = 30;       // pause between compass checks while turning
const unsigned long TURN_TIMEOUT_MS = 10000; // maximum duration of one turn

// Stuck-turn recovery settings
const unsigned long STALL_WINDOW_MS = 1500;  // ERROR handling: time with too little heading change before acting
const unsigned long REVERSE_PULSE_MS = 2000;  // ERROR handling: short reverse nudge to free a stuck car
const int MIN_PROGRESS_DEG = 15;              // ERROR handling: minimum degrees moved to count as progress
const int MAX_RECOVERY_ATTEMPTS = 2;         // ERROR handling: max recovery steps before giving up

// ================= JOYSTICK, MODE & LCD VARIABLES =================
const int xPin   = A8;              // Joystick VRX
const int yPin   = A9;              // Joystick VRY
const int btnPin = 19;              // Joystick built-in SW button
const int DEADZONE = 35;            // Center deadzone so motors stop at rest

bool isEspMode = false;             // false = Joystick mode, true = ESP mode
String lastEspCommand;              // placeholder for printing esp commands to the LCD
bool lastBtnState = HIGH;           // Previous button state for toggle detection
unsigned long lastLcdUpdate = 0;    // Timer for non-blocking 200ms LCD updates
// ========================================================================

// Pulse counters, changed inside interrupts so they must be volatile
volatile unsigned long encLeftCount  = 0;
volatile unsigned long encRightCount = 0;
void encLeftISR()  { encLeftCount++; }
void encRightISR() { encRightCount++; }

void setup(){
  
  Serial.begin(9600);
  lcd.begin(20, 4);     // Set for 20 columns and 4 rows
  
  stopMotors();
  Wire.begin();         // start I2C for the compass
  delay(1000);
  headingOffset = readCompass();
  if (headingOffset == -1) {
    Serial.println("Could not capture north at startup.");
  } else {
    Serial.print("Startup compass offset: ");
    Serial.println(headingOffset);
  }
  
  // Motor pins are outputs, encoder pins trigger an interrupt on every pulse
  pinMode(Motor_L_dir_pin, OUTPUT);
  pinMode(Motor_R_dir_pin, OUTPUT);
  pinMode(Motor_L_pwm_pin, OUTPUT);
  pinMode(Motor_R_pwm_pin, OUTPUT);
  pinMode(ENC_L_PIN, INPUT_PULLUP);
  pinMode(ENC_R_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(ENC_L_PIN), encLeftISR, RISING);
  attachInterrupt(digitalPinToInterrupt(ENC_R_PIN), encRightISR, RISING);

  // [NEW] Configure joystick analog pins and built-in button
  pinMode(xPin, INPUT);
  pinMode(yPin, INPUT);
  pinMode(btnPin, INPUT_PULLUP);

  // Optional boot message on the screen
  lcd.setCursor(0, 0);
  lcd.print("Ready for Serial");

  Serial.println("Write something to the serial monitor.");
  delay(1000);          // Allow serial communication to stabilize at boot
  lcd.clear();          // [NEW] Clear boot text so 4-row telemetry starts cleanly
}

void loop(){
  // [NEW] Switch between Joystick and ESP mode when button is pressed
  checkModeButton();

  // [NEW] Run Joystick mode when isEspMode is false
  if (!isEspMode) {
    while (Serial.available() > 0) {
      Serial.read();
    }
    runJoystick();
    updateLCD();
    return;
  }

  if (Serial.available() > 0){
    String message = Serial.readStringUntil('\n');
    Serial.print("Message received, content: ");
    lastEspCommand = message;
    Serial.println(message);

    // Commands: LCD, Move, Turn (relative), and TurnTo (absolute).
    int pos_lcd = message.indexOf("LCD");
    if (pos_lcd > -1) {
      Serial.println("Command = LCD");
      int pos_colon = message.indexOf(":");

      if (pos_colon > -1) {
        String textToPrint = message.substring(pos_colon + 1);
        Serial.print("Printed to LCD: ");
        Serial.println(textToPrint);
      }
    }
    // drive command, e.g. Move:10 drives forward, Move:-10 drives backward
    else if (message.indexOf("Move") > -1) {
      Serial.println("Command = Move");
      int pos_colon = message.indexOf(":"); 

      if (pos_colon > -1) {
        int value = message.substring(pos_colon + 1).toInt();

        Serial.print("Driving cm: ");
        Serial.println(value);
        drive(value);                   // positive = forward, negative = backward
      }
    }
    // Heading relative to north captured at startup.
    else if (message.startsWith("TurnTo:")) {
      int value = message.substring(7).toInt();

      Serial.print("Turning to heading: ");
      Serial.println(value);
      turnToHeading(value);
    }
    // Relative rotation: positive is clockwise, negative is counterclockwise.
    else if (message.startsWith("Turn:")) {
      int value = message.substring(5).toInt();

      Serial.print("Turning by degrees: ");
      Serial.println(value);
      turnByDegrees(value);
    }

    else if (message.startsWith("SetSpeed:")) {
      int value = message.substring(9).toInt();
      
      if (value >= 0 && value <= 150) {
        DRIVE_PWM = (int)value;

        Serial.print("DRIVE_PWM set to: ");
        Serial.println(value);
      }
    }
    
    else {
      Serial.println("No recognized command found, try LCD:Hello, Move:10, Turn:90, TurnTo:0 or SetSpeed:150\n");
    }
  }
  updateLCD(); // [NEW] Keep LCD telemetry refreshed in ESP mode
}

// ERROR handling: short helper to apply turn motor power cleanly
void setTurnMotors(bool turnRightDir, int pwm) { // ERROR handling. True to right, false to left
  int clampedPwm = constrain(pwm, 0, 150); // ERROR handling. Constrain keeps pwm within a safe range
  if (turnRightDir) { // ERROR handling. Condition that sets direction pins so that the two sides spin in opp directions to pivot
    digitalWrite(Motor_L_dir_pin, Motor_forward); // ERROR handling
    digitalWrite(Motor_R_dir_pin, Motor_return); // ERROR handling
  } else { // ERROR handling
    digitalWrite(Motor_L_dir_pin, Motor_return); // ERROR handling
    digitalWrite(Motor_R_dir_pin, Motor_forward); // ERROR handling
  } // ERROR handling
  analogWrite(Motor_L_pwm_pin, clampedPwm); // ERROR handling
  analogWrite(Motor_R_pwm_pin, clampedPwm); // ERROR handling
} // ERROR handling

// ERROR handling: escalates from trying harder -> reversing briefly -> stopping
bool handleStuckTurn(bool intendedRight, int &activePwm, int &recoveryAttempts, int currentHeading, int &checkpointHeading, unsigned long &checkpointTime) { // ERROR handling
  if (abs(angleDiff(currentHeading, checkpointHeading)) >= MIN_PROGRESS_DEG) { // ERROR handling
    checkpointHeading = currentHeading; // ERROR handling
    checkpointTime = millis(); // ERROR handling
    return true; // ERROR handling
  } // ERROR handling

  if (millis() - checkpointTime < STALL_WINDOW_MS) { // ERROR handling (stall window 1500ms)
    return true; // ERROR handling 
  } // ERROR handling

  recoveryAttempts++; // ERROR handling --> adding 1 and printing to serial
  Serial.print("Turn stuck, attempt "); // ERROR handling
  Serial.println(recoveryAttempts); // ERROR handling

  if (recoveryAttempts == 1) { // ERROR handling. 
    // Step 1: Try harder with slightly higher PWM in the same direction
    activePwm = min(150, TURN_PWM + 30); // ERROR handling
    setTurnMotors(intendedRight, activePwm); // ERROR handling
    checkpointHeading = currentHeading; // ERROR handling
    checkpointTime = millis(); // ERROR handling
    return true; // ERROR handling
  } // ERROR handling

  if (recoveryAttempts == 2) { // ERROR handling
    // Step 2: Try the other way briefly to unstick, then resume original direction
    setTurnMotors(!intendedRight, TURN_PWM); // ERROR handling
    delay(REVERSE_PULSE_MS); // ERROR handling
    setTurnMotors(intendedRight, activePwm); // ERROR handling
    checkpointHeading = currentHeading; // ERROR handling
    checkpointTime = millis(); // ERROR handling
    return true; // ERROR handling
  } // ERROR handling

  // Step 3: Stop trying after max recovery attempts
  stopMotors(); // ERROR handling. First it stops the motors
  Serial.println("Stuck turn aborted after recovery attempts."); // ERROR handling
  lcd.clear(); // ERROR handling
  lcd.setCursor(0, 0); // ERROR handling
  lcd.print("Turn Error: Stuck"); // ERROR handling
  return false; // ERROR handling
} // ERROR handling. If still can't turn by trying harder and doing a small wiggle, it'll print out

// Drives the given number of cm using the calibrated distance of each wheel.
// Positive value = forward, negative value = backward.
void drive(int cm) {
  if (cm == 0 || DRIVE_PWM == 0) {
    return;
  }

  const float targetCm = abs((long)cm);
  const byte dir = (cm > 0) ? Motor_forward : Motor_return;

  // Reset both pulse counters while interrupts are paused.
  noInterrupts();
  encLeftCount = 0;
  encRightCount = 0;
  interrupts();
  const int basePWM = min(DRIVE_PWM, 150);
  const int finalLeftPwm = (int)(basePWM * leftPwmFactor);
  const int finalRightPwm = (int)(basePWM * rightPwmFactor);

  digitalWrite(Motor_L_dir_pin, dir);
  digitalWrite(Motor_R_dir_pin, dir);
  analogWrite(Motor_L_pwm_pin, finalLeftPwm);
  analogWrite(Motor_R_pwm_pin, finalRightPwm);

  bool reachedTarget = false;
  unsigned long leftPulses = 0;
  unsigned long rightPulses = 0;
  const unsigned long start = millis();
  while (millis() - start < 10000UL) {
    noInterrupts();
    leftPulses = encLeftCount;
    rightPulses = encRightCount;
    interrupts();

    const float leftCm = leftPulses / PULSES_PER_CM_L;
    const float rightCm = rightPulses / PULSES_PER_CM_R;
    const float drivenCm = (leftCm + rightCm) / 2.0f;

    if (drivenCm >= targetCm) {
      reachedTarget = true;
      break;
    }
    updateLCD();
  }

  stopMotors();
  if (!reachedTarget) {
    Serial.println("Move timed out.");
  }
  Serial.print(F("Move cutoff L/R cm: "));
  Serial.print(leftPulses / PULSES_PER_CM_L, 2);
  Serial.print('/');
  Serial.print(rightPulses / PULSES_PER_CM_R, 2);
  Serial.print(F(" | L/R pulses: "));
  Serial.print(leftPulses);
  Serial.print('/');
  Serial.println(rightPulses);
}

// Turns through a signed angle, including full revolutions.
// Accumulating small heading changes preserves rotation across 0/360 degrees.
void turnByDegrees(int degrees) {
  stopMotors();

  const long requestedRotation = abs((long)degrees);
  if (requestedRotation <= offset) {
    return;
  }

  int previous = readCompass();
  if (previous == -1) {
    Serial.println("Compass read failed."); // ERROR handling
    return;
  }

  int finalCorrection = readCorrectedHeading () + degrees;
  
  const int direction = (degrees > 0) ? 1 : -1;
  const bool turnRightDir = (direction > 0); // ERROR handling
  int activePwm = TURN_PWM; // ERROR handling
  int recoveryAttempts = 0; // ERROR handling
  int checkpointHeading = previous; // ERROR handling
  unsigned long checkpointTime = millis(); // ERROR handling
  long rotated = 0;
  unsigned long start = millis();

  while (rotated < requestedRotation - offset) {
    if (millis() - start >= TURN_TIMEOUT_MS) {
      stopMotors();
      Serial.println("Relative turn timed out."); // ERROR handling
      lcd.clear(); // ERROR handling
      lcd.setCursor(0, 0); // ERROR handling
      lcd.print("Turn Error: Timeout"); // ERROR handling
      return;
    }

    setTurnMotors(turnRightDir, activePwm); // ERROR handling
    delay(LOOP_DELAY_MS);

    const int current = readCompass();
    if (current == -1) {
      stopMotors();
      Serial.println("Compass read failed."); // ERROR handling
      lcd.clear(); // ERROR handling
      lcd.setCursor(0, 0); // ERROR handling
      lcd.print("Turn Error: Compass"); // ERROR handling
      return;
    }

    if (!handleStuckTurn(turnRightDir, activePwm, recoveryAttempts, current, checkpointHeading, checkpointTime)) { // ERROR handling
      return; // ERROR handling
    } // ERROR handling

    rotated += direction * angleDiff(current, previous);
    previous = current;
    updateLCD();
  }
  stopMotors();
  delay(500);
}
  
// Turns to a heading measured clockwise from the direction captured at startup.
void turnToHeading(int target) {
  if (headingOffset == -1) {
    stopMotors();
    Serial.println("Startup heading unavailable. Reset while facing north."); // ERROR handling
    return;
  }

  target %= 360;
  if (target < 0) {
    target += 360;
  }

  int startHeading = readCorrectedHeading(); // ERROR handling
  if (startHeading == -1) { // ERROR handling
    stopMotors(); // ERROR handling
    Serial.println("Compass read failed."); // ERROR handling
    return; // ERROR handling
  } // ERROR handling

  int activePwm = TURN_PWM; // ERROR handling
  int recoveryAttempts = 0; // ERROR handling
  int checkpointHeading = startHeading; // ERROR handling
  unsigned long checkpointTime = millis(); // ERROR handling

  unsigned long start = millis();
  while (true) {
    if (millis() - start >= TURN_TIMEOUT_MS) {
      stopMotors();
      Serial.println("Heading turn timed out."); // ERROR handling
      lcd.clear(); // ERROR handling
      lcd.setCursor(0, 0); // ERROR handling
      lcd.print("Turn Error: Timeout"); // ERROR handling
      return;
    }

    const int current = readCorrectedHeading();
    if (current == -1) {
      stopMotors();
      Serial.println("Compass read failed."); // ERROR handling
      lcd.clear(); // ERROR handling
      lcd.setCursor(0, 0); // ERROR handling
      lcd.print("Turn Error: Compass"); // ERROR handling
      return;
    }

    const int diff = angleDiff(target, current); // Positive means turn right.

    if (abs(diff) <= offset) {
      break;                                        // close enough: done
    }

    bool turnRightDir = (diff > 0); // ERROR handling
    setTurnMotors(turnRightDir, activePwm); // ERROR handling

    if (!handleStuckTurn(turnRightDir, activePwm, recoveryAttempts, current, checkpointHeading, checkpointTime)) { // ERROR handling
      return; // ERROR handling
    } // ERROR handling

    delay(LOOP_DELAY_MS);
    updateLCD();
  }
  stopMotors();
}

// NEW: shortest way from the current heading to the target, from -180 to +180
// positive = target is to the right (clockwise), negative = target is to the left

int angleDiff(int target, int current) {
  int diff = (target - current) % 360;
  if (diff > 180)  diff -= 360;
  if (diff < -180) diff += 360;
  return diff;
}

// Reads the compass, returns the heading in degrees (0-359), or -1 on error
int readCompass() {
  Wire.beginTransmission((int)CMPS14_ADDRESS);
  Wire.write(REG_HEADING_8);
  if (Wire.endTransmission(false) != 0) {
    return -1;                                      // I2C communication error
  }

  Wire.requestFrom((int)CMPS14_ADDRESS, 1);
  if (Wire.available() >= 1) {
    byte heading8 = Wire.read();                    // 8-bit value, 0-255
    return (int)(heading8 * 360.0 / 256.0);         // 256 steps = 360 degrees
  }
  return -1;                                        // read failure
}

int readCorrectedHeading() {
  int raw = readCompass();
  if (raw < 0 || headingOffset < 0) return -1;
  return (raw - headingOffset +360) % 360;
}

// Spin right on the spot: left wheel forward, right wheel backward
void turnRight() {
  digitalWrite(Motor_L_dir_pin, Motor_forward);
  digitalWrite(Motor_R_dir_pin, Motor_return);
  analogWrite(Motor_L_pwm_pin, TURN_PWM);
  analogWrite(Motor_R_pwm_pin, TURN_PWM);
}

// Spin left on the spot: left wheel backward, right wheel forward
void turnLeft() {
  digitalWrite(Motor_L_dir_pin, Motor_return);
  digitalWrite(Motor_R_dir_pin, Motor_forward);
  analogWrite(Motor_L_pwm_pin, TURN_PWM);
  analogWrite(Motor_R_pwm_pin, TURN_PWM);
}

// Stop both motors
void stopMotors() {
  analogWrite(Motor_L_pwm_pin, 0);
  analogWrite(Motor_R_pwm_pin, 0);
}


// ========================================================================
// [NEW] ADDED FUNCTIONS FOR MODE SWITCH, JOYSTICK & LCD TELEMETRY
// ========================================================================

// [NEW] Toggles between Joystick mode and ESP mode using joystick button
void checkModeButton() {
  bool currentBtn = digitalRead(btnPin);
  if (lastBtnState == HIGH && currentBtn == LOW) {
    isEspMode = !isEspMode;
    stopMotors();
    delay(200); // Debounce
  }
  lastBtnState = currentBtn;
}

// [NEW] Drives the car proportionally based on joystick position (A8, A9)
void runJoystick() {
  int rawX = analogRead(xPin);
  int rawY = 1023 - analogRead(yPin);

  if (abs(rawX - 512) < DEADZONE) rawX = 512;
  if (abs(rawY - 512) < DEADZONE) rawY = 512;

  const int JOYSTICK_MAX_PWM = 150; // Limiting the max PWM to make the car easier to control and to stop the motors from screeching in pain 

  int throttle = map(rawY, 0, 1023, -JOYSTICK_MAX_PWM, JOYSTICK_MAX_PWM);
  int steering = map(rawX, 0, 1023, -JOYSTICK_MAX_PWM, JOYSTICK_MAX_PWM);

  int leftSpeed  = constrain(throttle + steering, -JOYSTICK_MAX_PWM, JOYSTICK_MAX_PWM);
  int rightSpeed = constrain(throttle - steering, -JOYSTICK_MAX_PWM, JOYSTICK_MAX_PWM);

  if (leftSpeed > 0) {
    digitalWrite(Motor_L_dir_pin, Motor_forward);
    analogWrite(Motor_L_pwm_pin, leftSpeed);
  } else if (leftSpeed < 0) {
    digitalWrite(Motor_L_dir_pin, Motor_return);
    analogWrite(Motor_L_pwm_pin, -leftSpeed);
  } else {
    analogWrite(Motor_L_pwm_pin, 0);
  }

  if (rightSpeed > 0) {
    digitalWrite(Motor_R_dir_pin, Motor_forward);
    analogWrite(Motor_R_pwm_pin, rightSpeed);
  } else if (rightSpeed < 0) {
    digitalWrite(Motor_R_dir_pin, Motor_return);
    analogWrite(Motor_R_pwm_pin, -rightSpeed);
  } else {
    analogWrite(Motor_R_pwm_pin, 0);
  }
}

// [NEW] Converts compass degree (0-359) into cardinal direction
String getCardinalDirection(int deg) {
  if (deg >= 338 || deg < 23) return "N ";
  if (deg < 68)               return "NE";
  if (deg < 113)              return "E ";
  if (deg < 158)              return "SE";
  if (deg < 203)              return "S ";
  if (deg < 248)              return "SW";
  if (deg < 293)              return "W ";
  return "NW";
}

// [NEW] Prints Mode, Compass (deg + dir), Pulses & Distances onto LCD (both modes)
void updateLCD() {
  if (millis() - lastLcdUpdate < 200) return;
  lastLcdUpdate = millis();

  int deg = readCorrectedHeading();
  noInterrupts();
  unsigned long pL = encLeftCount;
  unsigned long pR = encRightCount;
  interrupts();

  float dL = pL / PULSES_PER_CM_L;
  float dR = pR / PULSES_PER_CM_R;

  // Row 0: Current mode + Compass degree & direction
  lcd.setCursor(0, 0);
  lcd.print(isEspMode ? "Mode:ESP " : "Mode:JOY ");
  if (deg >= 0) {
    lcd.print(deg);
    lcd.print((char)223);
    lcd.print(" ");
    lcd.print(getCardinalDirection(deg));
    lcd.print("   ");
  } else {
    lcd.print("ERR       ");
  }

  // Row 1: Pulse counts for both wheels
  lcd.setCursor(0, 1);
  lcd.print("P L:"); lcd.print(pL);
  lcd.print(" R:"); lcd.print(pR);
  lcd.print("      ");

  // Row 2: Distances travelled in cm for both wheels
  lcd.setCursor(0, 2);
  lcd.print("D L:"); lcd.print(dL, 1);
  lcd.print(" R:"); lcd.print(dR, 1);
  lcd.print("cm   ");

  // Row 3: Joystick readings or ESP-commands
  lcd.setCursor(0, 3);
  lcd.print("                    ");
  lcd.setCursor(0, 3);
  
  if (!isEspMode) {
    lcd.print("X: "); lcd.print(analogRead(xPin));
    lcd.print(" Y: "); lcd.print(analogRead(yPin));
  } else {
    lcd.print(lastEspCommand);
  } 
}
