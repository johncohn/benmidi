#include "MIDIUSB.h"
#include <Adafruit_NeoPixel.h>
#include <Wire.h>
#include <Adafruit_PWMServoDriver.h>

// ---------- Config ----------
#define NEOPIXEL_PIN 8
#define NUM_PIXELS   1

#define PCA9685_ADDR 0x40    // change if you jumpered A0..A5
#define SERVO_FREQ   50      // 50 Hz for hobby servos
#define USMIN        2400    // min pulse (you're using inverted mapping)
#define USMAX        600     // max pulse

#define NUM_SERVOS   9       // Number of servos controlled
#define MASTER_BUTTON 15     // Lower right button (knob 15)
#define DEADBAND     4       // ±4 MIDI values around midpoint = ~1 light worth
#define DOUBLE_CLICK_MS 300  // Max time between clicks for double-click
#define RETRACT_TIME_MS 50000 // 50 seconds for full retraction

// ---------- Globals ----------
Adafruit_NeoPixel pixels = Adafruit_NeoPixel(NUM_PIXELS, NEOPIXEL_PIN, NEO_GRB + NEO_KHZ800);
Adafruit_PWMServoDriver pwm = Adafruit_PWMServoDriver(PCA9685_ADDR);

uint32_t knobColors[16];

// Dynamic midpoint tracking for each servo
uint8_t servoMidpoint[NUM_SERVOS];
uint8_t currentKnobValue[NUM_SERVOS];

// Button state tracking for click detection
unsigned long lastButtonPress[16];
bool waitingForDoubleClick[16];

// Retraction state
bool isRetracting[NUM_SERVOS];
unsigned long retractionStartTime[NUM_SERVOS];

// ---------- Helpers ----------
static inline void writeServoUS(uint8_t ch, uint16_t us) {
  // keep it sane while debugging
  us = constrain(us, 500, 2500);
  pwm.writeMicroseconds(ch, us);
}

// Calculate servo speed based on knob position relative to midpoint
int16_t calculateServoSpeed(uint8_t servoIdx, uint8_t knobValue) {
  int16_t midpoint = servoMidpoint[servoIdx];
  int16_t delta = knobValue - midpoint;

  // Apply deadband
  if (abs(delta) <= DEADBAND) {
    return 0; // Within deadband, stop servo
  }

  // Remove deadband offset from delta
  if (delta > 0) {
    delta -= DEADBAND;
  } else {
    delta += DEADBAND;
  }

  return delta;
}

// Convert speed delta to servo pulse
uint16_t speedToPulse(int16_t speed) {
  // Map from -63 to +63 range (127/2 - DEADBAND) to servo pulse range
  // 0 speed = 1500us (stopped)
  // Negative = one direction, positive = other direction
  if (speed == 0) {
    return 1500; // Stopped
  }

  // Map speed to pulse width
  // Full range is ±63, map to ±(USMIN-1500) or ±(USMAX-1500)
  int16_t pulseRange = (USMIN - USMAX) / 2;
  int16_t pulse = 1500 + map(speed, -(127/2 - DEADBAND), (127/2 - DEADBAND), -pulseRange, pulseRange);

  return constrain(pulse, USMAX, USMIN);
}

// Reset midpoint for a servo
void resetMidpoint(uint8_t servoIdx) {
  if (servoIdx >= NUM_SERVOS) return;

  servoMidpoint[servoIdx] = currentKnobValue[servoIdx];
  isRetracting[servoIdx] = false;

  // Stop servo
  writeServoUS(servoIdx, 1500);

  Serial.print("Servo ");
  Serial.print(servoIdx);
  Serial.print(" midpoint reset to ");
  Serial.println(currentKnobValue[servoIdx]);
}

// Start retraction for a servo
void startRetraction(uint8_t servoIdx) {
  if (servoIdx >= NUM_SERVOS) return;

  isRetracting[servoIdx] = true;
  retractionStartTime[servoIdx] = millis();

  // Full speed retraction (counterclockwise from midpoint)
  // Based on your mapping, lower pulse = one direction
  writeServoUS(servoIdx, USMAX); // Full speed retract

  Serial.print("Servo ");
  Serial.print(servoIdx);
  Serial.println(" retracting at full speed");
}

