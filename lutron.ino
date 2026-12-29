#include <SPI.h>
#include <Ethernet.h>
#include "secrets.h"

byte MAC[] = { 0x02, 0xA4, 0xB3, 0x10, 0x22, 0x38 };
const int ETHERNET_CS_PIN = 10; // Ethernet Shield 2

struct Button {
  int integrationId; // Lutron integration ID
  int number;
  const char* name;
};

struct SwitchControl {
  int pin; // Arduino digital input #
  const char* name;
  Button button;
  bool state = false;             // last accepted position (true = on)
  bool reading = false;           // latest raw reading, not yet accepted
  unsigned long readingSince = 0; // when the raw reading last changed
};

SwitchControl switchControls[] = {
  {23, "Office", {57, 4, "Sconces and Sideboard Lamps"}},
  {25, "Living Room", {57, 1, "Floor Lamps"}},
  {27, "Door (Left)", {57, 5, "Exterior Lights"}},
  {29, "Door (Middle Left)", {57, 5, "Exterior Lights"}},
  {31, "Door (Middle Right)", {57, 5, "Exterior Lights"}},
  {33, "Door (Right)", {57, 10, "Hall 1 Pendant"}},
  {35, "Stairs (Left)", {34, 1, "Landing Sconce and Hall 2 Pendant"}},
  {37, "Stairs (Right)", {57, 10, "Hall 1 Pendant"}},
  {39, "Dining Room (Left)", {60, 2, "Dining Room Sconces and Chandelier"}},
  {41, "Dining Room (Right)", {60, 2, "Dining Room Sconces and Chandelier"}},
  {43, "Hall (Left)", {57, 10, "Hall 1 Pendant"}},
  {45, "Hall (Right)",  {58, 1, "Kitchen"}},
  {47, "Kitchen (Left)", {58, 1, "Kitchen"}},
  {49, "Kitchen (Middle Left)", {58, 1, "Kitchen"}},
  {51, "Kitchen (Middle Right)", {58, 1, "Kitchen"}},
  {53, "Kitchen (Right)", {58, 1, "Kitchen"}}
};

const int NUM_SWITCHES = sizeof(switchControls) / sizeof(switchControls[0]);

// All times are in milliseconds
const unsigned long DHCP_TIMEOUT = 15 * 1000UL;
const unsigned long DHCP_RETRY_DELAY = 5 * 1000UL;
const unsigned long MAINTAIN_INTERVAL = 1000;
const unsigned long CONNECT_TIMEOUT = 1000;
const unsigned long LOGIN_TIMEOUT = 5 * 1000UL;       // per login prompt
const unsigned long RECONNECT_DELAY = 5 * 1000UL;     // between failed attempts
const unsigned long REPLY_TIMEOUT = 3 * 1000UL;       // repeater must answer a command within this
const unsigned long KEEPALIVE_INTERVAL = 30 * 1000UL; // check the connection when it's quiet
const unsigned long PRESS_MAX_AGE = 10 * 1000UL;      // don't change lights long after a flip
const unsigned long RESTART_AFTER = 10 * 60 * 1000UL; // restart if offline this long
const unsigned long DEBOUNCE_TIME = 30;
const unsigned long RECEIVE_INTERVAL = 5;
const int MAX_PLAUSIBLE_RECEIVE = 2048;               // size of the Ethernet chip's receive buffer

EthernetClient client;

// Flips waiting to be sent to the repeater
struct Press {
  int switchIndex;
  unsigned long flippedAt;
};
const int MAX_PRESSES = 32;
Press presses[MAX_PRESSES];
int firstPress = 0;
int pressCount = 0;

bool loggedIn = false;
bool awaitingReply = false;
unsigned long sentAt = 0;
unsigned long lastReceivedAt = 0;
unsigned long lastConnectAttempt = 0;
unsigned long offlineSince = 0;

void log(const char* message) {
  if (Serial) {
    Serial.println(message);
  }
}

void log(const char* label, const char* detail) {
  if (Serial) {
    Serial.print(label);
    Serial.println(detail);
  }
}

// ---------- Switches ----------

void initializeSwitches() {
  for (int i = 0; i < NUM_SWITCHES; i++) {
    pinMode(switchControls[i].pin, INPUT_PULLUP);
  }
  delay(100); // wait for pull-up resistors to stabilize to prevent floating inputs
  for (int i = 0; i < NUM_SWITCHES; i++) {
    SwitchControl& control = switchControls[i];
    control.state = control.reading = (digitalRead(control.pin) == LOW);
    control.readingSince = millis();
  }
}

void queuePress(int switchIndex) {
  if (pressCount == MAX_PRESSES) {
    log("Too many flips waiting. Ignored: ", switchControls[switchIndex].name);
    return;
  }
  presses[(firstPress + pressCount) % MAX_PRESSES] = { switchIndex, millis() };
  pressCount++;
}

// Never waits for the repeater, so it can be called from anywhere
void scanSwitches() {
  for (int i = 0; i < NUM_SWITCHES; i++) {
    SwitchControl& control = switchControls[i];
    bool reading = (digitalRead(control.pin) == LOW);
    if (reading != control.reading) {
      control.reading = reading;
      control.readingSince = millis();
    } else if (reading != control.state && millis() - control.readingSince >= DEBOUNCE_TIME) {
      control.state = reading;
      if (Serial) {
        Serial.print("SWITCH: ");
        Serial.print(control.name);
        Serial.println(reading ? " turned on." : " turned off.");
      }
      queuePress(i);
    }
  }
}

// ---------- Repeater connection ----------

