/*
  Water Monitor Firmware - Final Robust Version
  Platform: Waveshare ESP32-S3-SIM7670G-4G
  Modules: Sensor (Median Filter), Network (CREG Fix), Watchdog (Safety)
*/

#include <Arduino.h>
#include "config.h"


// --- Libraries ---
// Define modem type BEFORE including TinyGSM
#define TINY_GSM_MODEM_SIM7600
#define TINY_GSM_RX_BUFFER 1024 
#include <TinyGsmClient.h>
#include <ThingSpeak.h>

// --- Global Objects (Externally used in network.h) ---
HardwareSerial ModemSerial(1);
TinyGsm modem(ModemSerial);
TinyGsmClient client(modem);

// --- Include Modules ---
#include "ultrasonic_setup.h"
#include "network.h"

// --- State Machine ---
enum SystemState {
  STATE_BOOT,
  STATE_IDLE,
  STATE_MEASURE,
  STATE_TRANSMIT,
  STATE_ERROR_RECOVERY
};

SystemState currentState = STATE_BOOT;

// --- Variables ---
float currentReading = 0.0;  // Holds the valid median value
unsigned long lastMeasureTime = 0;
uint8_t errorCount = 0;

// ================================================================
// SETUP
// ================================================================
void setup() {
  // 1. Debug Console
  Serial.begin(115200);
  delay(2000);
  Serial.println("\n=== WATER MONITOR SYSTEM STARTING ===");

  // 2. Hardware Init
  setupUltrasonicPins();  // From sensor.h

  // 3. Watchdog Init (60 Seconds)
  // If loop() hangs for 60s, hardware triggers a reboot
  esp_task_wdt_init(WTD_TIMEOUT, true); 
  esp_task_wdt_add(NULL); 

  // 4. Start Logic
  currentState = STATE_BOOT;
}

// ================================================================
// MAIN LOOP
// ================================================================
void loop() {
  // CRITICAL: Reset the hardware timer every loop
  esp_task_wdt_reset(); 

  switch (currentState) {

    // ------------------------------------------------------------
    // STATE: BOOT (Power Up / Reboot)
    // ------------------------------------------------------------
    case STATE_BOOT:
      Serial.println("[FSM] State: BOOT");
      
      // Initialize Modem UART and check communication
      initModem(); // From network.h
      
      // Soft Restart Modem to ensure clean state
      Serial.println("[FSM] Restarting Modem...");
      modem.restart(); 
      delay(5000);

      // Send "Boot Flag" (-1) to cloud
      if (connectNetwork()) {
        Serial.println("[FSM] Sending Boot Flag...");
        int status = postToThingSpeak(-1.0f, "System Boot");
        if (status == 200) Serial.println("[FSM] Boot Flag Sent.");
      }

      // Measure immediately upon boot (don't wait 15 mins)
      lastMeasureTime = millis() - MEASURE_INTERVAL_MS; 
      currentState = STATE_IDLE; 
      break;

    // ------------------------------------------------------------
    // STATE: IDLE (Waiting)
    // ------------------------------------------------------------
    case STATE_IDLE:
      if (millis() - lastMeasureTime >= MEASURE_INTERVAL_MS) {
        currentState = STATE_MEASURE;
      } else {
        // Light Sleep (Delay) to save a tiny bit of power
        // Watchdog is still ticking, but loop resets it quickly enough
        delay(100); 
      }
      break;

    // ------------------------------------------------------------
    // STATE: MEASURE (Sensor Logic)
    // ------------------------------------------------------------
    case STATE_MEASURE:
      Serial.println("[FSM] State: MEASURE");
      {
        // Takes ~6 seconds to run (30 samples * 200ms)
        // Watchdog is handled inside this function in sensor.h
        float reading = readUltrasonicRobust();
        lastMeasureTime = millis();

        if (isnan(reading)) {
          Serial.println("[FSM] Error: Sensor Read Failed (NAN).");
          // Do NOT upload. Just wait for next cycle.
          // This avoids "0" or empty gaps in ThingSpeak graphs.
          currentState = STATE_IDLE; 
        } else {
          Serial.printf("[FSM] Valid Reading: %.2f cm\n", reading);
          currentReading = reading;
          currentState = STATE_TRANSMIT;
        }
      }
      break;

    // ------------------------------------------------------------
    // STATE: TRANSMIT (Network Logic)
    // ------------------------------------------------------------
    case STATE_TRANSMIT:
      Serial.println("[FSM] State: TRANSMIT");
      
      if (connectNetwork()) {
        // Upload Data
        int status = postToThingSpeak(currentReading, "OK");
        
        if (status == 200) {
          Serial.println("[FSM] Upload Success!");
          errorCount = 0; // Reset failure counter
        } else {
          Serial.printf("[FSM] Upload Failed (HTTP %d)\n", status);
          errorCount++;
        }
      } else {
        Serial.println("[FSM] Network Connection Failed.");
        errorCount++;
      }

      // Check consecutive failures
      if (errorCount >= 3) {
        currentState = STATE_ERROR_RECOVERY;
      } else {
        currentState = STATE_IDLE;
      }
      break;

    // ------------------------------------------------------------
    // STATE: ERROR RECOVERY (Self-Healing)
    // ------------------------------------------------------------
    case STATE_ERROR_RECOVERY:
      Serial.printf("[FSM] State: RECOVERY (Failures: %d)\n", errorCount);
      
      // Attempt Soft Fix: Restart Modem
      Serial.println("[FSM] Restarting Modem...");
      modem.restart();
      delay(10000); 

      // Check for Critical Failure (e.g., > 6 failures = 1.5 hours offline)
      if (errorCount > 6) {
        Serial.println("[FSM] CRITICAL FAILURE. Forcing Watchdog Reboot...");
        // Enter infinite loop -> Watchdog Timer will hit 0 -> Hard Reboot
        while(true) { 
            delay(1000); 
            // We intentionally DO NOT pet the dog here.
        } 
      }
      
      currentState = STATE_IDLE; // Try again next cycle
      break;
  }
}
