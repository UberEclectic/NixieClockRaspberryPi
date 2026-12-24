//============================================================================
// Name        : DisplayNixie.cpp
// Author      : GRA&AFCH @ Leon Shaner
// Version     : v2.3.1
// Copyright   : Free
// Description : Display time on shields NCS314 v2.x or NCS312
//============================================================================

#define _VERSION "2.3.1 SHANER"

#include <iostream>
#include <wiringPi.h>
#include <wiringPiSPI.h>
#include <ctime>
#include <string.h>
#include <wiringPiI2C.h>
#include <softTone.h>
#include <softPwm.h>
#include <signal.h>
#include <atomic>
#include <mutex>
#include <sstream>
#include <string>
#include <cctype>
#include <cstdlib>
#include <thread>
#include <dlfcn.h>
#include <unistd.h>

using namespace std;
#define R5222_PIN 22
bool HV5222;
#define LEpin 3
#define UP_BUTTON_PIN 1
#define DOWN_BUTTON_PIN 4
#define MODE_BUTTON_PIN 5
#define BUZZER_PIN 0
#define I2CAdress 0x68
#define I2CFlush 0

#define DEBOUNCE_DELAY 150
#define TOTAL_DELAY 17

#define SECOND_REGISTER 0x0
#define MINUTE_REGISTER 0x1
#define HOUR_REGISTER 0x2
#define WEEK_REGISTER 0x3
#define DAY_REGISTER 0x4
#define MONTH_REGISTER 0x5
#define YEAR_REGISTER 0x6

#define RED_LIGHT_PIN 28
#define GREEN_LIGHT_PIN 27
#define BLUE_LIGHT_PIN 29
#define MAX_POWER 100
#define INIT_CYCLE_FREQ 5
#define INIT_CYCLE_BUMP 5

#define UPPER_DOTS_MASK 0x80000000
#define LOWER_DOTS_MASK 0x40000000

#define LEFT_REPR_START 5
#define LEFT_BUFFER_START 0
#define RIGHT_REPR_START 2
#define RIGHT_BUFFER_START 4

uint16_t SymbolArray[10]={1, 2, 4, 8, 16, 32, 64, 128, 256, 512};

int fileDesc;
int redLight = 100;
int greenLight = 0;
int blueLight = 0;
int lightCycle = 0;
bool dotState = 0;
int rotator = 0;
int cycleFreq = INIT_CYCLE_FREQ;

// Set initial fireworks mode true=on; false=off
// Atomic because it's toggled from the physical-button ISR thread, the main
// loop, and (see below) the MQTT thread, then read from the main loop.
atomic<bool> doFireworks(false);

// Set default clock mode
// NOTE:  true means rely on system to keep time (e.g. NTP assisted for accuracy).
bool useSystemRTC = true;

// Set the hour mode
// Set use12hour = true for hours 0-12 and 1-11 (e.g. a.m./p.m. implied)
// Set use12hour = false for hours 0-23
bool use12hour = true;

//=================== Remote (MQTT / Home Assistant) control ===================
// MQTT support is fully opt-in: DisplayNixie is NOT linked against
// libmosquitto at build time, so it builds and runs with zero new
// dependencies for anyone who doesn't want this feature. If (and only if)
// "mqtthost=" is given on the command line, we dlopen() libmosquitto at
// runtime and resolve the handful of functions we need via dlsym(). If the
// library isn't installed, we print an error and continue on as a normal
// standalone clock instead of refusing to start.
//
// The declarations below mirror the real, stable libmosquitto public API
// (unchanged for many years) closely enough to call it via function
// pointers; they intentionally avoid requiring <mosquitto.h> to be present.

struct mosquitto; // opaque, never dereferenced directly

struct mosquitto_message {
	int mid;
	char *topic;
	void *payload;
	int payloadlen;
	int qos;
	bool retain;
};

typedef void (*mosq_connect_cb_t)(struct mosquitto *, void *, int);
typedef void (*mosq_disconnect_cb_t)(struct mosquitto *, void *, int);
typedef void (*mosq_message_cb_t)(struct mosquitto *, void *, const struct mosquitto_message *);

struct MosquittoApi {
	void *handle = nullptr;
	bool loaded = false;

