#include <Arduino.h>
#include <ArduinoJson.h>
#include <DNSServer.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <TFT_eSPI.h>
#include <WiFi.h>
#include <WebServer.h>

#include "AudioFileSourceBuffer.h"
#include "AudioFileSourceICYStream.h"
#include "AudioGeneratorMP3.h"
#include "AudioOutputI2S.h"
#include "driver/i2s.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "voice_config.h"

#define I2S_SPK_PORT I2S_NUM_1

// Kept at the existing wiring; the internet-radio firmware does not sample the mic.
#define MIC_WS  4
#define MIC_SCK 5
#define MIC_SD  6

#define SPK_DIN  1
#define SPK_BCLK 2
#define SPK_LRC  3

#define BUTTON_PLAY_NEXT 13

namespace {

constexpr uint16_t screenWidth = 240;
constexpr uint16_t screenHeight = 320;
constexpr uint16_t colorBackground = 0x0813;
constexpr uint16_t colorPanel = 0x10A3;
constexpr uint16_t colorAccent = 0x07FF;
constexpr uint16_t colorText = 0xFFFF;
constexpr uint16_t colorMuted = 0x9CF3;
constexpr uint16_t colorGreen = 0x47E8;
constexpr uint16_t colorRed = 0xF986;
constexpr uint32_t streamBufferBytes = 80 * 1024;
constexpr uint32_t minimumStartupBufferBytes = 16 * 1024;
constexpr uint32_t stationPageSize = 50;
constexpr uint32_t stationJsonCapacity = 40 * 1024;
constexpr uint32_t startupBufferTimeoutMs = 15000;
constexpr uint8_t maxVolume = 21;
constexpr unsigned long buttonDebounceMs = 35;
constexpr unsigned long buttonDoubleClickMs = 350;
constexpr unsigned long buttonLongPressMs = 700;
constexpr char setupApSsid[] = "FMRadio-Setup";
constexpr char stationDirectoryUrl[] =
	"http://de1.api.radio-browser.info/json/stations/search"
	"?countrycode=IN&codec=MP3&hidebroken=true&order=votes&reverse=true";

struct Station {
	char name[64];
	char url[256];
	char language[96];
	char languageCodes[48];
};

TFT_eSPI tft(screenWidth, screenHeight);
WebServer webServer(80);
DNSServer dnsServer;
Preferences preferences;
Station *stations = nullptr;
size_t stationCount = 0;
size_t stationCapacity = 0;
uint32_t stationMemoryCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
uint8_t *streamBufferMemory = nullptr;
AudioFileSourceICYStream *streamSource = nullptr;
AudioFileSourceBuffer *streamBuffer = nullptr;
AudioGeneratorMP3 *decoder = nullptr;
AudioOutputI2S *speakerOutput = nullptr;

size_t selectedStation = 0;
uint8_t volumeLevel = 10;
bool isPlaying = false;
bool autoReconnect = true;
bool setupApActive = false;
bool webServerStarted = false;
bool dnsServerStarted = false;
String wifiSsid;
String wifiPassword;
String setupApPassword;
String currentTrack;
unsigned long retryAt = 0;
bool playButtonStable = HIGH;
bool playButtonReading = HIGH;
unsigned long playButtonChangedAt = 0;
unsigned long playButtonPressedAt = 0;
unsigned long pendingPlayClickAt = 0;
uint8_t pendingPlayClicks = 0;

const char radioPage[] PROGMEM = R"HTML(
<!doctype html>
<html lang="en">
<head>
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta charset="utf-8">
<title>Indian Wi-Fi Radio</title>
<style>
body{font:16px system-ui,sans-serif;background:#101526;color:#f4f7ff;max-width:620px;margin:20px auto;padding:0 14px}
section{background:#1b2440;border-radius:14px;padding:16px;margin:12px 0}
button,select,input{font:inherit;border-radius:8px;padding:10px;margin:4px;max-width:100%}
button{background:#00c7ca;border:0;color:#06121a;font-weight:700}
select,input{background:#101526;color:#fff;border:1px solid #53627e}
input[type=range]{width:75%}.row{display:flex;flex-wrap:wrap;align-items:center}
#status{color:#55ebc4}small{color:#bdc8dc}
</style>
</head>
<body>
<h2>Indian Wi-Fi Radio</h2>
<section>
<div id="status">Connecting...</div>
<div id="station"></div>
<div class="row">
<button onclick="post('/api/play')">Play / Pause</button>
<button onclick="post('/api/next')">Next station</button>
<button onclick="post('/api/restart')">Restart</button>
</div>
<div class="row">
<button onclick="changeVolume(-1)">Volume -</button>
<input id="volume" type="range" min="0" max="21" value="10" onchange="setVolume(this.value)">
<button onclick="changeVolume(1)">Volume +</button>
</div>
</section>
<section>
<h3>Station list</h3>
<small>Language tags come from Radio Browser; untagged stations appear as unknown.</small>
<label for="languageFilter">Filter by language</label>
<select id="languageFilter" onchange="filterStations()" style="width:100%">
<option value="all">All languages</option>
</select>
<select id="stations" size="8" style="width:100%"></select>
<button onclick="tune()">Play selected station</button>
</section>
<section>
<h3>Wi-Fi setup</h3>
<small>Save network details on the radio. It restarts to connect.</small>
<form onsubmit="saveWifi(event)">
<input id="ssid" name="ssid" maxlength="32" placeholder="Wi-Fi network name" required>
<input id="password" name="password" type="password" maxlength="63" placeholder="Wi-Fi password">
<button type="submit">Save Wi-Fi</button>
</form>
</section>
<script>
async function post(path,data={}){const body=new URLSearchParams(data);const r=await fetch(path,{method:'POST',body});if(!r.ok)alert(await r.text());await refresh()}
const languageNames={hi:'Hindi',hin:'Hindi',hindi:'Hindi',ta:'Tamil',tam:'Tamil',tamil:'Tamil',te:'Telugu',tel:'Telugu',telugu:'Telugu',ml:'Malayalam',mal:'Malayalam',malayalam:'Malayalam',kn:'Kannada',kan:'Kannada',kannada:'Kannada',pa:'Punjabi',pan:'Punjabi',punjabi:'Punjabi',bn:'Bengali',ben:'Bengali',bangla:'Bengali',bengali:'Bengali',gu:'Gujarati',guj:'Gujarati',gujarati:'Gujarati',mr:'Marathi',mar:'Marathi',marathi:'Marathi',or:'Odia',ori:'Odia',odia:'Odia',oriya:'Odia',sa:'Sanskrit',san:'Sanskrit',sanskrit:'Sanskrit',en:'English',eng:'English',english:'English',ur:'Urdu',urd:'Urdu',urdu:'Urdu',as:'Assamese',asm:'Assamese',assamese:'Assamese',ks:'Kashmiri',kas:'Kashmiri',kashmiri:'Kashmiri',kok:'Konkani',konkani:'Konkani',bho:'Bhojpuri',bhojpuri:'Bhojpuri',mai:'Maithili',maithili:'Maithili',ne:'Nepali',nep:'Nepali',nepali:'Nepali',mni:'Manipuri',manipuri:'Manipuri',raj:'Rajasthani',rajasthani:'Rajasthani',es:'Spanish',spa:'Spanish',spanish:'Spanish',de:'German',deu:'German',german:'German',zh:'Chinese',zho:'Chinese',chinese:'Chinese'};
let stationData=[];let stationDataLoaded=false;let currentStation=0;
function stationLanguages(station){const tags=[...(station.languagecodes||'').split(','),...(station.language||'').split(',')];const names=[...new Set(tags.map(tag=>languageNames[tag.trim().toLowerCase()]).filter(Boolean))];return names.length?names:['Unknown / not listed']}
function filterStations(){const filter=document.getElementById('languageFilter').value;const select=document.getElementById('stations');const previous=select.value;select.replaceChildren();stationData.forEach((station,id)=>{const languages=stationLanguages(station);if(filter!=='all'&&!languages.includes(filter))return;const option=document.createElement('option');option.value=id;option.textContent=(id+1)+'. '+station.name+' - '+languages.join(', ');select.append(option)});if([...select.options].some(option=>Number(option.value)===currentStation))select.value=String(currentStation);else if([...select.options].some(option=>option.value===previous))select.value=previous;else select.selectedIndex=0}
async function refresh(){try{const s=await(await fetch('/api/state')).json();document.getElementById('status').textContent=(s.playing?'Playing':'Stopped')+' | '+s.mode+' | volume '+s.volume+'/21 | '+s.ip;document.getElementById('station').textContent=s.station||'No station';document.getElementById('volume').value=s.volume;currentStation=s.selected;const select=document.getElementById('stations');if(document.activeElement!==select&&[...select.options].some(option=>Number(option.value)===s.selected))select.value=String(s.selected)}catch(e){document.getElementById('status').textContent='Radio is not reachable'}}
async function loadStations(){if(stationDataLoaded)return;const r=await fetch('/api/stations');const d=await r.json();if(!d.stations.length)return;stationData=d.stations;stationDataLoaded=true;const languages=[...new Set(stationData.flatMap(stationLanguages))].sort();const filter=document.getElementById('languageFilter');languages.forEach(language=>{const option=document.createElement('option');option.value=language;option.textContent=language;filter.append(option)});filterStations()}
function tune(){post('/api/select',{id:document.getElementById('stations').value})}
function setVolume(value){post('/api/volume',{value})}
function changeVolume(delta){const v=document.getElementById('volume');v.value=Math.max(0,Math.min(21,Number(v.value)+delta));setVolume(v.value)}
function saveWifi(event){event.preventDefault();post('/api/wifi',{ssid:document.getElementById('ssid').value,password:document.getElementById('password').value})}
loadStations();refresh();setInterval(refresh,3000);setInterval(loadStations,15000)
</script>
</body>
</html>
)HTML";

void drawCentered(const String &text, int y, uint8_t font, uint16_t color);
void setupWebServer();

void drawWifiSetupUi() {
	tft.fillScreen(colorBackground);
	drawCentered("WI-FI SETUP", 24, 4, colorAccent);
	drawCentered("Connect phone to:", 76, 2, colorText);
	drawCentered(setupApSsid, 103, 2, colorAccent);
	drawCentered("Password:", 143, 2, colorText);
	drawCentered(setupApPassword, 170, 2, colorAccent);
	drawCentered("Open in browser:", 214, 2, colorText);
	drawCentered("http://192.168.4.1", 244, 2, colorAccent);
	drawCentered("Enter your Wi-Fi details", 290, 1, colorMuted);
}

void drawCentered(const String &text, int y, uint8_t font, uint16_t color) {
	tft.setTextFont(font);
	tft.setTextColor(color, colorBackground);
	tft.drawCentreString(text, screenWidth / 2, y, font);
}

void drawRadioUi(const char *status, bool statusIsError = false) {
	tft.fillScreen(colorBackground);
	tft.fillRoundRect(12, 12, 216, 39, 10, colorPanel);
	tft.setTextFont(2);
	tft.setTextColor(colorAccent, colorPanel);
	tft.drawCentreString("INDIAN INTERNET RADIO", screenWidth / 2, 24, 2);
	if (WiFi.status() == WL_CONNECTED) {
		drawCentered(WiFi.localIP().toString(), 52, 1, colorMuted);
	}

	tft.drawRoundRect(12, 66, 216, 143, 14, colorAccent);
	tft.fillCircle(screenWidth / 2, 111, 29, colorPanel);
	tft.fillTriangle(112, 96, 112, 126, 137, 111, colorAccent);

	if (stationCount > 0) {
		const Station &station = stations[selectedStation];
		String visibleName = station.name;
		if (visibleName.length() > 19) {
			visibleName = visibleName.substring(0, 16) + "...";
		}
		drawCentered(visibleName, 151, 2, colorText);
	} else {
		drawCentered("INDIAN RADIO", 151, 2, colorText);
	}
	drawCentered("MP3 INTERNET STATION", 184, 2, colorMuted);
	if (currentTrack.length() > 0) {
		const String visibleTrack = currentTrack.length() > 36
			? currentTrack.substring(0, 33) + "..."
			: currentTrack;
		drawCentered(visibleTrack, 207, 1, colorMuted);
	}

	tft.fillRoundRect(24, 226, 192, 34, 9, colorPanel);
	tft.setTextFont(2);
	tft.setTextColor(
		statusIsError ? colorRed : colorGreen,
		colorPanel
	);
	tft.drawCentreString(status, screenWidth / 2, 235, 2);

	tft.setTextFont(2);
	tft.setTextColor(colorMuted, colorBackground);
	tft.drawCentreString(
		String("VOLUME  ") + String(volumeLevel) + "/" + String(maxVolume),
		screenWidth / 2,
		276,
		2
	);
	tft.setTextFont(1);
	String stationPosition = stationCount > 0
		? String(selectedStation + 1) + "/" + String(stationCount)
		: String("NO STATIONS");
	tft.drawCentreString(stationPosition + "  N: NEXT", screenWidth / 2, 297, 1);
	tft.drawCentreString("13:PLAY/2X NEXT  VOL: WEB", screenWidth / 2, 309, 1);
}

void stopPlayback() {
	if (decoder != nullptr) {
		if (decoder->isRunning()) {
			decoder->stop();
		}
		delete decoder;
		decoder = nullptr;
	}

	delete streamBuffer;
	streamBuffer = nullptr;
	if (streamBufferMemory != nullptr) {
		heap_caps_free(streamBufferMemory);
		streamBufferMemory = nullptr;
	}
	delete streamSource;
	streamSource = nullptr;
	delete speakerOutput;
	speakerOutput = nullptr;
	isPlaying = false;
}

bool reserveStationCapacity(size_t required) {
	if (required <= stationCapacity) {
		return true;
	}

	size_t newCapacity = stationCapacity == 0 ? 16 : stationCapacity * 2;
	while (newCapacity < required) {
		newCapacity *= 2;
	}

	const size_t bytes = newCapacity * sizeof(Station);
	Station *resized = stations == nullptr
		? static_cast<Station *>(heap_caps_malloc(bytes, stationMemoryCaps))
		: static_cast<Station *>(
			heap_caps_realloc(stations, bytes, stationMemoryCaps)
		);
	if (resized == nullptr && stations == nullptr) {
		stationMemoryCaps = MALLOC_CAP_8BIT;
		resized = static_cast<Station *>(heap_caps_malloc(bytes, stationMemoryCaps));
	}
	if (resized == nullptr) {
		Serial.printf(
			"Could not allocate room for %u Indian stations.\n",
			static_cast<unsigned int>(newCapacity)
		);
		return false;
	}

	stations = resized;
	stationCapacity = newCapacity;
	return true;
}

void clearStations() {
	if (stations != nullptr) {
		heap_caps_free(stations);
		stations = nullptr;
	}
	stationCount = 0;
	stationCapacity = 0;
}

bool addStation(
	const char *name,
	const char *url,
	const char *language,
	const char *languageCodes
) {
	if (name == nullptr || url == nullptr ||
		strncmp(url, "http://", 7) != 0 ||
		strlen(name) >= sizeof(Station::name) ||
		strlen(url) >= sizeof(Station::url)) {
		return true;
	}

	if (!reserveStationCapacity(stationCount + 1)) {
		return false;
	}

	Station &station = stations[stationCount++];
	strlcpy(station.name, name, sizeof(station.name));
	strlcpy(station.url, url, sizeof(station.url));
	strlcpy(station.language, language == nullptr ? "" : language, sizeof(station.language));
	strlcpy(
		station.languageCodes,
		languageCodes == nullptr ? "" : languageCodes,
		sizeof(station.languageCodes)
	);
	return true;
}

bool loadIndiaStations() {
	clearStations();
	drawRadioUi("LOADING INDIA STATIONS");

	StaticJsonDocument<384> filter;
	filter[0]["name"] = true;
	filter[0]["url_resolved"] = true;
	filter[0]["codec"] = true;
	filter[0]["hls"] = true;
	filter[0]["language"] = true;
	filter[0]["languagecodes"] = true;
	if (filter.overflowed()) {
		Serial.println("Station directory JSON filter is too small.");
		return false;
	}

	for (uint32_t offset = 0;; offset += stationPageSize) {
		WiFiClient client;
		HTTPClient http;
		http.setConnectTimeout(5000);
		http.setTimeout(10000);
		http.setUserAgent("ESP32InternetRadio/1.1 contact=radio");

		String url = String(stationDirectoryUrl) +
			"&limit=" + String(stationPageSize) +
			"&offset=" + String(offset);
		if (!http.begin(client, url)) {
			Serial.println("Could not start the Indian station directory request.");
			http.end();
			break;
		}

		const int responseCode = http.GET();
		if (responseCode != HTTP_CODE_OK) {
			Serial.printf("Station directory returned HTTP %d.\n", responseCode);
			http.end();
			break;
		}
		Serial.printf(
			"Station directory page %u: HTTP %d, %d bytes.\n",
			static_cast<unsigned int>(offset / stationPageSize + 1),
			responseCode,
			http.getSize()
		);
		const String responseBody = http.getString();
		if (responseBody.isEmpty()) {
			Serial.println("Station directory response body is empty.");
			http.end();
			break;
		}

		DynamicJsonDocument document(stationJsonCapacity);
		const DeserializationError parseError = deserializeJson(
			document,
			responseBody,
			DeserializationOption::Filter(filter)
		);
		http.end();
		if (parseError) {
			Serial.printf(
				"Could not read station directory page: %s\n",
				parseError.c_str()
			);
			break;
		}

		if (!document.is<JsonArray>()) {
			Serial.println("Station directory response is not a JSON array.");
			serializeJson(document, Serial);
			Serial.println();
			break;
		}

		JsonArray records = document.as<JsonArray>();
		const size_t recordsRead = records.size();
		Serial.printf(
			"Parsed %u station records (JSON memory %u bytes).\n",
			static_cast<unsigned int>(recordsRead),
			static_cast<unsigned int>(document.memoryUsage())
		);
		for (JsonObject record : records) {
			const char *name = record["name"] | "";
			const char *streamUrl = record["url_resolved"] | "";
			const char *codec = record["codec"] | "";
			const bool isHls = record["hls"] | false;
			const char *language = record["language"] | "";
			const char *languageCodes = record["languagecodes"] | "";

			if (strcmp(codec, "MP3") != 0 || isHls) {
				continue;
			}
			if (!addStation(name, streamUrl, language, languageCodes)) {
				return false;
			}
		}

		Serial.printf(
			"Read %u station directory records; found %u HTTP MP3 streams.\n",
			static_cast<unsigned int>(offset + recordsRead),
			static_cast<unsigned int>(stationCount)
		);
		if (recordsRead < stationPageSize) {
			break;
		}
	}

	selectedStation = 0;
	if (stationCount == 0) {
		Serial.println("No compatible Indian HTTP MP3 stations were found.");
		return false;
	}

	Serial.printf(
		"Loaded %u Indian MP3 internet stations.\n",
		static_cast<unsigned int>(stationCount)
	);
	return true;
}

void loadWifiCredentials() {
	if (!preferences.begin("fmradio", false)) {
		Serial.println("Could not open Wi-Fi settings; using configured defaults.");
		wifiSsid = ROBOT_WIFI_SSID;
		wifiPassword = ROBOT_WIFI_PASSWORD;
		return;
	}
	const bool configured = preferences.getBool("configured", false);
	wifiSsid = configured
		? preferences.getString("ssid", "")
		: String(ROBOT_WIFI_SSID);
	wifiPassword = configured
		? preferences.getString("password", "")
		: String(ROBOT_WIFI_PASSWORD);
	preferences.end();
}

void startSetupAP() {
	if (setupApActive) {
		return;
	}

	static const char passwordAlphabet[] =
		"ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
	setupApPassword = "";
	for (size_t i = 0; i < 10; i++) {
		setupApPassword += passwordAlphabet[
			esp_random() % (sizeof(passwordAlphabet) - 1)
		];
	}

	WiFi.mode(WIFI_AP_STA);
	if (!WiFi.softAP(setupApSsid, setupApPassword.c_str())) {
		Serial.println("Could not start the Wi-Fi setup hotspot.");
		drawRadioUi("SETUP HOTSPOT FAILED", true);
		return;
	}

	setupApActive = true;
	dnsServer.start(53, "*", WiFi.softAPIP());
	dnsServerStarted = true;
	setupWebServer();
	Serial.println("Wi-Fi setup hotspot is ready.");
	Serial.println("Use the password shown on the radio display.");
	Serial.println("Setup page: http://192.168.4.1");
	drawWifiSetupUi();
}

bool connectWifi() {
	if (WiFi.status() == WL_CONNECTED) {
		return true;
	}
	if (setupApActive) {
		return false;
	}
	if (wifiSsid.isEmpty()) {
		startSetupAP();
		return false;
	}

	drawRadioUi("CONNECTING TO WI-FI");
	WiFi.mode(WIFI_STA);
	WiFi.setSleep(false);
	WiFi.begin(wifiSsid.c_str(), wifiPassword.c_str());

	const unsigned long deadline = millis() + 20000;
	while (WiFi.status() != WL_CONNECTED && millis() < deadline) {
		delay(100);
	}

	if (WiFi.status() != WL_CONNECTED) {
		Serial.println("Wi-Fi connection failed; starting setup hotspot.");
		startSetupAP();
		return false;
	}

	setupApActive = false;
	if (dnsServerStarted) {
		dnsServer.stop();
		dnsServerStarted = false;
	}
	setupWebServer();
	Serial.print("Wi-Fi connected: ");
	Serial.println(WiFi.localIP());
	return true;
}

void onStreamMetadata(
	void *,
	const char *type,
	bool,
	const char *value
) {
	if (type == nullptr || value == nullptr) {
		return;
	}

	if (strcmp(type, "StreamTitle") == 0 || strcmp(type, "TITLE") == 0) {
		currentTrack = value;
		Serial.print("Now playing: ");
		Serial.println(currentTrack);
	}
}

bool startStation() {
	stopPlayback();

	if (stationCount == 0) {
		drawRadioUi("NO STATIONS - PRESS R", true);
		return false;
	}

	if (!connectWifi()) {
		if (!setupApActive) {
			drawRadioUi("WI-FI UNAVAILABLE", true);
		}
		retryAt = millis() + 10000;
		return false;
	}

	currentTrack = "";
	drawRadioUi("CONNECTING TO STREAM");
	Serial.print("Opening ");
	Serial.println(stations[selectedStation].url);

	streamSource = new AudioFileSourceICYStream(stations[selectedStation].url);
	if (streamSource == nullptr || !streamSource->isOpen()) {
		stopPlayback();
		Serial.println("Could not open the radio stream.");
		selectedStation = (selectedStation + 1) % stationCount;
		drawRadioUi("TRYING NEXT STATION", true);
		retryAt = millis() + 1000;
		return false;
	}
	streamSource->RegisterMetadataCB(onStreamMetadata, nullptr);

	streamBufferMemory = static_cast<uint8_t *>(
		heap_caps_malloc(
			streamBufferBytes,
			MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
		)
	);
	if (streamBufferMemory == nullptr) {
		streamBufferMemory = static_cast<uint8_t *>(
			heap_caps_malloc(streamBufferBytes, MALLOC_CAP_8BIT)
		);
	}
	if (streamBufferMemory == nullptr) {
		stopPlayback();
		drawRadioUi("BUFFER MEMORY ERROR", true);
		retryAt = millis() + 10000;
		Serial.println("Could not allocate the radio startup buffer.");
		return false;
	}

	streamBuffer = new AudioFileSourceBuffer(
		streamSource,
		streamBufferMemory,
		streamBufferBytes
	);
	speakerOutput = new AudioOutputI2S(I2S_SPK_PORT);
	if (speakerOutput == nullptr ||
		!speakerOutput->SetPinout(SPK_BCLK, SPK_LRC, SPK_DIN)) {
		stopPlayback();
		drawRadioUi("SPEAKER SETUP FAILED", true);
		retryAt = millis() + 10000;
		Serial.println("Could not configure I2S speaker output.");
		return false;
	}
	speakerOutput->SetGain(
		static_cast<float>(volumeLevel) / static_cast<float>(maxVolume)
	);

	Serial.println("Buffering radio stream before enabling speaker output.");
	const unsigned long bufferDeadline = millis() + startupBufferTimeoutMs;
	unsigned long lastBufferStatusAt = 0;
	while (streamBuffer->getFillLevel() < streamBufferBytes &&
		millis() < bufferDeadline &&
		WiFi.status() == WL_CONNECTED) {
		if (!streamBuffer->loop()) {
			break;
		}
		const unsigned long now = millis();
		if (now - lastBufferStatusAt >= 1000) {
			lastBufferStatusAt = now;
			const unsigned int percent = static_cast<unsigned int>(
				streamBuffer->getFillLevel() * 100 / streamBufferBytes
			);
			Serial.printf("Radio startup buffer: %u%%\n", percent);
			drawRadioUi(
				(String("BUFFERING ") + String(percent) + "%").c_str()
			);
		}
		delay(5);
	}

	if (streamBuffer->getFillLevel() < minimumStartupBufferBytes) {
		stopPlayback();
		Serial.println("Not enough audio arrived to start smooth playback.");
		selectedStation = (selectedStation + 1) % stationCount;
		drawRadioUi("TRYING NEXT STATION", true);
		retryAt = millis() + 1000;
		return false;
	}

	decoder = new AudioGeneratorMP3();
	if (decoder == nullptr) {
		stopPlayback();
		drawRadioUi("AUDIO MEMORY ERROR", true);
		retryAt = millis() + 10000;
		Serial.println("Could not allocate the MP3 decoder.");
		return false;
	}

	drawRadioUi("ON AIR");
	if (!decoder->begin(streamBuffer, speakerOutput)) {
		stopPlayback();
		Serial.println("Could not start MP3 playback.");
		selectedStation = (selectedStation + 1) % stationCount;
		drawRadioUi("TRYING NEXT STATION", true);
		retryAt = millis() + 1000;
		return false;
	}

	isPlaying = true;
	autoReconnect = true;
	Serial.print("Playing ");
	Serial.println(stations[selectedStation].name);
	return true;
}

void selectStation(size_t stationIndex) {
	if (stationCount == 0) {
		drawRadioUi("STATIONS NOT LOADED", true);
		return;
	}

	selectedStation = stationIndex % stationCount;
	autoReconnect = true;
	retryAt = 0;
	startStation();
}

void setVolumeLevel(uint8_t level) {
	volumeLevel = min(level, maxVolume);
	if (speakerOutput != nullptr) {
		speakerOutput->SetGain(
			static_cast<float>(volumeLevel) / static_cast<float>(maxVolume)
		);
	}
	if (!isPlaying) {
		drawRadioUi("PAUSED");
	}
}

void changeVolume(int adjustment) {
	const int newLevel = constrain(
		static_cast<int>(volumeLevel) + adjustment,
		0,
		static_cast<int>(maxVolume)
	);
	setVolumeLevel(static_cast<uint8_t>(newLevel));
	Serial.printf("Volume: %u/%u\n", volumeLevel, maxVolume);
}

void togglePlayback() {
	if (isPlaying) {
		stopPlayback();
		autoReconnect = false;
		drawRadioUi("PAUSED");
		Serial.println("Radio paused.");
	} else {
		autoReconnect = true;
		retryAt = 0;
		startStation();
	}
}

void sendApiError(int statusCode, const char *message) {
	webServer.send(statusCode, "text/plain", message);
}

bool parseBoundedInteger(
	const String &value,
	unsigned long maximum,
	unsigned long &parsed
) {
	if (value.isEmpty()) {
		return false;
	}
	parsed = 0;
	for (size_t i = 0; i < value.length(); i++) {
		const char digit = value[i];
		if (digit < '0' || digit > '9') {
			return false;
		}
		const unsigned long numericDigit = static_cast<unsigned long>(digit - '0');
		if (numericDigit > maximum ||
			parsed > (maximum - numericDigit) / 10) {
			return false;
		}
		parsed = parsed * 10 + numericDigit;
	}
	return true;
}

void handleApiState() {
	DynamicJsonDocument document(384);
	document["playing"] = isPlaying;
	document["volume"] = volumeLevel;
	document["station"] = stationCount > 0
		? stations[selectedStation].name
		: "";
	document["selected"] = selectedStation;
	document["mode"] = setupApActive
		? "setup"
		: WiFi.status() == WL_CONNECTED ? "wifi" : "offline";
	document["ip"] = setupApActive
		? WiFi.softAPIP().toString()
		: WiFi.status() == WL_CONNECTED
			? WiFi.localIP().toString()
			: "";
	String response;
	serializeJson(document, response);
	webServer.send(200, "application/json", response);
}

void handleApiStations() {
	const size_t capacity = JSON_OBJECT_SIZE(2) +
		JSON_ARRAY_SIZE(stationCount) +
		stationCount * (
			JSON_OBJECT_SIZE(3) +
			JSON_STRING_SIZE(sizeof(Station::name) - 1) +
			JSON_STRING_SIZE(sizeof(Station::language) - 1) +
			JSON_STRING_SIZE(sizeof(Station::languageCodes) - 1)
		);
	DynamicJsonDocument document(capacity);
	JsonArray stationData = document.createNestedArray("stations");
	for (size_t i = 0; i < stationCount; i++) {
		JsonObject station = stationData.createNestedObject();
		station["name"] = stations[i].name;
		station["language"] = stations[i].language;
		station["languagecodes"] = stations[i].languageCodes;
	}
	document["selected"] = selectedStation;
	String response;
	serializeJson(document, response);
	webServer.send(200, "application/json", response);
}

void handleApiPlay() {
	webServer.send(200, "text/plain", "Playback toggled");
	togglePlayback();
}

void handleApiNext() {
	if (stationCount == 0) {
		sendApiError(503, "Station directory is not loaded");
		return;
	}
	webServer.send(200, "text/plain", "Changing station");
	selectStation(selectedStation + 1);
}

void handleApiSelect() {
	if (!webServer.hasArg("id")) {
		sendApiError(400, "Missing station id");
		return;
	}
	unsigned long stationIndex = 0;
	if (stationCount == 0 ||
		!parseBoundedInteger(
			webServer.arg("id"),
			stationCount - 1,
			stationIndex
		)) {
		sendApiError(400, "Invalid station id");
		return;
	}
	webServer.send(200, "text/plain", "Changing station");
	selectStation(static_cast<size_t>(stationIndex));
}

void handleApiVolume() {
	if (!webServer.hasArg("value")) {
		sendApiError(400, "Missing volume");
		return;
	}
	unsigned long requestedLevel = 0;
	if (!parseBoundedInteger(webServer.arg("value"), maxVolume, requestedLevel)) {
		sendApiError(400, "Volume must be between 0 and 21");
		return;
	}
	setVolumeLevel(static_cast<uint8_t>(requestedLevel));
	webServer.send(200, "text/plain", "Volume updated");
}

void handleApiWifi() {
	if (!webServer.hasArg("ssid")) {
		sendApiError(400, "Missing Wi-Fi network name");
		return;
	}
	const String requestedSsid = webServer.arg("ssid");
	const String requestedPassword = webServer.arg("password");
	if (requestedSsid.isEmpty() || requestedSsid.length() > 32 ||
		requestedPassword.length() > 63) {
		sendApiError(400, "Invalid Wi-Fi credentials");
		return;
	}

	preferences.begin("fmradio", false);
	const bool configDisabled = preferences.putBool("configured", false) > 0;
	const bool ssidSaved = preferences.putString("ssid", requestedSsid) > 0;
	const bool passwordSaved = requestedPassword.isEmpty()
		? (preferences.remove("password"), true)
		: preferences.putString("password", requestedPassword) > 0;
	const bool configurationSaved =
		configDisabled && ssidSaved && passwordSaved &&
		preferences.putBool("configured", true) > 0;
	preferences.end();
	if (!ssidSaved || !passwordSaved || !configurationSaved) {
		sendApiError(500, "Could not save Wi-Fi credentials");
		return;
	}

	webServer.send(200, "text/plain", "Wi-Fi saved. Restarting radio...");
	delay(500);
	ESP.restart();
}

void handleApiRestart() {
	webServer.send(200, "text/plain", "Restarting radio...");
	delay(300);
	ESP.restart();
}

void setupWebServer() {
	if (webServerStarted) {
		return;
	}
	webServer.on("/", HTTP_GET, []() {
		webServer.send_P(200, "text/html", radioPage);
	});
	webServer.on("/api/state", HTTP_GET, handleApiState);
	webServer.on("/api/stations", HTTP_GET, handleApiStations);
	webServer.on("/api/play", HTTP_POST, handleApiPlay);
	webServer.on("/api/next", HTTP_POST, handleApiNext);
	webServer.on("/api/select", HTTP_POST, handleApiSelect);
	webServer.on("/api/volume", HTTP_POST, handleApiVolume);
	webServer.on("/api/wifi", HTTP_POST, handleApiWifi);
	webServer.on("/api/restart", HTTP_POST, handleApiRestart);
	webServer.onNotFound([]() {
		if (webServer.method() == HTTP_GET) {
			webServer.sendHeader("Location", "/", true);
			webServer.send(302, "text/plain", "");
			return;
		}
		sendApiError(404, "Not found");
	});
	webServer.begin();
	webServerStarted = true;
	Serial.println("Radio control page ready.");
}

void updatePlayButton(unsigned long now) {
	const bool reading = digitalRead(BUTTON_PLAY_NEXT);
	if (reading != playButtonReading) {
		playButtonReading = reading;
		playButtonChangedAt = now;
	}
	if (playButtonReading != playButtonStable &&
		now - playButtonChangedAt >= buttonDebounceMs) {
		playButtonStable = playButtonReading;
		playButtonChangedAt = now;
		if (playButtonStable == LOW) {
			playButtonPressedAt = now;
			return;
		}

		if (now - playButtonPressedAt < buttonLongPressMs) {
			pendingPlayClicks++;
			if (pendingPlayClicks >= 2) {
				pendingPlayClicks = 0;
				selectStation(selectedStation + 1);
			} else {
				pendingPlayClickAt = now;
			}
		}
	}

	if (pendingPlayClicks == 1 &&
		now - pendingPlayClickAt >= buttonDoubleClickMs) {
		pendingPlayClicks = 0;
		togglePlayback();
	}
}

void handleSerialCommand(char command) {
	switch (command) {
		case 'n':
		case 'N':
			selectStation(selectedStation + 1);
			break;

		case '1':
		case '2':
		case '3':
			selectStation(static_cast<size_t>(command - '1'));
			break;

		case 'p':
		case 'P':
			togglePlayback();
			break;

		case 's':
		case 'S':
			stopPlayback();
			autoReconnect = false;
			drawRadioUi("STOPPED");
			Serial.println("Radio stopped.");
			break;

		case '+':
			changeVolume(1);
			break;

		case '-':
			changeVolume(-1);
			break;

		case 'r':
		case 'R':
			autoReconnect = true;
			retryAt = 0;
			if (WiFi.status() == WL_CONNECTED && stationCount == 0) {
				if (loadIndiaStations()) {
					startStation();
				} else {
					drawRadioUi("DIRECTORY UNAVAILABLE", true);
					retryAt = millis() + 10000;
				}
			} else {
				startStation();
			}
			break;

		default:
			break;
	}
}

void printControls() {
	Serial.println("Radio controls:");
	Serial.println("  N         = next Indian station");
	Serial.println("  P         = pause or resume");
	Serial.println("  S         = stop");
	Serial.println("  + / -     = volume");
	Serial.println("  R         = reconnect");
	Serial.println("Indian stations are loaded from Radio Browser.");
}

} // namespace

void setup() {
	Serial.begin(115200);
	delay(300);

	tft.begin();
	tft.setRotation(2);
	pinMode(BUTTON_PLAY_NEXT, INPUT_PULLUP);
	drawRadioUi("STARTING");

	Serial.println();
	Serial.println("ESP32 Wi-Fi Internet Radio");
	printControls();

	loadWifiCredentials();
	if (connectWifi() && loadIndiaStations()) {
		startStation();
	} else {
		if (!setupApActive) {
			drawRadioUi(
				WiFi.status() == WL_CONNECTED
					? "DIRECTORY UNAVAILABLE"
					: "WI-FI UNAVAILABLE",
				true
			);
		}
		autoReconnect = !setupApActive;
		retryAt = millis() + 10000;
	}
}

void loop() {
	if (dnsServerStarted) {
		dnsServer.processNextRequest();
	}
	if (webServerStarted) {
		webServer.handleClient();
	}
	const unsigned long now = millis();
	updatePlayButton(now);

	while (Serial.available() > 0) {
		const char command = static_cast<char>(Serial.read());
		if (command != '\r' && command != '\n') {
			handleSerialCommand(command);
		}
	}

	if (isPlaying && decoder != nullptr && !decoder->loop()) {
		stopPlayback();
		Serial.println("Radio stream ended; reconnecting shortly.");
		if (autoReconnect) {
			drawRadioUi("RECONNECTING");
			retryAt = millis() + 5000;
		} else {
			drawRadioUi("STOPPED");
		}
	}

	if (!setupApActive && !isPlaying && autoReconnect && millis() >= retryAt) {
		if (WiFi.status() != WL_CONNECTED) {
			if (connectWifi()) {
				if (stationCount == 0) {
					if (loadIndiaStations()) {
						startStation();
					} else {
						drawRadioUi("DIRECTORY UNAVAILABLE", true);
						retryAt = millis() + 10000;
					}
				} else {
					startStation();
				}
			} else {
				if (!setupApActive) {
					drawRadioUi("WI-FI UNAVAILABLE", true);
				}
				retryAt = millis() + 10000;
			}
		} else if (stationCount == 0) {
			if (loadIndiaStations()) {
				startStation();
			} else {
				drawRadioUi("DIRECTORY UNAVAILABLE", true);
				retryAt = millis() + 10000;
			}
		} else {
			startStation();
		}
	}

	delay(1);
}