void disconnect(const char* reason) {
  log("Disconnected from Lutron RadioRA 2 Main Repeater: ", reason);
  client.stop();
  if (loggedIn) {
    offlineSince = millis();
    lastConnectAttempt = millis() - RECONNECT_DELAY; // first retry is immediate
  }
  loggedIn = false;
  awaitingReply = false;
}

// Used only while logging in. Keeps watching the switches while it waits.
bool waitForPrompt(const char* prompt) {
  const size_t length = strlen(prompt);
  size_t matched = 0;
  unsigned long start = millis();
  while (client.connected() && millis() - start < LOGIN_TIMEOUT) {
    scanSwitches();
    while (client.available() > 0) {
      int c = client.read();
      if (c < 0) {
        break;
      }
      matched = (c == prompt[matched]) ? matched + 1 : (c == prompt[0] ? 1 : 0);
      if (matched == length) {
        return true;
      }
    }
    delay(RECEIVE_INTERVAL);
  }
  log("No response from repeater while waiting for ", prompt);
  return false;
}

// Sends a whole line at once
bool sendLine(const char* text) {
  char line[80];
  int length = snprintf(line, sizeof(line), "%s\r\n", text);
  if (length <= 0 || length >= (int)sizeof(line)) {
    return false;
  }
  return client.write((const uint8_t*)line, length) == (size_t)length;
}

bool connectToRepeater() {
  log("Connecting to Lutron RadioRA 2 Main Repeater...");
  client.setConnectionTimeout(CONNECT_TIMEOUT);
  if (!client.connect(REPEATER_IP, REPEATER_PORT)) {
    log("Connection failed.");
    return false;
  }
  return waitForPrompt("login: ") && sendLine(REPEATER_USERNAME)
    && waitForPrompt("password: ") && sendLine(REPEATER_PASSWORD)
    && waitForPrompt("GNET>");
}

void maintainConnection() {
  if (loggedIn) {
    if (!client.connected()) {
      disconnect("connection closed");
    } else if (awaitingReply && millis() - sentAt >= REPLY_TIMEOUT) {
      disconnect("no reply");
    }
  }
  if (loggedIn) {
    return;
  }

  if (millis() - offlineSince >= RESTART_AFTER) {
    log("Offline too long. Restarting.");
    delay(100);
    NVIC_SystemReset();
  }
  if (millis() - lastConnectAttempt < RECONNECT_DELAY) {
    return;
  }
  if (connectToRepeater()) {
    loggedIn = true;
    awaitingReply = false;
    lastReceivedAt = millis();
    log("Connected to Lutron RadioRA 2 Main Repeater.");
  } else {
    client.stop();
  }
  lastConnectAttempt = millis();
}

void receiveReplies() {
  static unsigned long lastCheck = 0;
  if (!loggedIn || millis() - lastCheck < RECEIVE_INTERVAL) {
    return;
  }
  lastCheck = millis();

  int available = client.available();
  if (available <= 0) {
    return;
  }
  if (available > MAX_PLAUSIBLE_RECEIVE) {
    disconnect("invalid data from Ethernet chip");
    return;
  }
  uint8_t buffer[64];
  while (available > 0) {
    int count = client.read(buffer, min(available, (int)sizeof(buffer)));
    if (count <= 0) {
      break;
    }
    available -= count;
    lastReceivedAt = millis();
    awaitingReply = false; // any data shows that the repeater is responding
  }
}

bool sendCommand(const char* command) {
  if (!sendLine(command)) {
    disconnect("could not send");
    return false;
  }
  awaitingReply = true;
  sentAt = millis();
  return true;
}

void sendPresses() {
  // Forget flips that are too old, so lights don't change unexpectedly
  while (pressCount > 0 && millis() - presses[firstPress].flippedAt >= PRESS_MAX_AGE) {
    log("Repeater unavailable. Ignored: ", switchControls[presses[firstPress].switchIndex].name);
    firstPress = (firstPress + 1) % MAX_PRESSES;
    pressCount--;
  }
  if (!loggedIn || awaitingReply) {
    return;
  }
  if (pressCount > 0) {
    const Button& button = switchControls[presses[firstPress].switchIndex].button;
    // Not repeated if the reply is lost: the repeater may have acted on it, and a
    // second press could turn the lights back off
    firstPress = (firstPress + 1) % MAX_PRESSES;
    pressCount--;
    char command[50];
    snprintf(command, sizeof(command), "#DEVICE,%d,%d, 3", button.integrationId, button.number);
    if (sendCommand(command)) {
      log("SCENE: ", button.name);
    }
  } else if (millis() - lastReceivedAt >= KEEPALIVE_INTERVAL) {
    sendCommand("?SYSTEM,1"); // ask for the time; the answer shows the connection works
  }
}

// ---------- Main program ----------

void connectEthernet() {
  Ethernet.init(ETHERNET_CS_PIN);
  log("Bringing up Ethernet (DHCP)...");
  while (Ethernet.begin(MAC, DHCP_TIMEOUT) == 0) {
    log("No DHCP lease. Retrying...");
    delay(DHCP_RETRY_DELAY);
  }
  if (Serial) {
    Serial.print("Ethernet up: ");
    Serial.println(Ethernet.localIP());
  }
}

void setup() {
  Serial.begin(115200);
  connectEthernet();
  initializeSwitches();
  offlineSince = millis();
  lastConnectAttempt = millis() - RECONNECT_DELAY; // connect right away
}

void loop() {
  static unsigned long lastMaintain = 0;
  if (millis() - lastMaintain >= MAINTAIN_INTERVAL) {
    lastMaintain = millis();
    Ethernet.maintain(); // renew the DHCP lease when needed
  }
  scanSwitches();
  receiveReplies();
  maintainConnection();
  sendPresses();
}