	void (*lib_init)(void) = nullptr;
	struct mosquitto *(*mosq_new)(const char *, bool, void *) = nullptr;
	int (*username_pw_set)(struct mosquitto *, const char *, const char *) = nullptr;
	int (*will_set)(struct mosquitto *, const char *, int, const void *, int, bool) = nullptr;
	void (*connect_callback_set)(struct mosquitto *, mosq_connect_cb_t) = nullptr;
	void (*disconnect_callback_set)(struct mosquitto *, mosq_disconnect_cb_t) = nullptr;
	void (*message_callback_set)(struct mosquitto *, mosq_message_cb_t) = nullptr;
	int (*reconnect_delay_set)(struct mosquitto *, unsigned int, unsigned int, bool) = nullptr;
	int (*connect_async)(struct mosquitto *, const char *, int, int) = nullptr;
	int (*disconnect)(struct mosquitto *) = nullptr;
	int (*loop_start)(struct mosquitto *) = nullptr;
	int (*subscribe)(struct mosquitto *, int *, const char *, int) = nullptr;
	int (*publish)(struct mosquitto *, int *, const char *, int, const void *, int, bool) = nullptr;
	const char *(*connack_string)(int) = nullptr;
};

static MosquittoApi g_mq;
static struct mosquitto *g_mosq = nullptr;
static string g_mqttTopic = "nixie/cmd";
static atomic<bool> g_mqttConnected(false);

// Longest we wait at shutdown for "offline" to reach the broker.
#define MQTT_SHUTDOWN_WAIT_MS 500

#define LOAD_MQTT_SYM(field, name) \
	g_mq.field = reinterpret_cast<decltype(g_mq.field)>(dlsym(g_mq.handle, name)); \
	if (!g_mq.field) { printf("MQTT: symbol \"%s\" not found in libmosquitto; disabling MQTT.\n", name); return false; }

// Tries to dlopen libmosquitto and resolve every symbol we use. Only called
// when the user actually asked for MQTT (mqtthost= was given).
bool loadMosquittoLibrary() {
	g_mq.handle = dlopen("libmosquitto.so.1", RTLD_NOW | RTLD_GLOBAL);
	if (!g_mq.handle)
		g_mq.handle = dlopen("libmosquitto.so", RTLD_NOW | RTLD_GLOBAL);
	if (!g_mq.handle) {
		puts("MQTT: mqtthost= was given, but libmosquitto could not be loaded.");
		puts("MQTT: install it with: sudo apt install libmosquitto1");
		puts("MQTT: continuing without remote control.");
		return false;
	}

	LOAD_MQTT_SYM(lib_init, "mosquitto_lib_init");
	LOAD_MQTT_SYM(mosq_new, "mosquitto_new");
	LOAD_MQTT_SYM(username_pw_set, "mosquitto_username_pw_set");
	LOAD_MQTT_SYM(will_set, "mosquitto_will_set");
	LOAD_MQTT_SYM(connect_callback_set, "mosquitto_connect_callback_set");
	LOAD_MQTT_SYM(disconnect_callback_set, "mosquitto_disconnect_callback_set");
	LOAD_MQTT_SYM(message_callback_set, "mosquitto_message_callback_set");
	LOAD_MQTT_SYM(reconnect_delay_set, "mosquitto_reconnect_delay_set");
	LOAD_MQTT_SYM(connect_async, "mosquitto_connect_async");
	LOAD_MQTT_SYM(disconnect, "mosquitto_disconnect");
	LOAD_MQTT_SYM(loop_start, "mosquitto_loop_start");
	LOAD_MQTT_SYM(subscribe, "mosquitto_subscribe");
	LOAD_MQTT_SYM(publish, "mosquitto_publish");
	LOAD_MQTT_SYM(connack_string, "mosquitto_connack_string");

	g_mq.loaded = true;
	return true;
}
#undef LOAD_MQTT_SYM

// Forward declarations: defined further down, but needed by handleMqttCommand.
void resetFireWorks();
void initFireWorks();

// What the tubes are currently showing. Independent of doFireworks, which
// only controls the RGB LEDs.
enum class DigitSource { CLOCK, COUNTDOWN, DIGITS };
atomic<DigitSource> g_digitSource(DigitSource::CLOCK);

// Countdown target (epoch seconds); valid while g_digitSource == COUNTDOWN.
atomic<time_t> g_countdownEnd(0);

// Static 6-digit string shown while g_digitSource == DIGITS.
mutex g_digitsMutex;
char g_pinnedDigits[7] = "000000";

// How long (seconds) a finished countdown stays on the tubes (flashing
// zeroes, fireworks running) before automatically reverting to the clock.
#define COUNTDOWN_EXPIRY_DISPLAY_SECS 15