// Handle button presses (Note On messages)
void processButtonPress(uint8_t note) {
  unsigned long now = millis();
  bool isDoubleClick = false;

  // Check if this is a double-click
  if (waitingForDoubleClick[note] && (now - lastButtonPress[note]) < DOUBLE_CLICK_MS) {
    isDoubleClick = true;
    waitingForDoubleClick[note] = false;
  } else {
    waitingForDoubleClick[note] = true;
    lastButtonPress[note] = now;
  }

  // Handle master button (lower right)
  if (note == MASTER_BUTTON) {
    if (isDoubleClick) {
      Serial.println("Master double-click: Retracting all servos");
      for (uint8_t i = 0; i < NUM_SERVOS; i++) {
        startRetraction(i);
      }
    } else {
      // Wait to see if it's a double-click
      // Single-click will be processed in checkPendingClicks()
    }
    return;
  }

  // Handle individual servo buttons (notes 0-8)
  if (note < NUM_SERVOS) {
    if (isDoubleClick) {
      Serial.print("Double-click on servo ");
      Serial.println(note);
      startRetraction(note);
    } else {
      // Wait to see if it's a double-click
      // Single-click will be processed in checkPendingClicks()
    }
  }
}

// Check for pending single-clicks that didn't become double-clicks
void checkPendingClicks() {
  unsigned long now = millis();

  for (uint8_t i = 0; i < 16; i++) {
    if (waitingForDoubleClick[i] && (now - lastButtonPress[i]) >= DOUBLE_CLICK_MS) {
      waitingForDoubleClick[i] = false;

      // Process as single-click
      if (i == MASTER_BUTTON) {
        Serial.println("Master single-click: Resetting all midpoints");
        for (uint8_t j = 0; j < NUM_SERVOS; j++) {
          resetMidpoint(j);
        }
      } else if (i < NUM_SERVOS) {
        Serial.print("Single-click on servo ");
        Serial.println(i);
        resetMidpoint(i);
      }
    }
  }
}

void processInput(uint8_t control, uint8_t midiValue) {
  uint8_t servoChannel = (control) % 16;

  // Only process first 9 servos
  if (servoChannel >= NUM_SERVOS) return;

  // Store current knob value
  currentKnobValue[servoChannel] = midiValue;

  // If retracting, cancel retraction and set new midpoint
  if (isRetracting[servoChannel]) {
    Serial.print("Retraction canceled for servo ");
    Serial.println(servoChannel);
    resetMidpoint(servoChannel);
    return;
  }

  // Calculate speed based on position relative to midpoint
  int16_t speed = calculateServoSpeed(servoChannel, midiValue);
  uint16_t pulse = speedToPulse(speed);
  writeServoUS(servoChannel, pulse);

  // NeoPixel feedback - show position relative to midpoint
  uint32_t color = knobColors[servoChannel];
  // Calculate brightness based on distance from midpoint
  int16_t distanceFromMid = abs(midiValue - servoMidpoint[servoChannel]);
  uint8_t brightness = map(constrain(distanceFromMid, 0, 63), 0, 63, 20, 255);
  pixels.setBrightness(brightness);
  pixels.setPixelColor(0, color);
  pixels.show();

  // debug
  Serial.print("CC "); Serial.print(control);
  Serial.print("  val "); Serial.print(midiValue);
  Serial.print("  midpoint "); Serial.print(servoMidpoint[servoChannel]);
  Serial.print("  speed "); Serial.print(speed);
  Serial.print("  pulse(us) "); Serial.println(pulse);
}

void processSerialCommand() {
  if (Serial.available() > 0) {
    String input = Serial.readStringUntil('\n');
    input.trim();
    if (!input.length()) return;

    int commaIndex = input.indexOf(',');
    if (commaIndex == -1) {
      Serial.println("Error: Expected control,value");
      return;
    }
    int control = input.substring(0, commaIndex).toInt();
    int value   = input.substring(commaIndex + 1).toInt();
    Serial.print("Manual: control="); Serial.print(control);
    Serial.print(" value="); Serial.println(value);
    processInput((uint8_t)control, (uint8_t)value);
  }
}

