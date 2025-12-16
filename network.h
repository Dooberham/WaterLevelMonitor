#ifndef NETWORK_H
#define NETWORK_H


#include "config.h"
#include <TinyGsmClient.h>

// --- External Objects (Passed from main) ---
extern TinyGsm modem;
extern TinyGsmClient client;
extern HardwareSerial ModemSerial; // Needed for direct AT commands

// ================================================================
// 1. MODEM INIT & RESTART
// ================================================================

void initModem() {
    Serial.println("[NET] Initializing Modem Interface...");
    ModemSerial.begin(115200, SERIAL_8N1,MODEM_RX, MODEM_TX);
    delay(3000);

    // Try to talk to modem
    for (int i = 0; i < 10; i++) {
        modem.sendAT(GF(""));  // Send empty AT to auto-baud
        if (modem.waitResponse(1000) == 1) {
            Serial.println("[NET] Modem Responding!");
            modem.sendAT(GF("+CMEE=2")); // Enable verbose error messages
            modem.waitResponse();
            return;
        }
        Serial.print(".");
        esp_task_wdt_reset(); 
    }
    
    Serial.println("\n[NET] Error: Modem not responding (UART issue?).");
}

// ================================================================
// 2. CONNECTION LOGIC (Robust CREG=3 Fix)
// ================================================================

// Helper: Handle the "Registration Denied" loop common with Roaming SIMs
void fixRegistrationDenied() {
    Serial.println("[NET] Registration DENIED (CREG=3). Cycling COPS...");
    
    // 1. Force Deregister
    // This clears the "Forbidden PLMN" list in the modem
    modem.sendAT(GF("+COPS=2"));
    modem.waitResponse(10000); 
    
    Serial.println("[NET] Deregistered. Waiting 5s...");
    delay(5000); 
    esp_task_wdt_reset();

    // 2. Define APN explicitly before re-attaching
    // (Some carriers reject attachment if default APN is wrong)
    Serial.printf("[NET] Setting APN context to %s...\n", APN);
    modem.sendAT(GF("+CGDCONT=1,\"IP\",\""), APN, GF("\""));
    modem.waitResponse();

    // 3. Force Auto-Register
    Serial.println("[NET] Forcing Auto-Register (COPS=0)...");
    modem.sendAT(GF("+COPS=0"));
    
    // This scan can take 30-45 seconds. We loop to keep Watchdog alive.
    unsigned long start = millis();
    while (millis() - start < 45000) {
        esp_task_wdt_reset();
        if (modem.waitResponse(1000) == 1) break; // Got "OK"
    }
}

bool connectNetwork() {
    // A. Check if already connected (Fast path)
    if (modem.isNetworkConnected() && modem.isGprsConnected()) {
        return true;
    }

    Serial.println("[NET] Checking Registration Status...");
    
    // B. Check Registration (CREG)
    // 0=Not Reg, 1=Home, 2=Searching, 3=Denied, 5=Roaming
    int regStatus = modem.getRegistrationStatus();
    Serial.printf("[NET] CREG Status: %d\n", regStatus);

    // Fix Denied State
    if (regStatus == 3) {
        fixRegistrationDenied();
        regStatus = modem.getRegistrationStatus(); // Re-check
        Serial.printf("[NET] Post-Fix CREG Status: %d\n", regStatus);
    }

    // C. Check Signal
    int signal = modem.getSignalQuality();
    if (signal == 0 || signal == 99) {
        Serial.println("[NET] Warning: No Signal. Waiting 5s...");
        for(int i=0; i<5; i++) { delay(1000); esp_task_wdt_reset(); }
    }

    // D. Attach GPRS
    Serial.printf("[NET] Attaching to APN: %s\n", APN);
    
    // TinyGSM gprsConnect handles CGDCONT and CGACT
    // This can block for 20s+
    unsigned long tStart = millis();
    bool connected = false;
    
    // Wrapper loop to ensure we don't timeout the WDT during connection
    // Note: TinyGSM is blocking, so we rely on the 60s WDT being enough.
    // If gprsConnect hangs >60s, we WANT a reboot.
    connected = modem.gprsConnect(APN);

    if (connected) {
        Serial.println("[NET] Success! Connected.");
        return true;
    } else {
        Serial.println("[NET] Failure: Could not attach GPRS.");
        return false;
    }
}

// ================================================================
// 3. HTTP POST TO THINGSPEAK
// ================================================================

int postToThingSpeak(float value, String statusMsg) {
    if (!client.connect(TS_HOST, 80)) {
        Serial.println("[NET] Error: Socket Connect Failed.");
        return -1;
    }

    // Construct Payload
    String postData = "api_key=" + String(TS_API_KEY) + "&field1=" + String(value, 2);
    if (statusMsg != "") {
        postData += "&status=" + statusMsg;
    }

    // Send Headers
    client.print("POST /update HTTP/1.1\r\n");
    client.print("Host: api.thingspeak.com\r\n");
    client.print("Connection: close\r\n");
    client.print("Content-Type: application/x-www-form-urlencoded\r\n");
    client.print("Content-Length: ");
    client.print(postData.length());
    client.print("\r\n\r\n");
    client.print(postData);

    // Read Response
    unsigned long timeout = millis();
    bool success = false;
    
    while (client.connected() && millis() - timeout < 10000) {
        esp_task_wdt_reset(); // Keep alive while waiting for server
        
        if (client.available()) {
            String line = client.readStringUntil('\n');
            // Check for success code
            if (line.indexOf("200 OK") > 0 || line.indexOf("Status: 200") > 0) {
                success = true;
            }
            // (Optional) Parse Date: header here if you implement Time Sync later
        }
    }
    
    client.stop();
    return success ? 200 : -1;
}
#endif