const char* digitSourceName(DigitSource s) {
	switch (s) {
		case DigitSource::CLOCK: return "clock";
		case DigitSource::COUNTDOWN: return "countdown";
		case DigitSource::DIGITS: return "digits";
	}
	return "clock";
}

void mqttPublish(const string &subtopic, const string &payload, bool retain) {
	if (!g_mosq) return;
	string fullTopic = g_mqttTopic + subtopic;
	g_mq.publish(g_mosq, nullptr, fullTopic.c_str(), (int)payload.size(), payload.c_str(), 0, retain);
}

void publishMode() {
	mqttPublish("/state/mode", digitSourceName(g_digitSource.load()), true);
}

void publishFireworks() {
	mqttPublish("/state/fireworks", doFireworks.load() ? "on" : "off", true);
}

void publishCountdownRemaining(long remaining) {
	mqttPublish("/state/countdown_remaining", to_string(remaining), true);
}

// Handles a command received on the MQTT command topic. Plain-text,
// space-separated: "clock" | "countdown <seconds>" | "digits <6 digits>" |
// "fireworks on|off" | "status".
void handleMqttCommand(const string &payload) {
	istringstream iss(payload);
	string cmd;
	iss >> cmd;

	if (cmd == "clock") {
		g_digitSource = DigitSource::CLOCK;
		puts("MQTT: mode -> clock");
		publishMode();
	}
	else if (cmd == "countdown") {
		long secs = 0;
		iss >> secs;
		if (secs > 0) {
			if (secs > 359999) secs = 359999; // clamp to 99:59:59, the tubes' display limit
			g_countdownEnd = time(nullptr) + secs;
			g_digitSource = DigitSource::COUNTDOWN;
			printf("MQTT: countdown started for %ld seconds\n", secs);
			publishMode();
		}
		else
			puts("MQTT: ignoring countdown command with invalid/missing seconds");
	}
	else if (cmd == "digits") {
		string val;
		iss >> val;
		bool allDigits = val.size() == 6;
		for (char c : val)
			if (!isdigit((unsigned char)c)) allDigits = false;
		if (allDigits) {
			lock_guard<mutex> lock(g_digitsMutex);
			memcpy(g_pinnedDigits, val.c_str(), 6);
			g_pinnedDigits[6] = '\0';
			g_digitSource = DigitSource::DIGITS;
			printf("MQTT: mode -> digits (%s)\n", g_pinnedDigits);
			publishMode();
		}
		else
			printf("MQTT: ignoring malformed digits command, payload=\"%s\"\n", payload.c_str());
	}
	else if (cmd == "fireworks") {
		string state;
		iss >> state;
		if (state == "on") {
			doFireworks = true;
			initFireWorks();
			puts("MQTT: fireworks -> on");
			publishFireworks();
		}
		else if (state == "off") {
			doFireworks = false;
			resetFireWorks();
			puts("MQTT: fireworks -> off");
			publishFireworks();
		}
		else
			printf("MQTT: ignoring malformed fireworks command, payload=\"%s\"\n", payload.c_str());
	}
	else if (cmd == "status") {
		publishMode();
		publishFireworks();
	}
	else
		printf("MQTT: unknown command \"%s\"\n", cmd.c_str());
}

void on_mqtt_message(struct mosquitto *mosq, void *userdata, const struct mosquitto_message *msg) {
	(void)mosq; (void)userdata;
	if (!msg->payload || msg->payloadlen <= 0) return;
	handleMqttCommand(string((char*)msg->payload, msg->payloadlen));
}

void on_mqtt_connect(struct mosquitto *mosq, void *userdata, int rc) {
	(void)userdata;
	if (rc == 0) {
		g_mqttConnected = true;
		puts("MQTT: connected.");
		g_mq.subscribe(mosq, nullptr, g_mqttTopic.c_str(), 0);
		string availTopic = g_mqttTopic + "/availability";
		g_mq.publish(mosq, nullptr, availTopic.c_str(), 6, "online", 0, true);
		publishMode();
		publishFireworks();
	}
	else
		printf("MQTT: connect failed: %s\n", g_mq.connack_string(rc));
}

void on_mqtt_disconnect(struct mosquitto *mosq, void *userdata, int rc) {
	(void)mosq; (void)userdata; (void)rc;
	g_mqttConnected = false;
}