void setup() {
  Serial.begin(115200);
  // while (!Serial) { }  // optional

  // ---------- I2C first ----------
  Wire.begin();

  Serial.println("Scanning I2C...");
  bool foundAny = false;
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      Serial.print("  Found I2C device at 0x");
      Serial.println(addr, HEX);
      foundAny = true;
      delay(3);
    }
  }
  if (!foundAny) Serial.println("  (No I2C devices found)");

  // ---------- PCA9685 ----------
  Serial.println("Init PCA9685...");
  pwm.begin();
  pwm.setOscillatorFrequency(27000000); // Adafruit board nominal
  pwm.setPWMFreq(SERVO_FREQ);
  delay(10);

  // Prove-it-moves on CH0
  writeServoUS(0, 1500);
  delay(300);
  writeServoUS(0, 1200);
  delay(200);
  writeServoUS(0, 1800);
  delay(200);
  writeServoUS(0, 1500);
  Serial.println("Boot pulse sent to CH0");

  // ---------- NeoPixel ----------
  pixels.begin();
  pixels.clear();
  pixels.setBrightness(20);
  pixels.show();

  // colors per channel
  knobColors[0]  = pixels.Color(255, 0, 0);      // 0: Red
  knobColors[1]  = pixels.Color(0, 255, 0);      // 1: Green
  knobColors[2]  = pixels.Color(0, 0, 255);      // 2: Blue
  knobColors[3]  = pixels.Color(255, 255, 0);    // 3: Yellow
  knobColors[4]  = pixels.Color(255, 0, 255);    // 4: Magenta
  knobColors[5]  = pixels.Color(0, 255, 255);    // 5: Cyan
  knobColors[6]  = pixels.Color(255, 128, 0);    // 6: Orange
  knobColors[7]  = pixels.Color(128, 0, 255);    // 7: Purple
  knobColors[8]  = pixels.Color(255, 255, 255);  // 8: White
  knobColors[9]  = pixels.Color(128, 128, 128);  // 9: Gray
  knobColors[10] = pixels.Color(128, 64, 0);     // 10: Brown
  knobColors[11] = pixels.Color(0, 128, 64);     // 11: Teal
  knobColors[12] = pixels.Color(0, 64, 128);     // 12: Deep Blue
  knobColors[13] = pixels.Color(64, 0, 128);     // 13: Dark Purple
  knobColors[14] = pixels.Color(128, 0, 64);     // 14: Maroon-ish
  knobColors[15] = pixels.Color(0, 128, 255);    // 15: Sky Blue

  // Initialize servo control variables
  for (uint8_t i = 0; i < NUM_SERVOS; i++) {
    servoMidpoint[i] = 64;        // Start with MIDI center as midpoint
    currentKnobValue[i] = 64;
    isRetracting[i] = false;
    retractionStartTime[i] = 0;
  }

  // Initialize button state
  for (uint8_t i = 0; i < 16; i++) {
    lastButtonPress[i] = 0;
    waitingForDoubleClick[i] = false;
  }

  Serial.println("Setup complete. Enter 'control,value' or turn a knob.");
}

void loop() {
  processSerialCommand();

  // MIDI over USB (MIDIUSB)
  midiEventPacket_t rx = MidiUSB.read();
  if (rx.header != 0) {
    // Control Change (0xB0..0xBF) - knob rotation
    if ((rx.byte1 & 0xF0) == 0xB0) {
      uint8_t control   = rx.byte2;
      uint8_t midiValue = rx.byte3;
      processInput(control, midiValue);
    }
    // Note On (0x90..0x9F) - button press
    else if ((rx.byte1 & 0xF0) == 0x90) {
      uint8_t note = rx.byte2;
      uint8_t velocity = rx.byte3;
      if (velocity > 0) { // Note On with velocity > 0
        processButtonPress(note);
      }
    }
  }

  // Check for pending single-clicks
  checkPendingClicks();

  // Monitor retraction timers
  unsigned long now = millis();
  for (uint8_t i = 0; i < NUM_SERVOS; i++) {
    if (isRetracting[i]) {
      if ((now - retractionStartTime[i]) >= RETRACT_TIME_MS) {
        // Retraction complete, reset midpoint
        Serial.print("Servo ");
        Serial.print(i);
        Serial.println(" retraction complete");
        resetMidpoint(i);
      }
    }
  }

  delay(1);
}