// Starts the MQTT client on its own background thread (via
// mosquitto_loop_start); the main display loop never blocks on network I/O.
bool setupMQTT(const string &host, int port, const string &user, const string &pass, const string &clientId) {
	if (!loadMosquittoLibrary())
		return false;

	g_mq.lib_init();
	g_mosq = g_mq.mosq_new(clientId.c_str(), true, nullptr);
	if (!g_mosq) {
		puts("MQTT: failed to create client.");
		return false;
	}
	if (!user.empty())
		g_mq.username_pw_set(g_mosq, user.c_str(), pass.empty() ? nullptr : pass.c_str());

	string availTopic = g_mqttTopic + "/availability";
	g_mq.will_set(g_mosq, availTopic.c_str(), 7, "offline", 0, true);

	g_mq.connect_callback_set(g_mosq, on_mqtt_connect);
	g_mq.disconnect_callback_set(g_mosq, on_mqtt_disconnect);
	g_mq.message_callback_set(g_mosq, on_mqtt_message);
	g_mq.reconnect_delay_set(g_mosq, 2, 30, true);

	// Despite its name, connect_async() resolves the hostname synchronously,
	// which can block for many seconds if DNS is down. Run it off the main
	// thread so the clock starts, and reacts to SIGTERM, regardless.
	thread([host, port]() {
		if (g_mq.connect_async(g_mosq, host.c_str(), port, 60) != 0 /* MOSQ_ERR_SUCCESS */)
			puts("MQTT: initial connect attempt failed; will keep retrying in the background.");
		g_mq.loop_start(g_mosq);
	}).detach();
	printf("MQTT: connecting to %s:%d, command topic \"%s\"\n", host.c_str(), port, g_mqttTopic.c_str());
	return true;
}

// Says goodbye to the broker, waiting a bounded time. Must be followed by
// _exit(): the MQTT threads are deliberately left running.
//
// Do NOT stop/join/cancel the network thread here. It may be stuck in a DNS
// lookup or TCP connect, so joining can take minutes; and cancelling it
// (mosquitto_loop_stop with force=true) can kill it while it holds one of
// libmosquitto's locks, after which mosquitto_disconnect() hangs forever.
void teardownMQTT() {
	if (!g_mosq || !g_mqttConnected) return;
	string availTopic = g_mqttTopic + "/availability";
	// Both calls only queue; the network thread sends them in order, then
	// calls on_mqtt_disconnect.
	g_mq.publish(g_mosq, nullptr, availTopic.c_str(), 7, "offline", 0, true);
	g_mq.disconnect(g_mosq);
	for (int waited = 0; g_mqttConnected && waited < MQTT_SHUTDOWN_WAIT_MS; waited += 10)
		delay(10);
}
//================================================================================

int bcdToDec(int val) {
	return ((val / 16  * 10) + (val % 16));
}

int decToBcd(int val) {
	return ((val / 10  * 16) + (val % 10));
}

tm addHourToDate(tm date) {
	date.tm_hour += 1;
	mktime(&date);
	return date;
}

tm addMinuteToDate(tm date) {
	date.tm_min += 1;
	mktime(&date);
	return date;
}

tm getRTCDate() {
	wiringPiI2CWrite(fileDesc, I2CFlush);
	tm date;
	date.tm_sec =  bcdToDec(wiringPiI2CReadReg8(fileDesc,SECOND_REGISTER));
	date.tm_min =  bcdToDec(wiringPiI2CReadReg8(fileDesc,MINUTE_REGISTER));
	if (use12hour)
	{
		date.tm_hour = bcdToDec(wiringPiI2CReadReg8(fileDesc,HOUR_REGISTER));
		if (date.tm_hour > 12)
			date.tm_hour -= 12;
	}
	else
		date.tm_hour = bcdToDec(wiringPiI2CReadReg8(fileDesc,HOUR_REGISTER));
	date.tm_wday = bcdToDec(wiringPiI2CReadReg8(fileDesc,WEEK_REGISTER));
	date.tm_mday = bcdToDec(wiringPiI2CReadReg8(fileDesc,DAY_REGISTER));
	date.tm_mon =  bcdToDec(wiringPiI2CReadReg8(fileDesc,MONTH_REGISTER));
	date.tm_year = bcdToDec(wiringPiI2CReadReg8(fileDesc,YEAR_REGISTER));
	date.tm_isdst = 0;
	return date;
}

void updateRTCHour(tm date) {
	wiringPiI2CWrite(fileDesc, I2CFlush);
	wiringPiI2CWriteReg8(fileDesc,HOUR_REGISTER,decToBcd(date.tm_hour));
	wiringPiI2CWrite(fileDesc, I2CFlush);
}

void updateRTCMinute(tm date) {
	wiringPiI2CWrite(fileDesc, I2CFlush);
	wiringPiI2CWriteReg8(fileDesc,MINUTE_REGISTER,decToBcd(date.tm_min));
	wiringPiI2CWriteReg8(fileDesc,HOUR_REGISTER,decToBcd(date.tm_hour));
	wiringPiI2CWrite(fileDesc, I2CFlush);
}
void resetRTCSecond() {
	wiringPiI2CWrite(fileDesc, I2CFlush);
	wiringPiI2CWriteReg8(fileDesc,SECOND_REGISTER, 0);
	wiringPiI2CWrite(fileDesc, I2CFlush);
}

void writeRTCDate(tm date) {
	wiringPiI2CWrite(fileDesc, I2CFlush);
	wiringPiI2CWriteReg8(fileDesc,SECOND_REGISTER,decToBcd(date.tm_sec));
	wiringPiI2CWriteReg8(fileDesc,MINUTE_REGISTER,decToBcd(date.tm_min));
	wiringPiI2CWriteReg8(fileDesc,HOUR_REGISTER,decToBcd(date.tm_hour));
	wiringPiI2CWriteReg8(fileDesc,WEEK_REGISTER,decToBcd(date.tm_wday));
	wiringPiI2CWriteReg8(fileDesc,DAY_REGISTER,decToBcd(date.tm_mday));
	wiringPiI2CWriteReg8(fileDesc,MONTH_REGISTER,decToBcd(date.tm_mon));
	wiringPiI2CWriteReg8(fileDesc,YEAR_REGISTER,decToBcd(date.tm_year));
	wiringPiI2CWrite(fileDesc, I2CFlush);
}

void initPin(int pin) {
	pinMode(pin, INPUT);
	pullUpDnControl(pin, PUD_UP);

}

void resetFireWorks() {
	redLight = 0;
	greenLight = 0;
	blueLight = 0; 
	softPwmWrite(RED_LIGHT_PIN, redLight);
	softPwmWrite(GREEN_LIGHT_PIN, greenLight);
	softPwmWrite(BLUE_LIGHT_PIN, blueLight);
}

void initFireWorks() {
	redLight = 5;
	greenLight = 0;
	blueLight = 0; 
	softPwmWrite(RED_LIGHT_PIN, redLight);
	softPwmWrite(GREEN_LIGHT_PIN, greenLight);
	softPwmWrite(BLUE_LIGHT_PIN, blueLight);
}

void funcMode(void) {
	static unsigned long modeTime = 0;
	if ((millis() - modeTime) > DEBOUNCE_DELAY) {
		puts("MODE button was pressed.");
// Mode Switch toggles Fireworks on/off
		doFireworks = !doFireworks;
		if (!doFireworks)
			resetFireWorks();
		else
			initFireWorks();
		publishFireworks();
		modeTime = millis();
	}
}

void funcUp(void) {
	static unsigned long buttonTime = 0;
	if ((millis() - buttonTime) > DEBOUNCE_DELAY) {
// UP button speeds up Fireworks
		cycleFreq = ((cycleFreq + INIT_CYCLE_BUMP) / INIT_CYCLE_BUMP ) * INIT_CYCLE_BUMP;
		if (cycleFreq >= MAX_POWER / 2 )
		{
			cycleFreq = MAX_POWER / 2;
			printf("Up button was pressed. Already at fastest speed, %d; ignoring.\n", cycleFreq);
		}
		else
			printf("UP button was pressed. Frequency=%d\n", cycleFreq);
		buttonTime = millis();
	}
}

void funcDown(void) {
	static unsigned long buttonTime = 0;
	if ((millis() - buttonTime) > DEBOUNCE_DELAY) {
// Down button slows down Fireworks
		cycleFreq = ((cycleFreq - INIT_CYCLE_BUMP) / INIT_CYCLE_BUMP ) * INIT_CYCLE_BUMP;
		if (cycleFreq <= 1 )
		{
			cycleFreq = 1;
			printf("Down button was pressed. Already at slowest speed, %d; ignoring.\n", cycleFreq);
		}
		else
			printf("Down button was pressed. Frequency=%d\n", cycleFreq);
	}
	buttonTime = millis();
}


uint32_t get32Rep(char * _stringToDisplay, int start) {
	uint32_t var32 = 0;

	var32= (SymbolArray[_stringToDisplay[start]-0x30])<<20;
	var32|=(SymbolArray[_stringToDisplay[start - 1]-0x30])<<10;
	var32|=(SymbolArray[_stringToDisplay[start - 2]-0x30]);
	return var32;
}

void fillBuffer(uint32_t var32, unsigned char * buffer, int start) {
	buffer[start] = var32>>24;
	buffer[start + 1] = var32>>16;
	buffer[start + 2] = var32>>8;
	buffer[start + 3] = var32;
}

void dotBlink()
{
	static unsigned int lastTimeBlink=millis();

	if ((millis() - lastTimeBlink) >= 1000)
	{
		lastTimeBlink=millis();
		dotState = !dotState;
	}
}

void rotateFireWorks() {
	int fireworks[] = {0,0,1,
					  -1,0,0,
			           0,1,0,
					   0,0,-1,
					   1,0,0,
					   0,-1,0
	};
	redLight += fireworks[rotator * 3];
	greenLight += fireworks[rotator * 3 + 1];
	blueLight += fireworks[rotator * 3 + 2];
	softPwmWrite(RED_LIGHT_PIN, redLight);
	softPwmWrite(GREEN_LIGHT_PIN, greenLight);
	softPwmWrite(BLUE_LIGHT_PIN, blueLight);
	lightCycle = lightCycle + cycleFreq;
	if (lightCycle >= MAX_POWER) {
		rotator = rotator + 1;
		lightCycle  = 0;
	}
	if (rotator > 5)
	rotator = 0;
}


uint32_t addBlinkTo32Rep(uint32_t var) {
	if (dotState)
	{
		var &=~LOWER_DOTS_MASK;
		var &=~UPPER_DOTS_MASK;
	}
	else
	{
		var |=LOWER_DOTS_MASK;
		var |=UPPER_DOTS_MASK;
	}
	return var;
}

// Interrupt handler to turn off Nixie upon SIGINT(2), SIGQUIT(3), SIGTERM(15), but not SIGKILL(9)
//
// IMPORTANT: this only records that a signal arrived. The kernel can deliver
// SIGTERM to *any* thread in the process, including libmosquitto's background
// network thread (started by mosquitto_loop_start), possibly while it holds a
// lock that teardownMQTT() needs. All blocking/allocating work happens in
// doShutdown(), called from the main loop on the main thread instead.
volatile sig_atomic_t g_shutdownSignal = 0;

void signal_handler (int sig_received)
{
	g_shutdownSignal = sig_received;
}

void doShutdown(int sig_received)
{
	printf("Received Signal %d; Exiting.\n", sig_received);
	digitalWrite(RED_LIGHT_PIN, LOW);
	digitalWrite(GREEN_LIGHT_PIN, LOW);
	digitalWrite(BLUE_LIGHT_PIN, LOW);
	digitalWrite(LEpin, LOW);
	teardownMQTT();
	// _exit(), not exit(): background threads are still running, so skip
	// static destructors and library cleanup and let the kernel reclaim it all.
	fflush(stdout);
	// 0 = clean, requested shutdown; anything else makes systemd log a failure.
	_exit(0);
}

//uint64_t* reverseBit(uint64_t num);
uint64_t reverseBit(uint64_t num);

int main(int argc, char* argv[]) {

	// Setup signal handlers
  	signal(SIGINT, signal_handler);
  	signal(SIGQUIT, signal_handler);
  	signal(SIGTERM, signal_handler);

	printf("Nixie Clock v%s \n\r", _VERSION);

	wiringPiSetup();

	//softToneCreate (BUZZER_PIN);
	//softToneWrite(BUZZER_PIN, 1000);

	softPwmCreate(GREEN_LIGHT_PIN, 0, MAX_POWER);
	softPwmCreate(BLUE_LIGHT_PIN, 0, MAX_POWER);


// Crude command-line argument handling
	string mqttHost;
	int mqttPort = 1883;
	string mqttUser;
	string mqttPass;
	string mqttClientId = "nixie-clock";

	if (argc >= 2)
	{
		int curr_arg = 1;
		while (curr_arg < argc)
		{
			if (!strcmp(argv[curr_arg],"nosysclock"))
				useSystemRTC = false;
			else if (!strcmp(argv[curr_arg],"24hour"))
				use12hour = false;
			else if (!strcmp(argv[curr_arg],"fireworks"))
				doFireworks = true;
			else if (!strncmp(argv[curr_arg],"mqtthost=",9))
				mqttHost = argv[curr_arg] + 9;
			else if (!strncmp(argv[curr_arg],"mqttport=",9))
				mqttPort = atoi(argv[curr_arg] + 9);
			else if (!strncmp(argv[curr_arg],"mqttuser=",9))
				mqttUser = argv[curr_arg] + 9;
			else if (!strncmp(argv[curr_arg],"mqttpass=",9))
				mqttPass = argv[curr_arg] + 9;
			else if (!strncmp(argv[curr_arg],"mqtttopic=",10))
				g_mqttTopic = argv[curr_arg] + 10;
			else if (!strncmp(argv[curr_arg],"mqttclientid=",13))
				mqttClientId = argv[curr_arg] + 13;
			else
			{
				printf("ERROR: %s Unknown argument, \"%s\" on command line.\n\n", argv[0], argv[1]);
				printf("USAGE: %s                 -- Use system clock in 12-hour mode.\n", argv[0]);
				printf("       %s nosysclock      -- use Nixie clock (e.g. not NTP assisted).\n", argv[0]);
				printf("       %s 24hour          -- use 24-hour mode.\n", argv[0]);
				printf("       %s fireworks       -- enable fireworks.\n", argv[0]);
				printf("       %s mqtthost=HOST   -- enable MQTT remote control, connect to broker HOST.\n", argv[0]);
				printf("       %s mqttport=PORT   -- MQTT broker port (default 1883).\n", argv[0]);
				printf("       %s mqttuser=USER   -- MQTT username, if required.\n", argv[0]);
				printf("       %s mqttpass=PASS   -- MQTT password, if required.\n", argv[0]);
				printf("       %s mqtttopic=TOPIC -- MQTT command topic (default \"nixie/cmd\").\n", argv[0]);
				printf("       %s mqttclientid=ID -- MQTT client id (default \"nixie-clock\").\n", argv[0]);
				puts("\nNOTE:  Any combination/order of above arguments is allowed.\n");
				exit(10);
			}
			curr_arg += 1;
		}
	}

	if (!mqttHost.empty())
		setupMQTT(mqttHost, mqttPort, mqttUser, mqttPass, mqttClientId);
	else
		puts("MQTT remote control disabled (no mqtthost= given).");


// Tell the user the RTC mode
	if (useSystemRTC)
		puts("Using system RTC (eg. NTP assisted accuracy).");
	else
		puts("Using Nixie embedded RTC (e.g. not NTP assisted).");

// Tell the user the hour mode
	if (use12hour)
		puts("Using 12-hour display (implied a.m./p.m.).");
	else
		puts("Using 24-hour display.");

// Tell the user the fireworks mode
	if (doFireworks)
		puts("Fireworks ENABLED at start.");
	else
		puts("Fireworks DISABLED at start.");

// Further setup...
	initPin(UP_BUTTON_PIN);
	initPin(DOWN_BUTTON_PIN);
	initPin(MODE_BUTTON_PIN);

// Initial setup for multi-color LED's based on default doFirewworks boolean
	if (doFireworks)
		softPwmCreate(RED_LIGHT_PIN, 100, MAX_POWER);
	else
	{
		softPwmCreate(RED_LIGHT_PIN, 0, MAX_POWER);
		resetFireWorks();
	}

// Mode Switch toggles Fireworks on/off
	wiringPiISR(MODE_BUTTON_PIN,INT_EDGE_RISING,&funcMode);

// Open the Nixie device
	fileDesc = wiringPiI2CSetup(I2CAdress);

// Further date setup
	tm date = getRTCDate();
	time_t seconds = time(NULL);
	tm* timeinfo = localtime (&seconds);

// Tell the user the SPI status
	if (wiringPiSPISetupMode (0, 2000000, 2)) {
		puts("SPI ok");
	}
	else {
		puts("SPI NOT ok");
		return 0;
	}

	pinMode(R5222_PIN, INPUT);
	pullUpDnControl(R5222_PIN, PUD_UP);
	HV5222=!digitalRead(R5222_PIN);
	if (HV5222) puts("R52222 resistor detected. HV5222 algorithm is used.");
	uint64_t reverseBuffValue;

// Loop forever displaying the time
	long buttonDelay = millis();

	do {
		if (g_shutdownSignal)
			doShutdown(g_shutdownSignal);

		char _stringToDisplay[8];


// NOTE:  RTC relies on system to keep time (e.g. NTP assisted for accuracy).
		if (useSystemRTC)
		{
			seconds = time(NULL);
			timeinfo = localtime (&seconds);
			date.tm_mday = timeinfo->tm_mday;
			date.tm_wday = timeinfo->tm_wday;
			date.tm_mon =  timeinfo->tm_mon + 1;
			date.tm_year = timeinfo->tm_year - 100;
			writeRTCDate(*timeinfo);
		}

// NOTE:  RTC relies on Nixie to keep time (e.g. no NTP).
		date = getRTCDate();

// Decide what the tubes show this frame: the normal clock, a remotely
// requested countdown, or a remotely pinned digit string.
		DigitSource digitSource = g_digitSource.load();
		if (digitSource == DigitSource::COUNTDOWN)
		{
			static time_t expiredAt = 0;
			static bool expiredHandled = false;

			time_t now = time(NULL);
			long remaining = (long)(g_countdownEnd.load() - now);
			if (remaining <= 0)
			{
				remaining = 0;
				if (!expiredHandled)
				{
					expiredHandled = true;
					expiredAt = now;
					if (!doFireworks)
					{
						doFireworks = true;
						initFireWorks();
						publishFireworks();
					}
					puts("Countdown reached zero.");
				}
				else if ((now - expiredAt) > COUNTDOWN_EXPIRY_DISPLAY_SECS)
				{
					g_digitSource = DigitSource::CLOCK;
					digitSource = DigitSource::CLOCK;
					doFireworks = false;
					resetFireWorks();
					publishFireworks();
					publishMode();
					expiredHandled = false;
					puts("Countdown display finished; reverting to clock.");
				}
			}

			static long lastPublishedRemaining = -1;
			if (remaining != lastPublishedRemaining)
			{
				publishCountdownRemaining(remaining);
				lastPublishedRemaining = remaining;
			}

			int hh = (int)(remaining / 3600);
			int mm = (int)((remaining / 60) % 60);
			int ss = (int)(remaining % 60);
			snprintf(_stringToDisplay, sizeof(_stringToDisplay), "%02d%02d%02d", hh, mm, ss);
		}

		if (digitSource == DigitSource::DIGITS)
		{
			lock_guard<mutex> lock(g_digitsMutex);
			memcpy(_stringToDisplay, g_pinnedDigits, 7);
		}

		if (digitSource == DigitSource::CLOCK)
		{
			char* format = (char*) "%H%M%S";
			strftime(_stringToDisplay, 8, format, &date);
		}


		pinMode(LEpin, OUTPUT);
		dotBlink();

		unsigned char buff[8];

		uint32_t var32 = get32Rep(_stringToDisplay, LEFT_REPR_START);
		var32 = addBlinkTo32Rep(var32);
		fillBuffer(var32, buff , LEFT_BUFFER_START);

		var32 = get32Rep(_stringToDisplay, RIGHT_REPR_START);
		var32 = addBlinkTo32Rep(var32);
		fillBuffer(var32, buff , RIGHT_BUFFER_START);



		if (doFireworks)
		{
			// Handle Fireworks speed UP / Down
			if (digitalRead(UP_BUTTON_PIN) == 0 && (millis() - buttonDelay) > DEBOUNCE_DELAY) {
				funcUp();
				initFireWorks();
				buttonDelay = millis();
			}
			if (digitalRead(DOWN_BUTTON_PIN) == 0 && (millis() - buttonDelay) > DEBOUNCE_DELAY) {
				funcDown();
				initFireWorks();
				buttonDelay = millis();
			}
			rotateFireWorks();
		}

		digitalWrite(LEpin, LOW);

		if (HV5222)
		{
			reverseBuffValue=reverseBit(*(uint64_t*)buff);
			buff[4]=reverseBuffValue;
			buff[5]=reverseBuffValue>>8;
			buff[6]=reverseBuffValue>>16;
			buff[7]=reverseBuffValue>>24;
			buff[0]=reverseBuffValue>>32;
			buff[1]=reverseBuffValue>>40;
			buff[2]=reverseBuffValue>>48;
			buff[3]=reverseBuffValue>>56;
		}

		wiringPiSPIDataRW(0, buff, 8);
		digitalWrite(LEpin, HIGH);
		delay (TOTAL_DELAY);
	}
	while (true);
	return 0;
}

//uint64_t* reverseBit(uint64_t num)
uint64_t reverseBit(uint64_t num)
{
	uint64_t reverse_num=0;
	int i;
	for (i=0; i<64; i++)
	{
		if ((num & ((uint64_t)1<<i)))
			reverse_num = reverse_num | ((uint64_t)1<<(63-i));
	}
	return reverse_num;
}
