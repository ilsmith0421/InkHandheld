/*
  InkHandheld.ino
  Ink Handheld v0.6 firmware for a Seeed Studio XIAO ESP32S3 Sense + 3.7" e-paper + analog joystick.

  ASSUMPTIONS
  -----------
  1) Board: Seeed Studio XIAO ESP32S3 Sense.
  2) Display UI target: 3.7" black/white 416x240 in landscape.
     The default driver below is GxEPD2_370_GDEY037T03 (GDEY037T03, UC8253).
     Another common 416x240 panel is GDEW0371W7, which uses GxEPD2_371. If the model
     printed on your panel is GDEW0371W7, change the two display class names below.
  3) Your display connector has CS, SDA/DIN, VCC, BUSY, D/C, SCL/CLK, GND and NO reset pin.
     Therefore EPD_RST is set to -1. If your board actually has RST, wire it to D5 and change
     EPD_RST below to D5 for more reliable wake/re-init behavior.
  4) The XIAO Sense microSD expansion board is optional. If present, it shares the SPI bus and
     uses GPIO21 as SD chip-select. If it fails to mount, firmware falls back to LittleFS.

  REQUIRED ARDUINO LIBRARIES
  --------------------------
  - GxEPD2 by Jean-Marc Zingg
  - Adafruit GFX Library
  - ESP32 board package (WiFi, WebServer, DNSServer, LittleFS, SD, esp_camera are included)

  IMPORTANT ELECTRICAL NOTE
  -------------------------
  Power the joystick module from 3V3, NOT 5V. Generic joystick modules usually work fine at
  3.3V and then VRx/VRy remain safe for the ESP32-S3 ADC inputs.
*/

#include <Arduino.h>
#include <SPI.h>
#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include <SD.h>
#include <FS.h>
#include <GxEPD2_BW.h>
#include "esp_camera.h"
#include "img_converters.h"
#include "esp_sleep.h"
#include "driver/rtc_io.h"
#include <time.h>
#include <sys/time.h>

// -----------------------------------------------------------------------------
// PIN MAP
// -----------------------------------------------------------------------------
// Joystick
static const int JOY_X  = D0;   // XIAO D0 = GPIO1, ADC
static const int JOY_Y  = D1;   // XIAO D1 = GPIO2, ADC
static const int JOY_SW = D2;   // XIAO D2 = GPIO3, active LOW, deep-sleep wake

// Battery monitor. The original XIAO ESP32S3 Sense does not expose a dedicated
// battery gauge ADC, so use an external 100k/100k divider:
// BAT+ -> 100k -> D4 -> 100k -> GND. This halves the LiPo voltage for the ADC.
static const int BATTERY_ADC = D4; // XIAO D4 = GPIO5, ADC
static const float BATTERY_DIVIDER_RATIO = 2.0f;

// E-paper SPI bus
static const int EPD_CS   = D3;  // GPIO4
static const int EPD_DC   = D6;  // GPIO43
static const int EPD_BUSY = D7;  // GPIO44
static const int EPD_SCK  = D8;  // GPIO7, hardware SPI SCK
static const int EPD_MISO = D9;  // GPIO8, used by SD only
static const int EPD_MOSI = D10; // GPIO9, hardware SPI MOSI, display SDA/DIN
static const int EPD_RST  = -1;  // No reset pin on the connector you described
// If your display actually has RST, use: static const int EPD_RST = D5;

// Optional XIAO ESP32S3 Sense expansion board microSD CS.
static const int SD_CS = 21;

// XIAO ESP32S3 Sense camera connector pins.
static const int CAM_XCLK  = 10;
static const int CAM_SIOD  = 40;
static const int CAM_SIOC  = 39;
static const int CAM_Y9    = 48;
static const int CAM_Y8    = 11;
static const int CAM_Y7    = 12;
static const int CAM_Y6    = 14;
static const int CAM_Y5    = 16;
static const int CAM_Y4    = 18;
static const int CAM_Y3    = 17;
static const int CAM_Y2    = 15;
static const int CAM_VSYNC = 38;
static const int CAM_HREF  = 47;
static const int CAM_PCLK  = 13;

// -----------------------------------------------------------------------------
// DISPLAY
// -----------------------------------------------------------------------------
// 3.7" 240x416 native panel, shown landscape as 416x240.
// Default: Good Display GDEY037T03 / UC8253.
// If your panel is GDEW0371W7 / UC8171 instead, use GxEPD2_371 in both places.
GxEPD2_BW<GxEPD2_370_GDEY037T03, GxEPD2_370_GDEY037T03::HEIGHT> display(
  GxEPD2_370_GDEY037T03(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY)
);

// -----------------------------------------------------------------------------
// STORAGE
// -----------------------------------------------------------------------------
fs::FS* storageFS = &LittleFS;
bool sdMounted = false;

// -----------------------------------------------------------------------------
// WIFI SYNC SERVER
// -----------------------------------------------------------------------------
WebServer server(80);
DNSServer dnsServer;
File uploadFile;
bool syncModeActive = false;
bool syncExitRequested = false;
bool statusRefreshRequested = false;
String syncSSID;
const char* SYNC_PASSWORD = "inkdevice";

// -----------------------------------------------------------------------------
// APP MODEL
// -----------------------------------------------------------------------------
enum Screen {
  SCREEN_HOME,
  SCREEN_GOALS,
  SCREEN_READER_LIST,
  SCREEN_READER_PAGE,
  SCREEN_READER_TOOLS,
  SCREEN_READER_BOOKMARKS,
  SCREEN_BIBLE_LOOKUP,
  SCREEN_WORKOUT_HUB,
  SCREEN_WORKOUT_CATEGORY,
  SCREEN_WORKOUT_EXERCISES,
  SCREEN_WORKOUT_COMPLETE,
  SCREEN_WORKOUT_LOG,
  SCREEN_WORKOUT_ROUTINE_EDIT,
  SCREEN_WORKOUT_HISTORY,
  SCREEN_PHOTO_HUB,
  SCREEN_CAMERA,
  SCREEN_GALLERY,
  SCREEN_PHOTO_VIEW,
  SCREEN_NOTIFICATIONS,
  SCREEN_SYNC,
  SCREEN_SETTINGS,
  SCREEN_ABOUT,
  SCREEN_SERVER,
  SCREEN_SERVER_ASK,
  SCREEN_SERVER_ANSWER
};

enum InputEvent {
  INPUT_NONE,
  INPUT_UP,
  INPUT_DOWN,
  INPUT_LEFT,
  INPUT_RIGHT,
  INPUT_SELECT,
  INPUT_LONG_PRESS
};

Screen currentScreen = SCREEN_HOME;
int selectedIndex = 0;
int fullRefreshCountdown = 0;

const char* homeItems[] = {
  "Today",
  "Reader",
  "Workout",
  "Photos",
  "Server",
  "Notifications",
  "Sync",
  "Settings"
};
const int HOME_COUNT = sizeof(homeItems) / sizeof(homeItems[0]);

struct Goal {
  String text;
  bool done;
};
Goal goals[16];
int goalCount = 0;

String notifications[8];
int notificationCount = 0;

// Persistent top status bar.
int batteryPercent = 100;
float batteryVoltage = 4.20f;
unsigned long lastBatteryReadAt = 0;
bool phoneConnected = false;
bool lastPhoneConnected = false;
unsigned long lastPhoneCheckAt = 0;
int timezoneOffsetMinutes = 0; // JavaScript Date.getTimezoneOffset(): UTC - local

// The selected gallery image remains visible while the ESP32 is in deep sleep.
String screensaverPhoto = "";

String bookNames[24];
int bookCount = 0;
int currentBook = -1;
uint32_t readerOffset = 0;        // byte offset where the NEXT page begins
uint32_t readerPageStart = 0;     // byte offset where the CURRENT page begins
uint32_t previousOffsets[32];
int previousOffsetCount = 0;
String readerPageText;
bool readerHasNextPage = false;

// Multiple bookmarks are stored per book. The newest bookmark is the default
// opening position the next time that book is opened.
uint32_t readerBookmarks[16];
int readerBookmarkCount = 0;
int readerBookmarkIndex = 0;
String readerMessage = "";

// Reader tools and Bible lookup state.
int bibleBookIndex = 42; // John
int bibleChapter = 3;
int bibleVerse = 16;
int bibleLookupField = 0; // 0 book, 1 chapter, 2 verse, 3 go
String bibleLookupMessage = "";
const char* bibleBooks[] = {
  "Genesis","Exodus","Leviticus","Numbers","Deuteronomy","Joshua","Judges","Ruth",
  "1 Samuel","2 Samuel","1 Kings","2 Kings","1 Chronicles","2 Chronicles","Ezra","Nehemiah",
  "Esther","Job","Psalms","Proverbs","Ecclesiastes","Song of Solomon","Isaiah","Jeremiah",
  "Lamentations","Ezekiel","Daniel","Hosea","Joel","Amos","Obadiah","Jonah","Micah","Nahum",
  "Habakkuk","Zephaniah","Haggai","Zechariah","Malachi","Matthew","Mark","Luke","John","Acts",
  "Romans","1 Corinthians","2 Corinthians","Galatians","Ephesians","Philippians","Colossians",
  "1 Thessalonians","2 Thessalonians","1 Timothy","2 Timothy","Titus","Philemon","Hebrews","James",
  "1 Peter","2 Peter","1 John","2 John","3 John","Jude","Revelation"
};
const int BIBLE_BOOK_COUNT = sizeof(bibleBooks) / sizeof(bibleBooks[0]);

// Photos are stored as full-color JPEGs. A small 1-bit thumbnail is stored beside
// each photo for fast e-paper gallery rendering.
String photoNames[48];
int photoCount = 0;
int photoIndex = 0;
bool cameraInitialized = false;
unsigned long lastCameraPreviewAt = 0;
const unsigned long CAMERA_PREVIEW_INTERVAL_MS = 1000;
static const int PHOTO_BW_W = 400;
static const int PHOTO_BW_H = 168;
static const int PHOTO_BW_BYTES = (PHOTO_BW_W * PHOTO_BW_H + 7) / 8;
uint8_t photoBW[PHOTO_BW_BYTES];
bool photoBWValid = false;

enum WorkoutCategory { CAT_PUSH, CAT_BACK, CAT_LEGS };

struct Exercise {
  const char* name;
  WorkoutCategory category;
  bool bodyweightAllowed;
  bool inRoutine;
  int pbWeight;
  int lastSets;
  int lastReps;
  int lastWeight;
};

// Weight is stored in pounds. For bodyweight-capable movements, 0 means BW.
Exercise exercises[] = {
  // PUSH
  {"Bench Press",          CAT_PUSH, false, true,  0, 3, 8, 135},
  {"Incline Bench Press",  CAT_PUSH, false, false, 0, 3, 8, 95},
  {"DB Bench Press",       CAT_PUSH, false, false, 0, 3, 10, 40},
  {"Incline DB Bench",     CAT_PUSH, false, true,  0, 3, 10, 35},
  {"DB Shoulder Press",    CAT_PUSH, false, true,  0, 3, 10, 25},
  {"Flyes",                CAT_PUSH, false, false, 0, 3, 12, 20},
  {"Pec Deck",             CAT_PUSH, false, true,  0, 3, 12, 70},
  {"Push Up",              CAT_PUSH, true,  false, 0, 3, 15, 0},
  {"Incline Push Up",      CAT_PUSH, true,  false, 0, 3, 15, 0},
  {"Decline Push Up",      CAT_PUSH, true,  false, 0, 3, 12, 0},
  {"Tricep Extension",     CAT_PUSH, false, false, 0, 3, 12, 25},
  {"Tricep Pushdown",      CAT_PUSH, false, true,  0, 3, 12, 35},
  {"Skull Crusher",        CAT_PUSH, false, false, 0, 3, 10, 35},

  // BACK / PULL
  {"Close Grip Pull Up",   CAT_BACK, true,  false, 0, 3, 8, 0},
  {"Wide Grip Pull Up",    CAT_BACK, true,  true,  0, 3, 8, 0},
  {"Close Grip Row",       CAT_BACK, false, false, 0, 3, 10, 70},
  {"Wide Grip Row",        CAT_BACK, false, false, 0, 3, 10, 70},
  {"Reverse Grip Row",     CAT_BACK, false, false, 0, 3, 10, 70},
  {"Cable Row",            CAT_BACK, false, true,  0, 3, 10, 80},
  {"Barbell Row",          CAT_BACK, false, false, 0, 3, 8, 95},
  {"Lat Pulldown",         CAT_BACK, false, true,  0, 3, 10, 80},
  {"Face Pull",            CAT_BACK, false, true,  0, 3, 15, 30},
  {"Bicep Curl",           CAT_BACK, false, true,  0, 3, 10, 20},
  {"Cable Curl",           CAT_BACK, false, false, 0, 3, 12, 25},
  {"Lat Prayer",           CAT_BACK, false, false, 0, 3, 12, 35},
  {"Deadlift",             CAT_BACK, false, false, 0, 3, 5, 135},

  // LEGS
  {"Squat",                CAT_LEGS, true,  true,  0, 3, 8, 95},
  {"Split Squat",          CAT_LEGS, true,  true,  0, 3, 10, 0},
  {"Sissy Squat",          CAT_LEGS, true,  false, 0, 3, 10, 0},
  {"Leg Extension",        CAT_LEGS, false, true,  0, 3, 12, 55},
  {"Hamstring Curl",       CAT_LEGS, false, true,  0, 3, 12, 45},
  {"Pistol Squat",         CAT_LEGS, true,  false, 0, 3, 6, 0},
  {"Side Lunge",           CAT_LEGS, true,  false, 0, 3, 10, 0},
  {"Leg Press",            CAT_LEGS, false, true,  0, 3, 10, 180}
};
const int EXERCISE_COUNT = sizeof(exercises) / sizeof(exercises[0]);
// 0 means not in routine. 1,2,3... is the exact order the user added it.
int routineRank[EXERCISE_COUNT] = {0};

// Optional final/drop set values are tracked separately from the main working sets.
int exerciseLastSetReps[EXERCISE_COUNT] = {0};
int exerciseLastSetWeight[EXERCISE_COUNT] = {0};

struct HistoryEntry {
  int exerciseIndex;
  int sets;
  int reps;
  int weight;
  int finalReps;
  int finalWeight;
};
HistoryEntry workoutHistory[20];
int workoutHistoryCount = 0;

// Workout UI state.
int workoutWheelChoice = 0;       // 0 up, 1 right, 2 down, 3 left
int categoryWheelChoice = 0;      // same layout: Push, Back, Legs, Exit
WorkoutCategory activeCategory = CAT_PUSH;
bool editingRoutine = false;
bool routineActive = false;
int routinePosition = -1;
int exerciseListIndex = 0;        // 0 is Start Routine, then category exercises
int routineEditIndex = 0;
int activeExerciseIndex = 0;

int logField = 0;                 // 0 sets, 1 reps, 2 weight, 3 final reps, 4 final weight, 5 big LOG
int currentSets = 3;
int currentReps = 8;
int currentWeight = 0;
int currentFinalReps = 8;
int currentFinalWeight = 0;

// Workout timer starts when a routine begins and keeps running through every
// exercise. The display only refreshes the timer every 15 seconds.
bool workoutTimerRunning = false;
unsigned long workoutStartedAt = 0;
uint32_t lastWorkoutTimerBucket = 0;
uint32_t lastWorkoutDurationSeconds = 0;
int lastWorkoutExerciseCount = 0;

// -----------------------------------------------------------------------------
// JOYSTICK STATE
// -----------------------------------------------------------------------------
int joyCenterX = 2048;
int joyCenterY = 2048;
const int JOY_DEADZONE = 650;
const int JOY_RELEASE_ZONE = 420;
const bool INVERT_X = false;
const bool INVERT_Y = false;

unsigned long directionStartedAt = 0;
unsigned long lastDirectionRepeatAt = 0;
InputEvent heldDirection = INPUT_NONE;

bool buttonWasDown = false;
unsigned long buttonDownAt = 0;
bool longPressFired = false;

// -----------------------------------------------------------------------------
// SERVER DASHBOARD
// -----------------------------------------------------------------------------
// The handheld joins home Wi-Fi as a station and asks the relay (relay/ink_relay.py)
// for status lines and Claude answers. Settings come from the phone Sync page and
// live in /server.txt as four lines: Wi-Fi name, Wi-Fi password, relay URL, token.
String serverSsid;
String serverPass;
String serverUrl;
String serverToken;

const int SERVER_MAX_LINES = 48;
String serverLines[SERVER_MAX_LINES]; // SITE, RUN and NEED records from the relay
int serverLineCount = 0;
const int SERVER_MAX_ASKS = 6;
String serverAskIds[SERVER_MAX_ASKS];
String serverAskLabels[SERVER_MAX_ASKS];
int serverAskCount = 0;
String serverUpdatedAt;
String serverMessage;
bool serverHasData = false;
int serverScroll = 0;
unsigned long serverLastFetchAt = 0;
const unsigned long SERVER_REFRESH_MS = 60000;
const int SERVER_VISIBLE_ROWS = 10;

const int ANSWER_MAX_LINES = 96;
const int ANSWER_LINES_PER_PAGE = 11;
const int ANSWER_CHARS_PER_LINE = 64;
String serverAnswerLines[ANSWER_MAX_LINES];
int serverAnswerLineCount = 0;
int serverAnswerPage = 0;
String serverAnswerTitle;

// -----------------------------------------------------------------------------
// FORWARD DECLARATIONS
// -----------------------------------------------------------------------------
void render(bool forceFull = false);
void handleInput(InputEvent ev);
InputEvent readJoystickEvent();
void enterDeepSleep();
void startSyncMode();
void stopSyncMode();
void loadGoals();
void saveGoals();
void clearCompletedGoals();
void loadNotifications();
void clearNotifications();
void loadWorkoutData();
void saveWorkoutData();
void loadWorkoutHistory();
void saveWorkoutHistory();
void logWorkoutEntry();
void initializeDefaultRoutineOrder();
void toggleRoutineExercise(int exerciseIndex);
void stopWorkoutTimer();
String workoutTimerText();
void beginExercise(int exerciseIndex, bool fromRoutine = false);
void startRoutine(WorkoutCategory category);
void finishRoutine();
int categoryExerciseCount(WorkoutCategory category);
int categoryExerciseAt(WorkoutCategory category, int position);
int routineExerciseCount(WorkoutCategory category);
int routineExerciseAt(WorkoutCategory category, int position);
const char* categoryName(WorkoutCategory category);
void scanBooks();
void scanPhotos();
bool initCamera();
void stopCamera();
bool capturePhoto();
bool capturePreviewFrame();
void renderCameraPreview();
bool loadPhotoThumbnail(int index);
void drawPhotoBitmap(const char* title);
void openBook(int index);
void loadReaderPage(uint32_t offset, bool recordPrevious);
void loadReaderBookmarks();
void saveReaderBookmarks();
void toggleReaderBookmark();
String readerBookmarkPath();
bool isCurrentBookBible();
bool jumpToBibleVerse();
bool jumpToChapter();
void loadScreensaverSetting();
void saveScreensaverSetting();
void toggleCurrentPhotoScreensaver();
bool loadScreensaverThumbnail();
float readBatteryVoltage();
int batteryPercentFromVoltage(float volts);
void updateBattery(bool force = false);
void updatePhoneConnected(bool force = false);
String currentDateText();
void drawHomeMenu();
String jsonEscape(const String& s);
String readTextFile(const String& path, size_t maxBytes = 8192);
bool writeTextFile(const String& path, const String& contents);
void setupWebServer();
void loadServerConfig();
bool saveServerConfig();
bool serverConfigured();
void serverWifiOff();
void serverRefresh();
void serverAsk(int index);
String pipeField(const String& line, int index);

// -----------------------------------------------------------------------------
// SIMPLE PHONE SYNC PAGE HOSTED BY THE ESP32
// -----------------------------------------------------------------------------
const char SYNC_HTML[] PROGMEM = R"HTML(
<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Ink Handheld Sync</title>
<style>
:root{font-family:system-ui,-apple-system,Segoe UI,sans-serif;background:#f3f1e8;color:#161616}
body{max-width:760px;margin:0 auto;padding:20px}
h1{font-size:26px;margin:0 0 4px}.sub{color:#555;margin-bottom:20px}
.card{background:#fff;border:2px solid #222;border-radius:14px;padding:16px;margin:14px 0;box-shadow:3px 3px 0 #222}
textarea,input,button{font:inherit}textarea{width:100%;min-height:170px;box-sizing:border-box;padding:12px;border:1px solid #555;border-radius:8px}
input[type=text],input[type=password]{width:100%;box-sizing:border-box;padding:10px;border:1px solid #555;border-radius:8px}
button{background:#111;color:#fff;border:0;border-radius:8px;padding:11px 16px;margin-top:9px;cursor:pointer}.secondary{background:#eee;color:#111;border:1px solid #333}
.row{display:flex;gap:10px;flex-wrap:wrap}.row>*{flex:1;min-width:180px}
small{color:#555}.status{font-family:ui-monospace,monospace;background:#111;color:#fff;padding:10px;border-radius:8px;white-space:pre-wrap}
</style>
</head>
<body>
<h1>Ink Handheld</h1><div class="sub">WiFi Sync Mode</div>
<div class="card">
  <strong>Status</strong><div id="status" class="status">Connecting...</div>
</div>
<div class="card">
  <h2>Today's list</h2>
  <small>One item per line. Use [x] for complete and [ ] for incomplete.</small>
  <textarea id="goals"></textarea>
  <button onclick="saveGoals()">Save list</button>
</div>
<div class="card">
  <h2>Send a notification/note</h2>
  <input id="note" type="text" maxlength="120" placeholder="Example: Class moved to 2:30 PM">
  <button onclick="sendNote()">Send to device</button>
</div>
<div class="card">
  <h2>Server dashboard</h2>
  <small>The handheld joins your home Wi-Fi and reads the relay running on your computer. Leave a password or token blank to keep the saved one.</small>
  <input id="srvSsid" type="text" placeholder="Home Wi-Fi name" style="margin-top:9px">
  <input id="srvPass" type="password" placeholder="Wi-Fi password" style="margin-top:9px">
  <input id="srvUrl" type="text" placeholder="Relay address, e.g. http://10.0.0.140:8787" style="margin-top:9px">
  <input id="srvToken" type="password" placeholder="Relay token (INK_TOKEN)" style="margin-top:9px">
  <button onclick="saveServer()">Save server settings</button>
</div>
<div class="card">
  <h2>Photos</h2>
  <small>Photos are stored as full-color JPEGs. Tap one to view or save the color original on your phone.</small>
  <div id="photos" class="row" style="margin-top:12px"></div>
</div>
<div class="card">
  <h2>Books</h2>
  <small>This prototype reader opens plain .txt books. Other files can be stored, but are not rendered yet.</small>
  <form method="POST" action="/upload" enctype="multipart/form-data">
    <input type="file" name="file" accept=".txt,text/plain">
    <button type="submit">Upload book</button>
  </form>
  <div id="books" style="margin-top:12px"></div>
</div>
<div class="card">
  <button class="secondary" onclick="exitSync()">Exit Sync Mode</button>
</div>
<script>
async function refresh(){
  try{
    await fetch('/api/time',{method:'POST',headers:{'Content-Type':'text/plain'},body:`${Math.floor(Date.now()/1000)},${new Date().getTimezoneOffset()}`});
    const s=await fetch('/api/status').then(r=>r.json());
    document.getElementById('status').textContent=`Storage: ${s.storage}\nBattery: ${s.battery}%\nBooks: ${s.books}\nPhotos: ${s.photos}\nGoals: ${s.goals}`;
    const g=await fetch('/api/goals').then(r=>r.text()); document.getElementById('goals').value=g;
    const sv=await fetch('/api/server').then(r=>r.json());
    document.getElementById('srvSsid').value=sv.ssid; document.getElementById('srvUrl').value=sv.url;
    document.getElementById('srvPass').placeholder=sv.hasPass?'Wi-Fi password (saved)':'Wi-Fi password';
    document.getElementById('srvToken').placeholder=sv.hasToken?'Relay token (saved)':'Relay token (INK_TOKEN)';
    const b=await fetch('/api/books').then(r=>r.json());
    document.getElementById('books').innerHTML=b.length?b.map(x=>`<div>• ${escapeHtml(x)}</div>`).join(''):'No books uploaded yet.';
    const p=await fetch('/api/photos').then(r=>r.json());
    document.getElementById('photos').innerHTML=p.length?p.map(x=>`<a href="/photo?name=${encodeURIComponent(x)}" target="_blank" style="display:block;min-width:140px;text-decoration:none;color:#111"><img src="/photo?name=${encodeURIComponent(x)}" style="width:140px;height:105px;object-fit:cover;border:1px solid #333;border-radius:6px"><div>${escapeHtml(x)}</div></a>`).join(''):'No photos yet.';
  }catch(e){document.getElementById('status').textContent='Device connection lost.'}
}
async function saveGoals(){await fetch('/api/goals',{method:'POST',headers:{'Content-Type':'text/plain'},body:document.getElementById('goals').value}); alert('Saved');}
async function sendNote(){let el=document.getElementById('note'),v=el.value.trim();if(!v)return;await fetch('/api/notify',{method:'POST',headers:{'Content-Type':'text/plain'},body:v});el.value='';alert('Sent');}
async function saveServer(){const v=id=>document.getElementById(id).value.replace(/[\r\n]/g,'').trim();const r=await fetch('/api/server',{method:'POST',headers:{'Content-Type':'text/plain'},body:[v('srvSsid'),v('srvPass'),v('srvUrl'),v('srvToken')].join('\n')});alert(r.ok?'Saved':await r.text());}
async function exitSync(){await fetch('/api/exit',{method:'POST'});document.body.innerHTML='<h2>Sync mode closed.</h2><p>You can return to the device.</p>';}
function escapeHtml(s){return s.replace(/[&<>\"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','\"':'&quot;',"'":'&#39;'}[c]));}
refresh();
</script>
</body></html>
)HTML";

// -----------------------------------------------------------------------------
// SETUP
// -----------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(100);

  // The wake pin comes back as RTC IO after deep sleep. Return it to normal GPIO.
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0) {
    rtc_gpio_deinit(GPIO_NUM_3);
  }

  pinMode(JOY_SW, INPUT_PULLUP);
  pinMode(EPD_CS, OUTPUT);
  digitalWrite(EPD_CS, HIGH);
  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);

  analogReadResolution(12);
  analogSetPinAttenuation(JOY_X, ADC_11db);
  analogSetPinAttenuation(JOY_Y, ADC_11db);
  analogSetPinAttenuation(BATTERY_ADC, ADC_11db);

  // Hardware SPI pins on the XIAO ESP32S3 are D8/D9/D10.
  SPI.begin(EPD_SCK, EPD_MISO, EPD_MOSI, EPD_CS);

  // Init e-paper. Rotation 1 makes the 240x416 native panel 416x240 landscape.
  display.init(115200, true, 10, false);
  display.setRotation(1);
  display.setTextColor(GxEPD_BLACK);

  // Internal flash filesystem is always available as a fallback.
  if (!LittleFS.begin(true)) {
    Serial.println("LittleFS mount failed");
  }
  LittleFS.mkdir("/books");
  LittleFS.mkdir("/photos");
  LittleFS.mkdir("/thumbs");
  LittleFS.mkdir("/bookmarks");

  // Optional Sense expansion microSD. It shares SPI with the display.
  digitalWrite(EPD_CS, HIGH);
  sdMounted = SD.begin(SD_CS, SPI, 8000000);
  if (sdMounted) {
    storageFS = &SD;
    SD.mkdir("/books");
    SD.mkdir("/photos");
    SD.mkdir("/thumbs");
    SD.mkdir("/bookmarks");
    Serial.println("Using microSD storage");
  } else {
    storageFS = &LittleFS;
    Serial.println("microSD not found; using LittleFS");
  }

  setupWebServer();
  initializeDefaultRoutineOrder();
  loadGoals();
  loadNotifications();
  loadWorkoutData();
  loadWorkoutHistory();
  scanBooks();
  scanPhotos();
  loadScreensaverSetting();
  loadServerConfig();
  String savedTz = readTextFile("/timezone.txt", 32);
  if (savedTz.length()) timezoneOffsetMinutes = savedTz.toInt();
  updateBattery(true);

  // Calibrate center while the stick is untouched.
  long sx = 0, sy = 0;
  for (int i = 0; i < 48; i++) {
    sx += analogRead(JOY_X);
    sy += analogRead(JOY_Y);
    delay(4);
  }
  joyCenterX = sx / 48;
  joyCenterY = sy / 48;

  // If we woke because the joystick was pressed, wait for release so that wake does
  // not also trigger a Select event.
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0) {
    while (digitalRead(JOY_SW) == LOW) delay(10);
    delay(80);
  }

  render(true);
}

// -----------------------------------------------------------------------------
// MAIN LOOP
// -----------------------------------------------------------------------------
void loop() {
  if (syncModeActive) {
    dnsServer.processNextRequest();
    server.handleClient();
    if (syncExitRequested) {
      stopSyncMode();
      currentScreen = SCREEN_HOME;
      selectedIndex = 0;
      render(false);
    }
    if (statusRefreshRequested) {
      statusRefreshRequested = false;
      if (currentScreen != SCREEN_CAMERA) render(false);
    }
  }

  // Battery is sampled only once per minute. Refresh the screen only when the
  // displayed percentage actually changes.
  if (millis() - lastBatteryReadAt >= 60000UL) {
    int oldBattery = batteryPercent;
    updateBattery(true);
    if (batteryPercent != oldBattery && currentScreen != SCREEN_CAMERA) render(false);
  }

  // While Sync Mode is active, show a phone icon as soon as a station joins the AP.
  if (millis() - lastPhoneCheckAt >= 1000UL) {
    bool oldPhone = phoneConnected;
    updatePhoneConnected(true);
    if (phoneConnected != oldPhone && currentScreen != SCREEN_CAMERA) render(false);
  }

  // The e-paper camera preview is intentionally slow. A new monochrome frame is
  // sampled about once per second; the saved JPEG remains full color.
  if (currentScreen == SCREEN_CAMERA && cameraInitialized &&
      millis() - lastCameraPreviewAt >= CAMERA_PREVIEW_INTERVAL_MS) {
    renderCameraPreview();
  }

  // Workout timer changes on screen only every 15 seconds to avoid unnecessary
  // e-paper refreshes while still keeping elapsed time useful at a glance.
  if (workoutTimerRunning && currentScreen >= SCREEN_WORKOUT_HUB && currentScreen <= SCREEN_WORKOUT_HISTORY) {
    uint32_t bucket = (millis() - workoutStartedAt) / 15000UL;
    if (bucket != lastWorkoutTimerBucket) {
      lastWorkoutTimerBucket = bucket;
      render(false);
    }
  }

  // The dashboard refreshes itself once a minute while it is on screen.
  if (currentScreen == SCREEN_SERVER && serverConfigured() &&
      millis() - serverLastFetchAt >= SERVER_REFRESH_MS) {
    serverRefresh();
    render(false);
  }

  InputEvent ev = readJoystickEvent();
  if (ev != INPUT_NONE) handleInput(ev);

  delay(5);
}

// -----------------------------------------------------------------------------
// INPUT
// -----------------------------------------------------------------------------
InputEvent readJoystickEvent() {
  // Button: short press = Select, hold = Sleep.
  bool down = (digitalRead(JOY_SW) == LOW);
  if (down && !buttonWasDown) {
    buttonWasDown = true;
    buttonDownAt = millis();
    longPressFired = false;
  }
  if (down && buttonWasDown && !longPressFired && millis() - buttonDownAt >= 1500) {
    longPressFired = true;
    return INPUT_LONG_PRESS;
  }
  if (!down && buttonWasDown) {
    buttonWasDown = false;
    if (!longPressFired && millis() - buttonDownAt >= 35) {
      return INPUT_SELECT;
    }
  }

  int x = analogRead(JOY_X) - joyCenterX;
  int y = analogRead(JOY_Y) - joyCenterY;
  if (INVERT_X) x = -x;
  if (INVERT_Y) y = -y;

  // This joystick module is mounted 90 degrees relative to the display:
  // X controls vertical movement (negative = up, positive = down).
  // Y controls horizontal movement (negative = right, positive = left).
  InputEvent dir = INPUT_NONE;
  if (abs(x) > abs(y)) {
    if (x < -JOY_DEADZONE) dir = INPUT_UP;
    else if (x > JOY_DEADZONE) dir = INPUT_DOWN;
  } else {
    if (y < -JOY_DEADZONE) dir = INPUT_RIGHT;
    else if (y > JOY_DEADZONE) dir = INPUT_LEFT;
  }

  // Release latch when stick returns near center.
  if (abs(x) < JOY_RELEASE_ZONE && abs(y) < JOY_RELEASE_ZONE) {
    heldDirection = INPUT_NONE;
    directionStartedAt = 0;
    return INPUT_NONE;
  }

  if (dir == INPUT_NONE) return INPUT_NONE;

  if (dir != heldDirection) {
    heldDirection = dir;
    directionStartedAt = millis();
    lastDirectionRepeatAt = millis();
    return dir;
  }

  // Hold to repeat after a pause.
  if (millis() - directionStartedAt > 480 && millis() - lastDirectionRepeatAt > 170) {
    lastDirectionRepeatAt = millis();
    return dir;
  }

  return INPUT_NONE;
}

// -----------------------------------------------------------------------------
// INPUT ROUTING
// -----------------------------------------------------------------------------
void handleInput(InputEvent ev) {
  if (ev == INPUT_LONG_PRESS) {
    stopCamera();
    enterDeepSleep();
    return;
  }

  switch (currentScreen) {
    case SCREEN_HOME:
      if (ev == INPUT_UP) selectedIndex = (selectedIndex - 1 + HOME_COUNT) % HOME_COUNT;
      if (ev == INPUT_DOWN) selectedIndex = (selectedIndex + 1) % HOME_COUNT;
      if (ev == INPUT_SELECT) {
        switch (selectedIndex) {
          case 0: currentScreen = SCREEN_GOALS; selectedIndex = 0; break;
          case 1: scanBooks(); currentScreen = SCREEN_READER_LIST; selectedIndex = 0; break;
          case 2: currentScreen = SCREEN_WORKOUT_HUB; workoutWheelChoice = 0; break;
          case 3: currentScreen = SCREEN_PHOTO_HUB; break;
          case 4:
            currentScreen = SCREEN_SERVER;
            serverScroll = 0;
            if (serverConfigured()) serverRefresh();
            break;
          case 5: loadNotifications(); currentScreen = SCREEN_NOTIFICATIONS; selectedIndex = 0; break;
          case 6: currentScreen = SCREEN_SYNC; selectedIndex = 0; startSyncMode(); break;
          case 7: currentScreen = SCREEN_SETTINGS; selectedIndex = 0; break;
        }
      }
      render(false);
      break;

    case SCREEN_GOALS: {
      int total = goalCount + 1; // final item is CLEAR COMPLETED
      if (ev == INPUT_LEFT) { currentScreen = SCREEN_HOME; selectedIndex = 0; }
      else if (goalCount == 0 && ev == INPUT_SELECT && selectedIndex == 0) { currentScreen = SCREEN_SYNC; startSyncMode(); }
      else if (ev == INPUT_UP) selectedIndex = (selectedIndex - 1 + total) % total;
      else if (ev == INPUT_DOWN) selectedIndex = (selectedIndex + 1) % total;
      else if (ev == INPUT_SELECT) {
        if (selectedIndex < goalCount) {
          goals[selectedIndex].done = !goals[selectedIndex].done;
          saveGoals();
        } else {
          clearCompletedGoals();
          selectedIndex = min(selectedIndex, goalCount);
        }
      }
      render(false);
      break;
    }

    case SCREEN_READER_LIST:
      if (ev == INPUT_LEFT) { currentScreen = SCREEN_HOME; selectedIndex = 1; }
      else if (bookCount == 0 && ev == INPUT_SELECT) { currentScreen = SCREEN_SYNC; startSyncMode(); }
      else if (ev == INPUT_UP && bookCount) selectedIndex = (selectedIndex - 1 + bookCount) % bookCount;
      else if (ev == INPUT_DOWN && bookCount) selectedIndex = (selectedIndex + 1) % bookCount;
      else if (ev == INPUT_SELECT && bookCount) openBook(selectedIndex);
      render(false);
      break;

    case SCREEN_READER_PAGE:
      if (ev == INPUT_LEFT) {
        if (previousOffsetCount > 0) {
          readerOffset = previousOffsets[--previousOffsetCount];
          loadReaderPage(readerOffset, false);
        }
      } else if (ev == INPUT_RIGHT && readerHasNextPage) {
        loadReaderPage(readerOffset, true);
      } else if (ev == INPUT_DOWN) {
        currentScreen = SCREEN_READER_LIST;
        selectedIndex = currentBook < 0 ? 0 : currentBook;
      } else if (ev == INPUT_SELECT) {
        currentScreen = SCREEN_READER_TOOLS;
      }
      render(false);
      break;

    case SCREEN_READER_TOOLS:
      // Circular reader tools also select immediately by direction.
      if (ev == INPUT_LEFT) {
        currentScreen = SCREEN_READER_PAGE;
      } else if (ev == INPUT_UP) {
        toggleReaderBookmark();
        currentScreen = SCREEN_READER_PAGE;
      } else if (ev == INPUT_RIGHT) {
        loadReaderBookmarks();
        readerBookmarkIndex = max(0, readerBookmarkCount - 1);
        currentScreen = SCREEN_READER_BOOKMARKS;
      } else if (ev == INPUT_DOWN) {
        bibleLookupField = 0;
        bibleLookupMessage = "";
        currentScreen = SCREEN_BIBLE_LOOKUP;
      }
      render(false);
      break;

    case SCREEN_READER_BOOKMARKS:
      if (ev == INPUT_LEFT) {
        currentScreen = SCREEN_READER_TOOLS;
      } else if (ev == INPUT_UP && readerBookmarkCount) {
        readerBookmarkIndex = (readerBookmarkIndex - 1 + readerBookmarkCount) % readerBookmarkCount;
      } else if (ev == INPUT_DOWN && readerBookmarkCount) {
        readerBookmarkIndex = (readerBookmarkIndex + 1) % readerBookmarkCount;
      } else if (ev == INPUT_RIGHT && readerBookmarkCount) {
        // Right removes the highlighted bookmark.
        for (int i = readerBookmarkIndex; i < readerBookmarkCount - 1; i++) readerBookmarks[i] = readerBookmarks[i + 1];
        readerBookmarkCount--;
        if (readerBookmarkIndex >= readerBookmarkCount) readerBookmarkIndex = max(0, readerBookmarkCount - 1);
        saveReaderBookmarks();
      } else if (ev == INPUT_SELECT && readerBookmarkCount) {
        previousOffsetCount = 0;
        loadReaderPage(readerBookmarks[readerBookmarkIndex], false);
        currentScreen = SCREEN_READER_PAGE;
      }
      render(false);
      break;

    case SCREEN_BIBLE_LOOKUP: {
      bool bible = isCurrentBookBible();
      int lastField = bible ? 3 : 1;
      if (ev == INPUT_LEFT) {
        if (bibleLookupField > 0) bibleLookupField--;
        else currentScreen = SCREEN_READER_TOOLS;
      } else if (ev == INPUT_RIGHT) {
        bibleLookupField = min(lastField, bibleLookupField + 1);
      } else if (ev == INPUT_UP) {
        if (bible) {
          if (bibleLookupField == 0) bibleBookIndex = (bibleBookIndex + 1) % BIBLE_BOOK_COUNT;
          else if (bibleLookupField == 1) bibleChapter = min(150, bibleChapter + 1);
          else if (bibleLookupField == 2) bibleVerse = min(176, bibleVerse + 1);
        } else if (bibleLookupField == 0) bibleChapter = min(999, bibleChapter + 1);
      } else if (ev == INPUT_DOWN) {
        if (bible) {
          if (bibleLookupField == 0) bibleBookIndex = (bibleBookIndex - 1 + BIBLE_BOOK_COUNT) % BIBLE_BOOK_COUNT;
          else if (bibleLookupField == 1) bibleChapter = max(1, bibleChapter - 1);
          else if (bibleLookupField == 2) bibleVerse = max(1, bibleVerse - 1);
        } else if (bibleLookupField == 0) bibleChapter = max(1, bibleChapter - 1);
      } else if (ev == INPUT_SELECT) {
        if (bibleLookupField < lastField) bibleLookupField++;
        else if ((bible && jumpToBibleVerse()) || (!bible && jumpToChapter())) currentScreen = SCREEN_READER_PAGE;
      }
      render(false);
      break;
    }

    case SCREEN_WORKOUT_HUB:
      if (ev == INPUT_UP) {
        editingRoutine = false;
        currentScreen = SCREEN_WORKOUT_CATEGORY;
      } else if (ev == INPUT_RIGHT) {
        editingRoutine = true;
        currentScreen = SCREEN_WORKOUT_CATEGORY;
      } else if (ev == INPUT_DOWN) {
        loadWorkoutHistory();
        selectedIndex = 0;
        currentScreen = SCREEN_WORKOUT_HISTORY;
      } else if (ev == INPUT_LEFT) {
        stopWorkoutTimer();
        currentScreen = SCREEN_HOME;
        selectedIndex = 2;
      }
      render(false);
      break;

    case SCREEN_WORKOUT_CATEGORY:
      if (ev == INPUT_LEFT) {
        currentScreen = SCREEN_WORKOUT_HUB;
      } else if (ev == INPUT_UP || ev == INPUT_RIGHT || ev == INPUT_DOWN) {
        activeCategory = ev == INPUT_UP ? CAT_PUSH : (ev == INPUT_RIGHT ? CAT_BACK : CAT_LEGS);
        if (editingRoutine) {
          routineEditIndex = 0;
          currentScreen = SCREEN_WORKOUT_ROUTINE_EDIT;
        } else {
          exerciseListIndex = 0;
          currentScreen = SCREEN_WORKOUT_EXERCISES;
        }
      }
      render(false);
      break;

    case SCREEN_WORKOUT_EXERCISES: {
      int count = categoryExerciseCount(activeCategory) + 1;
      if (ev == INPUT_LEFT) {
        currentScreen = SCREEN_WORKOUT_CATEGORY;
      } else if (ev == INPUT_UP) {
        exerciseListIndex = (exerciseListIndex - 1 + count) % count;
      } else if (ev == INPUT_DOWN) {
        exerciseListIndex = (exerciseListIndex + 1) % count;
      } else if (ev == INPUT_SELECT) {
        if (exerciseListIndex == 0) startRoutine(activeCategory);
        else {
          int idx = categoryExerciseAt(activeCategory, exerciseListIndex - 1);
          if (idx >= 0) beginExercise(idx, false);
        }
      }
      render(false);
      break;
    }

    case SCREEN_WORKOUT_ROUTINE_EDIT: {
      int count = categoryExerciseCount(activeCategory);
      if (ev == INPUT_LEFT) {
        saveWorkoutData();
        currentScreen = SCREEN_WORKOUT_CATEGORY;
      } else if (ev == INPUT_UP && count) {
        routineEditIndex = (routineEditIndex - 1 + count) % count;
      } else if (ev == INPUT_DOWN && count) {
        routineEditIndex = (routineEditIndex + 1) % count;
      } else if (ev == INPUT_SELECT && count) {
        int idx = categoryExerciseAt(activeCategory, routineEditIndex);
        if (idx >= 0) toggleRoutineExercise(idx);
      }
      render(false);
      break;
    }

    case SCREEN_WORKOUT_COMPLETE:
      if (ev == INPUT_LEFT || ev == INPUT_SELECT || ev == INPUT_DOWN) {
        currentScreen = SCREEN_WORKOUT_HUB;
      }
      render(false);
      break;

    case SCREEN_WORKOUT_LOG:
      if (ev == INPUT_LEFT) {
        if (logField > 0) logField--;
        else {
          // Leaving an active routine early ends the workout timer.
          if (routineActive) {
            stopWorkoutTimer();
            currentScreen = SCREEN_WORKOUT_HUB;
          } else {
            currentScreen = SCREEN_WORKOUT_EXERCISES;
            exerciseListIndex = 1;
          }
        }
      } else if (ev == INPUT_RIGHT) {
        if (logField < 5) logField++;
      } else if (ev == INPUT_UP) {
        if (logField == 0) currentSets = min(12, currentSets + 1);
        else if (logField == 1) currentReps = min(50, currentReps + 1);
        else if (logField == 2) currentWeight = min(2000, currentWeight + 5);
        else if (logField == 3) currentFinalReps = min(50, currentFinalReps + 1);
        else if (logField == 4) currentFinalWeight = min(2000, currentFinalWeight + 5);
      } else if (ev == INPUT_DOWN) {
        if (logField == 0) currentSets = max(1, currentSets - 1);
        else if (logField == 1) currentReps = max(1, currentReps - 1);
        else if (logField == 2) currentWeight = max(0, currentWeight - 5);
        else if (logField == 3) currentFinalReps = max(1, currentFinalReps - 1);
        else if (logField == 4) currentFinalWeight = max(0, currentFinalWeight - 5);
      } else if (ev == INPUT_SELECT) {
        if (logField < 5) logField++;
        else logWorkoutEntry();
      }
      render(false);
      break;

    case SCREEN_WORKOUT_HISTORY:
      if (ev == INPUT_LEFT) {
        currentScreen = SCREEN_WORKOUT_HUB;
      } else if (ev == INPUT_UP && workoutHistoryCount) {
        selectedIndex = (selectedIndex - 1 + workoutHistoryCount) % workoutHistoryCount;
      } else if (ev == INPUT_DOWN && workoutHistoryCount) {
        selectedIndex = (selectedIndex + 1) % workoutHistoryCount;
      } else if (ev == INPUT_SELECT && workoutHistoryCount) {
        beginExercise(workoutHistory[selectedIndex].exerciseIndex, false);
      }
      render(false);
      break;

    case SCREEN_PHOTO_HUB:
      if (ev == INPUT_UP) {
        if (initCamera()) {
          currentScreen = SCREEN_CAMERA;
          lastCameraPreviewAt = 0;
          renderCameraPreview();
          return;
        }
      } else if (ev == INPUT_RIGHT) {
        scanPhotos();
        photoIndex = 0;
        currentScreen = SCREEN_GALLERY;
      } else if (ev == INPUT_DOWN) {
        currentScreen = SCREEN_SYNC;
        startSyncMode();
      } else if (ev == INPUT_LEFT) {
        currentScreen = SCREEN_HOME;
        selectedIndex = 3;
      }
      render(false);
      break;

    case SCREEN_CAMERA:
      if (ev == INPUT_LEFT) {
        stopCamera();
        currentScreen = SCREEN_PHOTO_HUB;
        render(false);
      } else if (ev == INPUT_DOWN || ev == INPUT_RIGHT) {
        stopCamera();
        scanPhotos();
        photoIndex = 0;
        currentScreen = SCREEN_GALLERY;
        render(false);
      } else if (ev == INPUT_SELECT) {
        capturePhoto();
        renderCameraPreview();
      }
      break;

    case SCREEN_GALLERY:
      if (ev == INPUT_LEFT) {
        currentScreen = SCREEN_PHOTO_HUB;
      } else if (ev == INPUT_UP && photoCount) {
        photoIndex = (photoIndex - 1 + photoCount) % photoCount;
      } else if (ev == INPUT_DOWN && photoCount) {
        photoIndex = (photoIndex + 1) % photoCount;
      } else if (ev == INPUT_SELECT && photoCount) {
        if (loadPhotoThumbnail(photoIndex)) currentScreen = SCREEN_PHOTO_VIEW;
      }
      render(false);
      break;

    case SCREEN_PHOTO_VIEW:
      if (ev == INPUT_LEFT) {
        currentScreen = SCREEN_GALLERY;
      } else if ((ev == INPUT_UP || ev == INPUT_DOWN || ev == INPUT_RIGHT) && photoCount) {
        if (ev == INPUT_UP) photoIndex = (photoIndex - 1 + photoCount) % photoCount;
        else photoIndex = (photoIndex + 1) % photoCount;
        loadPhotoThumbnail(photoIndex);
      } else if (ev == INPUT_SELECT && photoCount) {
        toggleCurrentPhotoScreensaver();
      }
      render(false);
      break;

    case SCREEN_NOTIFICATIONS: {
      int total = notificationCount + 1; // final item is CLEAR NOTIFICATIONS
      if (ev == INPUT_LEFT) { currentScreen = SCREEN_HOME; selectedIndex = 5; }
      else if (ev == INPUT_UP) selectedIndex = (selectedIndex - 1 + total) % total;
      else if (ev == INPUT_DOWN) selectedIndex = (selectedIndex + 1) % total;
      else if (ev == INPUT_SELECT && selectedIndex == notificationCount) {
        clearNotifications();
        selectedIndex = 0;
      }
      render(false);
      break;
    }

    case SCREEN_SYNC:
      if (ev == INPUT_LEFT || ev == INPUT_SELECT) {
        stopSyncMode();
        currentScreen = SCREEN_HOME;
        selectedIndex = 6;
        render(false);
      }
      break;

    case SCREEN_SETTINGS:
      if (ev == INPUT_LEFT) { currentScreen = SCREEN_HOME; selectedIndex = 7; }
      else if (ev == INPUT_UP) selectedIndex = (selectedIndex - 1 + 3) % 3;
      else if (ev == INPUT_DOWN) selectedIndex = (selectedIndex + 1) % 3;
      else if (ev == INPUT_SELECT) {
        if (selectedIndex == 0) enterDeepSleep();
        if (selectedIndex == 1) { fullRefreshCountdown = 0; render(true); return; }
        if (selectedIndex == 2) { currentScreen = SCREEN_ABOUT; selectedIndex = 0; }
      }
      render(false);
      break;

    case SCREEN_ABOUT:
      if (ev == INPUT_LEFT || ev == INPUT_SELECT) {
        currentScreen = SCREEN_SETTINGS;
        selectedIndex = 2;
        render(false);
      }
      break;

    case SCREEN_SERVER:
      if (ev == INPUT_LEFT) {
        serverWifiOff();
        currentScreen = SCREEN_HOME;
        selectedIndex = 4;
      } else if (!serverConfigured()) {
        if (ev == INPUT_SELECT) { currentScreen = SCREEN_SYNC; startSyncMode(); }
      } else if (ev == INPUT_UP) {
        serverScroll = max(0, serverScroll - 1);
      } else if (ev == INPUT_DOWN) {
        serverScroll = min(max(0, serverLineCount - SERVER_VISIBLE_ROWS), serverScroll + 1);
      } else if (ev == INPUT_RIGHT) {
        serverRefresh();
      } else if (ev == INPUT_SELECT && serverAskCount) {
        selectedIndex = 0;
        currentScreen = SCREEN_SERVER_ASK;
      }
      render(false);
      break;

    case SCREEN_SERVER_ASK:
      if (ev == INPUT_LEFT) {
        currentScreen = SCREEN_SERVER;
      } else if (ev == INPUT_UP && serverAskCount) {
        selectedIndex = (selectedIndex - 1 + serverAskCount) % serverAskCount;
      } else if (ev == INPUT_DOWN && serverAskCount) {
        selectedIndex = (selectedIndex + 1) % serverAskCount;
      } else if (ev == INPUT_SELECT && serverAskCount) {
        serverAsk(selectedIndex);
      }
      render(false);
      break;

    case SCREEN_SERVER_ANSWER: {
      int pages = max(1, (serverAnswerLineCount + ANSWER_LINES_PER_PAGE - 1) / ANSWER_LINES_PER_PAGE);
      if (ev == INPUT_RIGHT || ev == INPUT_DOWN) {
        if (serverAnswerPage < pages - 1) serverAnswerPage++;
      } else if (ev == INPUT_UP) {
        if (serverAnswerPage > 0) serverAnswerPage--;
      } else if (ev == INPUT_LEFT) {
        if (serverAnswerPage > 0) serverAnswerPage--;
        else currentScreen = SCREEN_SERVER_ASK;
      } else if (ev == INPUT_SELECT) {
        currentScreen = SCREEN_SERVER_ASK;
      }
      render(false);
      break;
    }
  }
}

// -----------------------------------------------------------------------------
// RENDERING HELPERS
// -----------------------------------------------------------------------------
float readBatteryVoltage() {
  uint32_t mv = 0;
  for (int i = 0; i < 16; i++) {
    mv += analogReadMilliVolts(BATTERY_ADC);
    delay(2);
  }
  float adcVolts = (mv / 16.0f) / 1000.0f;
  return adcVolts * BATTERY_DIVIDER_RATIO;
}

int batteryPercentFromVoltage(float v) {
  // Approximate single-cell LiPo discharge curve under a light/moderate load.
  // It is intentionally not a linear 3.3-4.2 V mapping.
  struct Point { float v; int p; };
  const Point curve[] = {
    {3.30f, 0}, {3.45f, 5}, {3.55f, 10}, {3.65f, 20}, {3.72f, 35},
    {3.78f, 50}, {3.85f, 65}, {3.95f, 80}, {4.05f, 90}, {4.15f, 97}, {4.20f, 100}
  };
  if (v <= curve[0].v) return 0;
  if (v >= curve[10].v) return 100;
  for (int i = 1; i < 11; i++) {
    if (v <= curve[i].v) {
      float t = (v - curve[i - 1].v) / (curve[i].v - curve[i - 1].v);
      return constrain((int)round(curve[i - 1].p + t * (curve[i].p - curve[i - 1].p)), 0, 100);
    }
  }
  return 100;
}

void updateBattery(bool force) {
  if (!force && millis() - lastBatteryReadAt < 60000UL) return;
  float v = readBatteryVoltage();
  // A floating/unwired divider reads nonsense. Keep the last valid value instead.
  if (v >= 2.8f && v <= 4.35f) {
    batteryVoltage = v;
    batteryPercent = batteryPercentFromVoltage(v);
  }
  lastBatteryReadAt = millis();
}

void updatePhoneConnected(bool force) {
  if (!force && millis() - lastPhoneCheckAt < 1000UL) return;
  phoneConnected = syncModeActive && WiFi.softAPgetStationNum() > 0;
  lastPhoneConnected = phoneConnected;
  lastPhoneCheckAt = millis();
}

String currentDateText() {
  time_t now = time(nullptr);
  if (now > 1700000000) {
    // Browser supplies Date.getTimezoneOffset(), where positive means local is behind UTC.
    time_t localEpoch = now - (time_t)timezoneOffsetMinutes * 60;
    struct tm tmv;
    gmtime_r(&localEpoch, &tmv);
    static const char* months[] = {"JAN","FEB","MAR","APR","MAY","JUN","JUL","AUG","SEP","OCT","NOV","DEC"};
    return String(months[tmv.tm_mon]) + " " + String(tmv.tm_mday);
  }
  String d = String(__DATE__); // e.g. Sep 12 2026
  String out = d.substring(0, 6);
  out.toUpperCase();
  out.replace("  ", " ");
  return out;
}

void drawHeader(const char* title) {
  display.fillRect(0, 0, display.width(), 44, GxEPD_BLACK);
  display.setTextColor(GxEPD_WHITE);

  // Top left: date.
  display.setTextSize(1);
  display.setCursor(9, 11);
  display.print(currentDateText());

  // Top right: optional phone icon, then battery percentage.
  String batt = String(batteryPercent) + "%";
  int battX = display.width() - 9 - batt.length() * 6;
  display.setCursor(battX, 11);
  display.print(batt);
  if (phoneConnected) {
    int px = battX - 18;
    display.drawRoundRect(px, 2, 9, 13, 2, GxEPD_WHITE);
    display.drawPixel(px + 4, 12, GxEPD_WHITE);
  }

  // Screen title centered on the lower row of the header.
  display.setTextSize(2);
  int titleW = strlen(title) * 12;
  display.setCursor(max(8, (display.width() - titleW) / 2), 27);
  display.print(title);

  display.setTextColor(GxEPD_BLACK);
  display.setTextSize(1);
}

void drawHomeIcon(int item, int x, int y, uint16_t color) {
  if (item == 0) { // calendar
    display.drawRect(x, y, 16, 15, color);
    display.drawFastHLine(x, y + 4, 16, color);
    display.drawFastVLine(x + 4, y - 2, 5, color);
    display.drawFastVLine(x + 12, y - 2, 5, color);
  } else if (item == 1) { // book
    display.drawRect(x, y, 15, 15, color);
    display.drawFastVLine(x + 7, y + 1, 13, color);
    display.drawLine(x + 2, y + 3, x + 6, y + 4, color);
    display.drawLine(x + 9, y + 4, x + 13, y + 3, color);
  } else if (item == 2) { // dumbbell
    display.drawFastHLine(x + 3, y + 7, 12, color);
    display.drawRect(x, y + 3, 3, 9, color);
    display.drawRect(x + 15, y + 3, 3, 9, color);
    display.drawFastVLine(x + 4, y + 5, 5, color);
    display.drawFastVLine(x + 14, y + 5, 5, color);
  } else if (item == 3) { // camera
    display.drawRoundRect(x, y + 2, 18, 13, 2, color);
    display.drawRect(x + 4, y, 6, 3, color);
    display.drawCircle(x + 10, y + 8, 3, color);
  } else if (item == 4) { // server: two stacked rack units with status lights
    display.drawRect(x, y, 18, 7, color);
    display.drawRect(x, y + 8, 18, 7, color);
    display.fillRect(x + 13, y + 2, 3, 3, color);
    display.fillRect(x + 13, y + 10, 3, 3, color);
    display.drawFastHLine(x + 3, y + 3, 7, color);
    display.drawFastHLine(x + 3, y + 11, 7, color);
  }
}

void drawHomeMenu() {
  // Keep the full seven-item menu between the header and footer.
  // The selection background now surrounds the entire 16 px menu font.
  const int rowH = 23;
  const int startY = 49;
  const int visible = 7;
  int first = 0;
  if (selectedIndex >= visible) first = selectedIndex - visible + 1;

  for (int row = 0, i = first; i < HOME_COUNT && row < visible; i++, row++) {
    int y = startY + row * rowH;
    bool selected = i == selectedIndex;

    if (selected) {
      display.fillRoundRect(9, y + 1, display.width() - 18, 21, 4, GxEPD_BLACK);
      display.setTextColor(GxEPD_WHITE);
    } else {
      display.setTextColor(GxEPD_BLACK);
    }

    uint16_t iconColor = selected ? GxEPD_WHITE : GxEPD_BLACK;
    int textX = 22;
    if (i <= 4) {
      drawHomeIcon(i, 20, y + 3, iconColor);
      textX = 50;
    }

    display.setTextSize(2);
    display.setCursor(textX, y + 3);
    display.print(homeItems[i]);

    if (i == 5) {
      display.setTextSize(1);
      String n = String(notificationCount);
      int nx = display.width() - 28 - n.length() * 6;
      display.setCursor(nx, y + 7);
      display.print(n);
    }
  }
  display.setTextColor(GxEPD_BLACK);
}

void drawFooter(const char* text) {
  display.drawFastHLine(0, display.height() - 25, display.width(), GxEPD_BLACK);
  display.setTextSize(1);
  display.setCursor(10, display.height() - 9);
  display.print(text);
}

void drawWorkoutTimer() {
  if (!workoutTimerRunning) return;
  String t = String("TIME ") + workoutTimerText();
  display.setTextColor(GxEPD_WHITE);
  display.setTextSize(1);
  int x = (display.width() - (int)t.length() * 6) / 2;
  display.setCursor(x, 11);
  display.print(t);
  display.setTextColor(GxEPD_BLACK);
}

void drawMenu(const char* const* items, int count, int selected, int startY = 48) {
  const int rowH = 34;
  int first = 0;
  int visible = max(1, (display.height() - 26 - startY) / rowH);
  if (selected >= visible) first = selected - visible + 1;
  for (int row = 0, i = first; i < count && row < visible; i++, row++) {
    int y = startY + row * rowH;
    if (i == selected) {
      display.fillRoundRect(10, y - 5, display.width() - 20, 29, 5, GxEPD_BLACK);
      display.setTextColor(GxEPD_WHITE);
    } else display.setTextColor(GxEPD_BLACK);
    display.setTextSize(2);
    display.setCursor(22, y + 15);
    display.print(items[i]);
  }
  display.setTextColor(GxEPD_BLACK);
}

void drawWrapped(const String& text, int x, int y, int maxChars, int lineHeight, int maxLines) {
  int line = 0;
  int pos = 0;
  while (pos < (int)text.length() && line < maxLines) {
    int end = min(pos + maxChars, (int)text.length());
    if (end < (int)text.length()) {
      int space = text.lastIndexOf(' ', end);
      if (space > pos + maxChars / 2) end = space;
    }
    String chunk = text.substring(pos, end);
    chunk.trim();
    display.setCursor(x, y + line * lineHeight);
    display.print(chunk);
    pos = end;
    while (pos < (int)text.length() && text[pos] == ' ') pos++;
    line++;
  }
}


const char* categoryName(WorkoutCategory category) {
  if (category == CAT_PUSH) return "PUSH";
  if (category == CAT_BACK) return "BACK";
  return "LEGS";
}

int categoryExerciseCount(WorkoutCategory category) {
  int count = 0;
  for (int i = 0; i < EXERCISE_COUNT; i++) if (exercises[i].category == category) count++;
  return count;
}

int categoryExerciseAt(WorkoutCategory category, int position) {
  int found = 0;
  for (int i = 0; i < EXERCISE_COUNT; i++) {
    if (exercises[i].category != category) continue;
    if (found == position) return i;
    found++;
  }
  return -1;
}

int routineExerciseCount(WorkoutCategory category) {
  int count = 0;
  for (int i = 0; i < EXERCISE_COUNT; i++) {
    if (exercises[i].category == category && routineRank[i] > 0) count++;
  }
  return count;
}

int routineExerciseAt(WorkoutCategory category, int position) {
  // position is zero based. Rank is one based and preserves the exact order items
  // were added to the routine, independent of the master exercise list order.
  int wantedRank = position + 1;
  for (int i = 0; i < EXERCISE_COUNT; i++) {
    if (exercises[i].category == category && routineRank[i] == wantedRank) return i;
  }
  return -1;
}

void initializeDefaultRoutineOrder() {
  for (int c = CAT_PUSH; c <= CAT_LEGS; c++) {
    int rank = 1;
    for (int i = 0; i < EXERCISE_COUNT; i++) {
      if (exercises[i].category == (WorkoutCategory)c && exercises[i].inRoutine) routineRank[i] = rank++;
      else if (exercises[i].category == (WorkoutCategory)c) routineRank[i] = 0;
    }
  }
}

void compactRoutineRanks(WorkoutCategory category) {
  int next = 1;
  int total = routineExerciseCount(category);
  for (int wanted = 1; wanted <= total + 1; wanted++) {
    for (int i = 0; i < EXERCISE_COUNT; i++) {
      if (exercises[i].category == category && routineRank[i] == wanted) {
        routineRank[i] = next++;
        break;
      }
    }
  }
}

void toggleRoutineExercise(int exerciseIndex) {
  if (exerciseIndex < 0 || exerciseIndex >= EXERCISE_COUNT) return;
  WorkoutCategory category = exercises[exerciseIndex].category;
  if (routineRank[exerciseIndex] > 0) {
    routineRank[exerciseIndex] = 0;
    exercises[exerciseIndex].inRoutine = false;
    compactRoutineRanks(category);
  } else {
    int maxRank = 0;
    for (int i = 0; i < EXERCISE_COUNT; i++) {
      if (exercises[i].category == category) maxRank = max(maxRank, routineRank[i]);
    }
    routineRank[exerciseIndex] = maxRank + 1;
    exercises[exerciseIndex].inRoutine = true;
  }
  saveWorkoutData();
}

void stopWorkoutTimer() {
  workoutTimerRunning = false;
  workoutStartedAt = 0;
  lastWorkoutTimerBucket = 0;
  routineActive = false;
  routinePosition = -1;
}

String workoutTimerText() {
  if (!workoutTimerRunning) return "00:00";
  uint32_t totalSeconds = (millis() - workoutStartedAt) / 1000UL;
  uint32_t hours = totalSeconds / 3600UL;
  uint32_t minutes = (totalSeconds % 3600UL) / 60UL;
  uint32_t seconds = totalSeconds % 60UL;
  char buf[12];
  if (hours) snprintf(buf, sizeof(buf), "%lu:%02lu:%02lu", (unsigned long)hours, (unsigned long)minutes, (unsigned long)seconds);
  else snprintf(buf, sizeof(buf), "%02lu:%02lu", (unsigned long)minutes, (unsigned long)seconds);
  return String(buf);
}

String weightLabel(const Exercise& ex, int weight) {
  if (weight == 0 && ex.bodyweightAllowed) return "BW";
  return String(weight) + " lb";
}

void drawWheel(const char* top, const char* right, const char* bottom, const char* left, int selected, const char* center) {
  const int cx = 208;
  const int cy = 128;
  display.drawCircle(cx, cy, 42, GxEPD_BLACK);
  display.drawCircle(cx, cy, 43, GxEPD_BLACK);
  display.setTextSize(2);
  int tw = strlen(center) * 12;
  display.setCursor(cx - tw / 2, cy + 6);
  display.print(center);

  struct WheelItem { const char* text; int x; int y; int w; };
  WheelItem items[4] = {
    {top,    140, 54, 136},
    {right,  288, 121, 122},
    {bottom, 140, 197, 136},
    {left,     6, 121, 122}
  };
  for (int i = 0; i < 4; i++) {
    int textSize = ((int)strlen(items[i].text) * 12 > items[i].w - 4) ? 1 : 2;
    int charW = textSize == 1 ? 6 : 12;
    int textW = strlen(items[i].text) * charW;
    int x = items[i].x + (items[i].w - textW) / 2;
    if (i == selected) {
      display.fillRoundRect(items[i].x, items[i].y - 17, items[i].w, 28, 5, GxEPD_BLACK);
      display.setTextColor(GxEPD_WHITE);
    }
    display.setTextSize(textSize);
    display.setCursor(max(items[i].x + 2, x), items[i].y + (textSize == 1 ? 1 : 3));
    display.print(items[i].text);
    display.setTextColor(GxEPD_BLACK);
  }
  display.drawLine(cx, cy - 44, cx, 82, GxEPD_BLACK);
  display.drawLine(cx + 44, cy, 286, cy, GxEPD_BLACK);
  display.drawLine(cx, cy + 44, cx, 184, GxEPD_BLACK);
  display.drawLine(cx - 44, cy, 130, cy, GxEPD_BLACK);
}

void beginExercise(int exerciseIndex, bool fromRoutine) {
  if (exerciseIndex < 0 || exerciseIndex >= EXERCISE_COUNT) return;
  activeExerciseIndex = exerciseIndex;
  Exercise& ex = exercises[exerciseIndex];
  activeCategory = ex.category;
  currentSets = ex.lastSets > 0 ? ex.lastSets : 3;
  currentReps = ex.lastReps > 0 ? ex.lastReps : 8;
  currentWeight = ex.lastWeight;
  currentFinalReps = exerciseLastSetReps[exerciseIndex] > 0 ? exerciseLastSetReps[exerciseIndex] : currentReps;
  currentFinalWeight = exerciseLastSetReps[exerciseIndex] > 0 ? exerciseLastSetWeight[exerciseIndex] : currentWeight;
  logField = 0;
  if (!workoutTimerRunning) {
    workoutTimerRunning = true;
    workoutStartedAt = millis();
    lastWorkoutTimerBucket = 0;
  }
  if (!fromRoutine) {
    routineActive = false;
    routinePosition = -1;
  }
  currentScreen = SCREEN_WORKOUT_LOG;
}

void startRoutine(WorkoutCategory category) {
  int count = routineExerciseCount(category);
  if (count <= 0) {
    editingRoutine = true;
    routineEditIndex = 0;
    currentScreen = SCREEN_WORKOUT_ROUTINE_EDIT;
    return;
  }

  activeCategory = category;
  routineActive = true;
  routinePosition = 0;
  lastWorkoutDurationSeconds = 0;
  lastWorkoutExerciseCount = count;

  workoutTimerRunning = true;
  workoutStartedAt = millis();
  lastWorkoutTimerBucket = 0;

  int firstExercise = routineExerciseAt(category, routinePosition);
  if (firstExercise >= 0) beginExercise(firstExercise, true);
}

void finishRoutine() {
  if (workoutTimerRunning && workoutStartedAt > 0) {
    lastWorkoutDurationSeconds = (millis() - workoutStartedAt) / 1000UL;
  }
  workoutTimerRunning = false;
  workoutStartedAt = 0;
  lastWorkoutTimerBucket = 0;
  routineActive = false;
  routinePosition = -1;
  currentScreen = SCREEN_WORKOUT_COMPLETE;
}

void drawCurrentScreen() {
  display.fillScreen(GxEPD_WHITE);

  switch (currentScreen) {
    case SCREEN_HOME: {
      drawHeader("INK");
      drawHomeMenu();
      drawFooter("Move: joystick   Select: press   Sleep: hold");
      break;
    }

    case SCREEN_GOALS: {
      drawHeader("TODAY");
      if (!goalCount) {
        display.setTextSize(2);
        display.setCursor(16, 78); display.print("No goals yet.");
        display.setTextSize(1);
        display.setCursor(16, 106); display.print("Press to open Sync Mode and add them from your phone.");
      } else {
        int first = min(max(0, selectedIndex - 3), max(0, goalCount - 5));
        int y = 58;
        for (int i = first; i < goalCount && i < first + 5; i++, y += 27) {
          bool selected = i == selectedIndex;
          if (selected) display.drawRoundRect(7, y - 14, 401, 23, 4, GxEPD_BLACK);
          display.drawRect(15, y - 9, 13, 13, GxEPD_BLACK);
          if (goals[i].done) {
            display.drawLine(17, y - 3, 21, y + 2, GxEPD_BLACK);
            display.drawLine(21, y + 2, 27, y - 7, GxEPD_BLACK);
          }
          display.setTextSize(1);
          display.setCursor(38, y + 1);
          String t = goals[i].text;
          if (t.length() > 57) t = t.substring(0, 54) + "...";
          display.print(t);
        }
      }
      bool clearSelected = selectedIndex == goalCount;
      if (clearSelected) { display.fillRoundRect(258, 182, 150, 27, 5, GxEPD_BLACK); display.setTextColor(GxEPD_WHITE); }
      else display.drawRoundRect(258, 182, 150, 27, 5, GxEPD_BLACK);
      display.setTextSize(1); display.setCursor(274, 199); display.print("CLEAR COMPLETED");
      display.setTextColor(GxEPD_BLACK);
      drawFooter("Up/down: navigate   Press: check / clear   Left: back");
      break;
    }

    case SCREEN_READER_LIST: {
      drawHeader("READER");
      if (!bookCount) {
        display.setTextSize(2);
        display.setCursor(18, 80);
        display.print("No books yet.");
        display.setTextSize(1);
        display.setCursor(18, 110);
        display.print("Press to open Sync Mode and upload a .txt book.");
      } else {
        int first = max(0, selectedIndex - 4);
        int y = 60;
        for (int i = first; i < bookCount && i < first + 5; i++, y += 32) {
          if (i == selectedIndex) {
            display.fillRoundRect(10, y - 17, display.width() - 20, 28, 4, GxEPD_BLACK);
            display.setTextColor(GxEPD_WHITE);
          }
          display.setTextSize(1);
          display.setCursor(22, y);
          String name = bookNames[i];
          if (name.length() > 55) name = name.substring(0, 52) + "...";
          display.print(name);
          display.setTextColor(GxEPD_BLACK);
        }
      }
      drawFooter("Press: open   Left: back");
      break;
    }

    case SCREEN_READER_PAGE: {
      String title = currentBook >= 0 ? bookNames[currentBook] : "BOOK";
      drawHeader(title.c_str());
      display.setTextSize(1);
      drawWrapped(readerPageText, 12, 56, 64, 16, readerMessage.length() ? 8 : 9);
      if (readerMessage.length()) {
        display.fillRect(8, 184, 400, 24, GxEPD_WHITE);
        display.drawRoundRect(8, 184, 400, 24, 4, GxEPD_BLACK);
        display.setCursor(14, 200);
        String msg = readerMessage;
        if (msg.length() > 63) msg = msg.substring(0, 60) + "...";
        display.print(msg);
      }
      drawFooter("Left/right: page   Down: exit book   Press: tools");
      break;
    }

    case SCREEN_READER_TOOLS: {
      drawHeader("READER TOOLS");
      drawWheel("BOOKMARK", "BOOKMARKS", isCurrentBookBible() ? "BIBLE LOOKUP" : "CHAPTER LOOKUP", "BACK", -1, "READ");
      drawFooter("Push a direction to select");
      break;
    }

    case SCREEN_READER_BOOKMARKS: {
      drawHeader("BOOKMARKS");
      if (!readerBookmarkCount) {
        display.setTextSize(2);
        display.setCursor(18, 88);
        display.print("No bookmarks yet.");
        display.setTextSize(1);
        display.setCursor(18, 116);
        display.print("Reader Tools > Bookmark saves the current page.");
      } else {
        String path = "/books/" + bookNames[currentBook];
        File bf = storageFS->open(path, FILE_READ);
        uint32_t size = bf ? bf.size() : 0;
        if (bf) bf.close();
        int first = max(0, readerBookmarkIndex - 4);
        int y = 62;
        for (int i = first; i < readerBookmarkCount && i < first + 5; i++, y += 31) {
          if (i == readerBookmarkIndex) display.fillRoundRect(9, y - 16, display.width() - 18, 27, 4, GxEPD_BLACK);
          display.setTextColor(i == readerBookmarkIndex ? GxEPD_WHITE : GxEPD_BLACK);
          display.setTextSize(1);
          display.setCursor(20, y);
          display.print("Bookmark "); display.print(i + 1);
          if (size) {
            int pct = min(100, (int)((readerBookmarks[i] * 100ULL) / size));
            display.setCursor(375, y); display.print(pct); display.print("%");
          }
        }
        display.setTextColor(GxEPD_BLACK);
      }
      drawFooter("Up/down: choose   Press: open   Right: delete   Left: back");
      break;
    }

    case SCREEN_BIBLE_LOOKUP: {
      bool bible = isCurrentBookBible();
      drawHeader(bible ? "BIBLE LOOKUP" : "CHAPTER LOOKUP");
      if (bible) {
        const int xs[4] = {8, 160, 250, 340};
        const int ws[4] = {144, 82, 82, 68};
        const char* labels[4] = {"BOOK", "CHAPTER", "VERSE", "GO"};
        for (int i = 0; i < 4; i++) {
          if (i == bibleLookupField) display.fillRoundRect(xs[i], 78, ws[i], 68, 6, GxEPD_BLACK);
          else display.drawRoundRect(xs[i], 78, ws[i], 68, 6, GxEPD_BLACK);
          display.setTextColor(i == bibleLookupField ? GxEPD_WHITE : GxEPD_BLACK);
          display.setTextSize(1); display.setCursor(xs[i] + 6, 96); display.print(labels[i]);
          if (i == 0) {
            String b = bibleBooks[bibleBookIndex]; if (b.length() > 20) b = b.substring(0, 20);
            display.setCursor(xs[i] + 6, 124); display.print(b);
          } else if (i == 1) { display.setTextSize(2); display.setCursor(xs[i] + 27, 127); display.print(bibleChapter); }
          else if (i == 2) { display.setTextSize(2); display.setCursor(xs[i] + 26, 127); display.print(bibleVerse); }
          else { display.setTextSize(2); display.setCursor(xs[i] + 18, 127); display.print("GO"); }
        }
        display.setTextColor(GxEPD_BLACK); display.setTextSize(1);
        String ref = String(bibleBooks[bibleBookIndex]) + " " + String(bibleChapter) + ":" + String(bibleVerse);
        display.setCursor(12, 169); display.print("Find: "); display.print(ref);
      } else {
        const int x1 = 52, x2 = 244;
        if (bibleLookupField == 0) display.fillRoundRect(x1, 78, 150, 78, 6, GxEPD_BLACK);
        else display.drawRoundRect(x1, 78, 150, 78, 6, GxEPD_BLACK);
        display.setTextColor(bibleLookupField == 0 ? GxEPD_WHITE : GxEPD_BLACK);
        display.setTextSize(1); display.setCursor(x1 + 12, 99); display.print("CHAPTER");
        display.setTextSize(3); display.setCursor(x1 + 55, 140); display.print(bibleChapter);
        if (bibleLookupField == 1) display.fillRoundRect(x2, 78, 120, 78, 6, GxEPD_BLACK);
        else display.drawRoundRect(x2, 78, 120, 78, 6, GxEPD_BLACK);
        display.setTextColor(bibleLookupField == 1 ? GxEPD_WHITE : GxEPD_BLACK);
        display.setTextSize(1); display.setCursor(x2 + 12, 99); display.print("FIND");
        display.setTextSize(3); display.setCursor(x2 + 37, 140); display.print("GO");
        display.setTextColor(GxEPD_BLACK); display.setTextSize(1);
        display.setCursor(12, 174); display.print("Looks for a heading such as Chapter "); display.print(bibleChapter);
      }
      if (bibleLookupMessage.length()) {
        display.setTextSize(1); display.setCursor(12, 197);
        String msg = bibleLookupMessage; if (msg.length() > 64) msg = msg.substring(0, 61) + "..."; display.print(msg);
      }
      drawFooter("Left/right: field   Up/down: change   Press: next/go");
      break;
    }

    case SCREEN_WORKOUT_HUB: {
      drawHeader("WORKOUT");
      drawWorkoutTimer();
      drawWheel("WORKOUT", "ADD EXERCISE", "HISTORY", "EXIT", -1, "GYM");
      drawFooter("Push a direction to select");
      break;
    }

    case SCREEN_WORKOUT_CATEGORY: {
      drawHeader(editingRoutine ? "ADD / ROUTINE" : "CHOOSE WORKOUT");
      drawWorkoutTimer();
      drawWheel("PUSH", "BACK", "LEGS", "EXIT", -1, editingRoutine ? "EDIT" : "START");
      drawFooter("Push a direction to select");
      break;
    }

    case SCREEN_WORKOUT_EXERCISES: {
      String title = String(categoryName(activeCategory)) + " WORKOUT";
      drawHeader(title.c_str());
      drawWorkoutTimer();
      int categoryCount = categoryExerciseCount(activeCategory);
      int total = categoryCount + 1;
      int first = max(0, exerciseListIndex - 3);
      int y = 56;
      for (int row = 0, item = first; item < total && row < 5; row++, item++, y += 37) {
        if (item == exerciseListIndex) {
          display.fillRoundRect(8, y - 17, display.width() - 16, 31, 4, GxEPD_BLACK);
          display.setTextColor(GxEPD_WHITE);
        }
        display.setTextSize(1);
        display.setCursor(18, y);
        if (item == 0) {
          display.print("START ROUTINE  (");
          display.print(routineExerciseCount(activeCategory));
          display.print(" exercises)");
        } else {
          int idx = categoryExerciseAt(activeCategory, item - 1);
          if (idx >= 0) {
            Exercise& ex = exercises[idx];
            display.print(ex.name);
            display.setCursor(210, y);
            display.print("PB ");
            if (ex.pbWeight > 0) { display.print(ex.pbWeight); display.print("lb"); } else display.print("--");
            display.setCursor(292, y);
            display.print("Last ");
            if (ex.lastSets > 0) {
              display.print(ex.lastSets); display.print("x"); display.print(ex.lastReps); display.print(" ");
              display.print(weightLabel(ex, ex.lastWeight));
            } else display.print("--");
          }
        }
        display.setTextColor(GxEPD_BLACK);
      }
      drawFooter("Up/down: browse   Press: open   Left: categories");
      break;
    }

    case SCREEN_WORKOUT_ROUTINE_EDIT: {
      String title = String("EDIT ") + categoryName(activeCategory) + " ROUTINE";
      drawHeader(title.c_str());
      drawWorkoutTimer();
      int count = categoryExerciseCount(activeCategory);
      int first = max(0, routineEditIndex - 3);
      int y = 58;
      for (int row = 0, pos = first; pos < count && row < 5; row++, pos++, y += 37) {
        int idx = categoryExerciseAt(activeCategory, pos);
        if (idx < 0) continue;
        Exercise& ex = exercises[idx];
        if (pos == routineEditIndex) display.drawRoundRect(7, y - 17, display.width() - 14, 31, 4, GxEPD_BLACK);
        display.drawRect(18, y - 10, 16, 16, GxEPD_BLACK);
        if (ex.inRoutine) {
          display.fillRect(22, y - 6, 8, 8, GxEPD_BLACK);
        }
        display.setTextSize(1);
        display.setCursor(46, y + 1);
        display.print(ex.name);
        display.setCursor(340, y + 1);
        if (routineRank[idx] > 0) {
          display.print("#"); display.print(routineRank[idx]);
        } else display.print("optional");
      }
      drawFooter("Press: add/remove (order added = workout order)   Left: back");
      break;
    }

    case SCREEN_WORKOUT_COMPLETE: {
      drawHeader("WORKOUT COMPLETE");
      display.setTextSize(1);
      display.setCursor(146, 68); display.print(categoryName(activeCategory));
      display.setCursor(145, 84); display.print(lastWorkoutExerciseCount); display.print(" exercises");

      uint32_t totalSeconds = lastWorkoutDurationSeconds;
      uint32_t hours = totalSeconds / 3600UL;
      uint32_t minutes = (totalSeconds % 3600UL) / 60UL;
      uint32_t seconds = totalSeconds % 60UL;
      char timeBuf[16];
      if (hours > 0) snprintf(timeBuf, sizeof(timeBuf), "%lu:%02lu:%02lu", (unsigned long)hours, (unsigned long)minutes, (unsigned long)seconds);
      else snprintf(timeBuf, sizeof(timeBuf), "%02lu:%02lu", (unsigned long)minutes, (unsigned long)seconds);

      display.drawRoundRect(92, 105, 232, 72, 8, GxEPD_BLACK);
      display.setTextSize(1); display.setCursor(181, 124); display.print("TOTAL TIME");
      display.setTextSize(3); display.setCursor(hours > 0 ? 126 : 145, 162); display.print(timeBuf);
      drawFooter("Press, left, or down: workout menu");
      break;
    }

    case SCREEN_WORKOUT_LOG: {
      Exercise& ex = exercises[activeExerciseIndex];
      drawHeader(ex.name);
      drawWorkoutTimer();
      display.setTextSize(1);
      display.setCursor(10, 53); display.print("PB "); if (ex.pbWeight > 0) { display.print(ex.pbWeight); display.print("lb"); } else display.print("--");
      display.setCursor(86, 53); display.print("LAST ");
      if (ex.lastSets > 0) { display.print(ex.lastSets); display.print("x"); display.print(ex.lastReps); display.print(" @ "); display.print(weightLabel(ex, ex.lastWeight)); } else display.print("--");
      if (exerciseLastSetReps[activeExerciseIndex] > 0) {
        display.setCursor(280, 53); display.print("FINAL "); display.print(exerciseLastSetReps[activeExerciseIndex]); display.print(" @ "); display.print(weightLabel(ex, exerciseLastSetWeight[activeExerciseIndex]));
      }
      const int topY = 66, topH = 62;
      const int topX[3] = {8, 144, 280};
      const int topW[3] = {128, 128, 128};
      const char* labels[3] = {"SETS", "REPS", "WEIGHT"};
      for (int i = 0; i < 3; i++) {
        if (i == logField) display.fillRoundRect(topX[i], topY, topW[i], topH, 6, GxEPD_BLACK); else display.drawRoundRect(topX[i], topY, topW[i], topH, 6, GxEPD_BLACK);
        display.setTextColor(i == logField ? GxEPD_WHITE : GxEPD_BLACK); display.setTextSize(1); display.setCursor(topX[i] + 9, topY + 17); display.print(labels[i]);
        if (i == 0) { display.setTextSize(3); display.setCursor(topX[i] + 50, topY + 50); display.print(currentSets); }
        if (i == 1) { display.setTextSize(3); display.setCursor(topX[i] + 45, topY + 50); display.print(currentReps); }
        if (i == 2) { String w = weightLabel(ex, currentWeight); display.setTextSize(w.length() > 7 ? 1 : 2); display.setCursor(topX[i] + 20, topY + 48); display.print(w); }
      }
      display.setTextColor(GxEPD_BLACK); display.setTextSize(1); display.setCursor(10, 144); display.print("LAST SET");
      const int sy = 150; const int sx[2] = {8, 128}; const int sw[2] = {112, 122}; const char* sl[2] = {"REPS", "WEIGHT"};
      for (int j = 0; j < 2; j++) {
        int field = j + 3;
        if (field == logField) display.fillRoundRect(sx[j], sy, sw[j], 54, 5, GxEPD_BLACK); else display.drawRoundRect(sx[j], sy, sw[j], 54, 5, GxEPD_BLACK);
        display.setTextColor(field == logField ? GxEPD_WHITE : GxEPD_BLACK); display.setTextSize(1); display.setCursor(sx[j] + 8, sy + 16); display.print(sl[j]);
        if (field == 3) { display.setTextSize(2); display.setCursor(sx[j] + 45, sy + 43); display.print(currentFinalReps); }
        else { String fw = weightLabel(ex, currentFinalWeight); display.setTextSize(fw.length() > 7 ? 1 : 2); display.setCursor(sx[j] + 16, sy + 43); display.print(fw); }
      }
      if (logField == 5) { display.fillRoundRect(262, 144, 146, 60, 7, GxEPD_BLACK); display.setTextColor(GxEPD_WHITE); }
      else { display.setTextColor(GxEPD_BLACK); display.drawRoundRect(262, 144, 146, 60, 7, GxEPD_BLACK); }
      display.setTextSize(3); display.setCursor(302, 185); display.print("LOG"); display.setTextColor(GxEPD_BLACK);
      drawFooter("Left/right: field   Up/down: change   Press: next/log");
      break;
    }

    case SCREEN_WORKOUT_HISTORY: {
      drawHeader("WORKOUT HISTORY");
      drawWorkoutTimer();
      if (!workoutHistoryCount) {
        display.setTextSize(2);
        display.setCursor(18, 86); display.print("No workouts logged yet.");
        display.setTextSize(1);
        display.setCursor(18, 118); display.print("Your recent exercise entries will show here.");
      } else {
        int first = max(0, selectedIndex - 3);
        int y = 57;
        for (int row = 0, i = first; i < workoutHistoryCount && row < 4; row++, i++, y += 39) {
          HistoryEntry& h = workoutHistory[i];
          if (i == selectedIndex) display.drawRoundRect(7, y - 15, display.width() - 14, 34, 4, GxEPD_BLACK);
          display.setTextSize(1);
          display.setCursor(17, y);
          display.print(exercises[h.exerciseIndex].name);
          display.setCursor(260, y);
          display.print(h.sets); display.print("x"); display.print(h.reps); display.print(" @ ");
          display.print(weightLabel(exercises[h.exerciseIndex], h.weight));
          if (h.finalReps > 0) {
            display.setCursor(260, y + 11);
            display.print("last "); display.print(h.finalReps); display.print(" @ ");
            display.print(weightLabel(exercises[h.exerciseIndex], h.finalWeight));
          }
        }
      }
      drawFooter("Press: repeat exercise   Left: back");
      break;
    }

    case SCREEN_PHOTO_HUB: {
      drawHeader("PHOTOS");
      drawWheel("CAMERA", "GALLERY", "PHONE SYNC", "EXIT", -1, "PHOTO");
      drawFooter("Push a direction to select");
      break;
    }

    case SCREEN_CAMERA: {
      drawPhotoBitmap("CAMERA");
      break;
    }

    case SCREEN_GALLERY: {
      drawHeader("PHOTO GALLERY");
      if (!photoCount) {
        display.setTextSize(2);
        display.setCursor(45, 90); display.print("No photos yet.");
        display.setTextSize(1);
        display.setCursor(45, 120); display.print("Open Camera and press the joystick to take one.");
      } else {
        int first = max(0, photoIndex - 4);
        int y = 58;
        for (int row = 0, i = first; i < photoCount && row < 5; row++, i++, y += 32) {
          if (i == photoIndex) display.drawRoundRect(8, y - 15, display.width() - 16, 27, 4, GxEPD_BLACK);
          display.setTextSize(1);
          display.setCursor(20, y); display.print(photoNames[i]);
          display.setCursor(300, y);
          if (screensaverPhoto == photoNames[i]) display.print("screensaver");
          else if (i == 0) display.print("newest");
        }
      }
      drawFooter("Up/down: browse   Press: view   Left: back");
      break;
    }

    case SCREEN_PHOTO_VIEW: {
      const char* title = (photoCount && photoIndex < photoCount) ? photoNames[photoIndex].c_str() : "PHOTO";
      drawPhotoBitmap(title);
      break;
    }

    case SCREEN_NOTIFICATIONS: {
      drawHeader("NOTIFICATIONS");
      if (!notificationCount) {
        display.setTextSize(2); display.setCursor(16, 80); display.print("Nothing new.");
        display.setTextSize(1); display.setCursor(16, 108); display.print("Use Sync Mode to send a note to the device.");
      } else {
        int first = min(max(0, selectedIndex - 3), max(0, notificationCount - 4));
        int y = 58;
        for (int row = 0, i = first; i < notificationCount && row < 4; row++, i++, y += 31) {
          if (i == selectedIndex) display.drawRoundRect(7, y - 15, 401, 27, 4, GxEPD_BLACK);
          display.setTextSize(1); display.setCursor(16, y);
          String t = notifications[i]; if (t.length() > 62) t = t.substring(0, 59) + "..."; display.print(t);
        }
      }
      bool clearSelected = selectedIndex == notificationCount;
      if (clearSelected) { display.fillRoundRect(244, 177, 164, 31, 5, GxEPD_BLACK); display.setTextColor(GxEPD_WHITE); }
      else display.drawRoundRect(244, 177, 164, 31, 5, GxEPD_BLACK);
      display.setTextSize(1); display.setCursor(264, 197); display.print("CLEAR NOTIFICATIONS"); display.setTextColor(GxEPD_BLACK);
      drawFooter("Up/down: navigate   Press: clear button   Left: back");
      break;
    }

    case SCREEN_SYNC: {
      drawHeader("SYNC MODE");
      display.setTextSize(1);
      display.setCursor(18, 67); display.print("Connect your phone to:");
      display.setTextSize(2);
      display.setCursor(18, 98); display.print(syncSSID);
      display.setTextSize(1);
      display.setCursor(18, 126); display.print("Password: "); display.print(SYNC_PASSWORD);
      display.setCursor(18, 150); display.print("Then open: http://192.168.4.1");
      display.setCursor(18, 178); display.print(sdMounted ? "Storage: microSD" : "Storage: internal flash");
      display.setCursor(18, 202); display.print("Books, goals, notes, and full-color photos.");
      drawFooter("Press or Left: exit sync");
      break;
    }

    case SCREEN_SETTINGS: {
      drawHeader("SETTINGS");
      const char* settingsItems[] = {"Sleep now", "Full refresh", "About"};
      drawMenu(settingsItems, 3, selectedIndex, 70);
      drawFooter("Hold joystick anywhere to sleep");
      break;
    }

    case SCREEN_SERVER: {
      drawHeader("SERVER");
      display.setTextSize(1);
      if (!serverConfigured()) {
        display.setTextSize(2);
        display.setCursor(16, 78); display.print("Not set up yet.");
        display.setTextSize(1);
        display.setCursor(16, 106); display.print("Press to open Sync Mode, then fill in Server dashboard");
        display.setCursor(16, 120); display.print("on your phone: home Wi-Fi, relay address and token.");
        drawFooter("Press: open Sync Mode   Left: back");
        break;
      }

      // Summary line: freshness on the left, counts on the right.
      int sitesUp = 0, sitesTotal = 0, needs = 0;
      for (int i = 0; i < serverLineCount; i++) {
        String kind = pipeField(serverLines[i], 0);
        if (kind == "SITE") { sitesTotal++; if (pipeField(serverLines[i], 2) == "OK") sitesUp++; }
        else if (kind == "NEED") needs++;
      }
      display.setCursor(10, 58);
      if (serverMessage.length()) display.print(serverMessage);
      else if (serverHasData) { display.print("Updated "); display.print(serverUpdatedAt); }
      if (serverHasData) {
        String summary = String(sitesUp) + "/" + String(sitesTotal) + " sites up   " + String(needs) + " need you";
        display.setCursor(display.width() - 10 - summary.length() * 6, 58);
        display.print(summary);
      }
      display.drawFastHLine(8, 66, display.width() - 16, GxEPD_BLACK);

      int y = 80;
      for (int row = 0, i = serverScroll; i < serverLineCount && row < SERVER_VISIBLE_ROWS; row++, i++, y += 13) {
        const String& line = serverLines[i];
        String kind = pipeField(line, 0);
        String name = pipeField(line, 1);
        if (kind == "SITE") {
          bool up = pipeField(line, 2) == "OK";
          if (up) display.fillCircle(16, y - 3, 3, GxEPD_BLACK);
          else { display.drawLine(13, y - 6, 19, y, GxEPD_BLACK); display.drawLine(13, y, 19, y - 6, GxEPD_BLACK); }
          display.setCursor(26, y); display.print(name);
          display.setCursor(150, y); display.print(up ? "up  " : "DOWN  "); display.print(pipeField(line, 3));
        } else if (kind == "RUN") {
          bool running = pipeField(line, 2) == "running";
          if (running) display.fillTriangle(13, y - 7, 13, y + 1, 19, y - 3, GxEPD_BLACK);
          else display.drawFastHLine(13, y - 3, 7, GxEPD_BLACK);
          display.setCursor(26, y); display.print(name);
          String detail = pipeField(line, 3);
          if (detail.length() > 43) detail = detail.substring(0, 40) + "...";
          display.setCursor(150, y); display.print(detail);
        } else if (kind == "NEED") {
          display.drawRect(12, y - 8, 9, 10, GxEPD_BLACK);
          display.drawFastVLine(16, y - 6, 4, GxEPD_BLACK);
          display.drawPixel(16, y - 1, GxEPD_BLACK);
          String text = name + ": " + pipeField(line, 2);
          if (text.length() > 63) text = text.substring(0, 60) + "...";
          display.setCursor(26, y); display.print(text);
        }
      }
      if (serverLineCount > SERVER_VISIBLE_ROWS) {
        // Scroll position marker on the right edge.
        int trackH = SERVER_VISIBLE_ROWS * 13;
        int thumbH = max(8, trackH * SERVER_VISIBLE_ROWS / serverLineCount);
        int thumbY = 70 + (trackH - thumbH) * serverScroll / max(1, serverLineCount - SERVER_VISIBLE_ROWS);
        display.fillRect(display.width() - 5, thumbY, 3, thumbH, GxEPD_BLACK);
      }
      drawFooter("Press: ask Claude   Right: refresh   Up/down: scroll   Left: back");
      break;
    }

    case SCREEN_SERVER_ASK: {
      drawHeader("ASK CLAUDE");
      const char* labels[SERVER_MAX_ASKS];
      for (int i = 0; i < serverAskCount; i++) labels[i] = serverAskLabels[i].c_str();
      drawMenu(labels, serverAskCount, selectedIndex, 52);
      drawFooter("Up/down: choose   Press: ask   Left: back");
      break;
    }

    case SCREEN_SERVER_ANSWER: {
      drawHeader("CLAUDE");
      display.setTextSize(1);
      display.setCursor(10, 58); display.print(serverAnswerTitle);
      display.drawFastHLine(8, 66, display.width() - 16, GxEPD_BLACK);
      int first = serverAnswerPage * ANSWER_LINES_PER_PAGE;
      for (int row = 0; row < ANSWER_LINES_PER_PAGE && first + row < serverAnswerLineCount; row++) {
        display.setCursor(10, 80 + row * 12);
        display.print(serverAnswerLines[first + row]);
      }
      int pages = max(1, (serverAnswerLineCount + ANSWER_LINES_PER_PAGE - 1) / ANSWER_LINES_PER_PAGE);
      String footer = "Page " + String(serverAnswerPage + 1) + "/" + String(pages) + "   Right: next   Left: back   Press: questions";
      drawFooter(footer.c_str());
      break;
    }

    case SCREEN_ABOUT: {
      drawHeader("ABOUT");
      display.setTextSize(2);
      display.setCursor(18, 74); display.print("Ink Handheld v0.6");
      display.setTextSize(1);
      display.setCursor(18, 108); display.print("XIAO ESP32S3 Sense");
      display.setCursor(18, 130); display.print("3.7 inch 416x240 e-paper");
      display.setCursor(18, 152); display.print("Workout, camera, WiFi sync, server dashboard");
      display.setCursor(18, 182); display.print(sdMounted ? "Book storage: microSD" : "Book storage: LittleFS");
      drawFooter("Press or Left: back");
      break;
    }
  }
}

void render(bool forceFull) {
  // A full waveform is more disruptive, so use it less frequently.
  // Partial updates are used for ordinary navigation; clear ghosting with a
  // full refresh after 30 partial updates, or whenever explicitly forced.
  bool full = forceFull || fullRefreshCountdown <= 0;
  if (full) {
    display.setFullWindow();
    fullRefreshCountdown = 30;
  } else {
    display.setPartialWindow(0, 0, display.width(), display.height());
    fullRefreshCountdown--;
  }

  display.firstPage();
  do {
    drawCurrentScreen();
  } while (display.nextPage());
}

// -----------------------------------------------------------------------------
// DEEP SLEEP / "POWER" BUTTON BEHAVIOR
// -----------------------------------------------------------------------------
void enterDeepSleep() {
  if (syncModeActive) stopSyncMode();

  bool haveScreensaver = loadScreensaverThumbnail();
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    display.setTextColor(GxEPD_BLACK);
    if (haveScreensaver && photoBWValid) {
      // E-paper keeps this image visible with zero display refresh power during sleep.
      display.drawBitmap(8, 36, photoBW, PHOTO_BW_W, PHOTO_BW_H, GxEPD_BLACK);
    } else {
      display.setTextSize(2);
      display.setCursor(58, 112);
      display.print("Sleeping");
      display.setTextSize(1);
      display.setCursor(58, 143);
      display.print("Press joystick to wake");
    }
  } while (display.nextPage());

  // Do not use display.hibernate() when RST is absent. powerOff() is safer because
  // hibernation normally needs reset to wake the display controller again.
  display.powerOff();

  WiFi.disconnect(true, true);
  WiFi.mode(WIFI_OFF);

  // Wait for the long-press to be released, otherwise the LOW wake condition would
  // immediately wake the ESP32 again.
  while (digitalRead(JOY_SW) == LOW) delay(10);
  delay(80);

  const gpio_num_t wakePin = GPIO_NUM_3; // XIAO D2
  rtc_gpio_init(wakePin);
  rtc_gpio_set_direction(wakePin, RTC_GPIO_MODE_INPUT_ONLY);
  rtc_gpio_pullup_en(wakePin);
  rtc_gpio_pulldown_dis(wakePin);
  esp_sleep_enable_ext0_wakeup(wakePin, 0); // joystick press pulls SW to GND

  Serial.flush();
  esp_deep_sleep_start();
}

// -----------------------------------------------------------------------------
// FILE HELPERS
// -----------------------------------------------------------------------------
String readTextFile(const String& path, size_t maxBytes) {
  File f = storageFS->open(path, FILE_READ);
  if (!f) return "";
  String out;
  out.reserve(min((size_t)f.size(), maxBytes));
  while (f.available() && out.length() < maxBytes) out += (char)f.read();
  f.close();
  return out;
}

bool writeTextFile(const String& path, const String& contents) {
  File f = storageFS->open(path, FILE_WRITE);
  if (!f) return false;
  f.print(contents);
  f.close();
  return true;
}

void loadGoals() {
  goalCount = 0;
  String raw = readTextFile("/goals.txt", 6000);
  if (!raw.length()) {
    raw = "[ ] Review today's priorities\n[ ] Read for 20 minutes\n[ ] Workout";
    writeTextFile("/goals.txt", raw);
  }

  int start = 0;
  while (start < (int)raw.length() && goalCount < 16) {
    int end = raw.indexOf('\n', start);
    if (end < 0) end = raw.length();
    String line = raw.substring(start, end);
    line.trim();
    if (line.length()) {
      bool done = line.startsWith("[x]") || line.startsWith("[X]");
      if (line.startsWith("[ ]") || done) line = line.substring(3);
      line.trim();
      goals[goalCount++] = {line, done};
    }
    start = end + 1;
  }
  if (selectedIndex >= goalCount) selectedIndex = max(0, goalCount - 1);
}

void saveGoals() {
  String raw;
  for (int i = 0; i < goalCount; i++) {
    raw += goals[i].done ? "[x] " : "[ ] ";
    raw += goals[i].text;
    if (i < goalCount - 1) raw += '\n';
  }
  writeTextFile("/goals.txt", raw);
}

void clearCompletedGoals() {
  int write = 0;
  for (int read = 0; read < goalCount; read++) {
    if (goals[read].done) continue;
    if (write != read) goals[write] = goals[read];
    write++;
  }
  goalCount = write;
  saveGoals();
}

void loadNotifications() {
  notificationCount = 0;
  String raw = readTextFile("/notifications.txt", 4000);
  int start = 0;
  while (start < (int)raw.length() && notificationCount < 8) {
    int end = raw.indexOf('\n', start);
    if (end < 0) end = raw.length();
    String line = raw.substring(start, end);
    line.trim();
    if (line.length()) notifications[notificationCount++] = line;
    start = end + 1;
  }
}

void appendNotification(const String& note) {
  loadNotifications();
  String raw = note;
  for (int i = 0; i < notificationCount && i < 7; i++) {
    raw += '\n';
    raw += notifications[i];
  }
  writeTextFile("/notifications.txt", raw);
  loadNotifications();
}

void clearNotifications() {
  writeTextFile("/notifications.txt", "");
  notificationCount = 0;
}


void saveWorkoutData() {
  String raw;
  raw.reserve(EXERCISE_COUNT * 30);
  for (int i = 0; i < EXERCISE_COUNT; i++) {
    Exercise& ex = exercises[i];
    ex.inRoutine = routineRank[i] > 0;
    raw += String(i) + "," + String(ex.pbWeight) + "," + String(ex.lastSets) + "," +
           String(ex.lastReps) + "," + String(ex.lastWeight) + "," + String(ex.inRoutine ? 1 : 0) +
           "," + String(routineRank[i]) + "," + String(exerciseLastSetReps[i]) + "," + String(exerciseLastSetWeight[i]);
    if (i < EXERCISE_COUNT - 1) raw += '\n';
  }
  writeTextFile("/workout_state.csv", raw);
}

void loadWorkoutData() {
  String raw = readTextFile("/workout_state.csv", 14000);
  if (!raw.length()) {
    saveWorkoutData();
    return;
  }

  bool sawStoredRanks = false;
  int start = 0;
  while (start < (int)raw.length()) {
    int end = raw.indexOf('\n', start);
    if (end < 0) end = raw.length();
    String line = raw.substring(start, end);
    int idx, pb, sets, reps, weight, inRoutine, rank = 0, finalReps = 0, finalWeight = 0;
    int fields = sscanf(line.c_str(), "%d,%d,%d,%d,%d,%d,%d,%d,%d", &idx, &pb, &sets, &reps, &weight, &inRoutine, &rank, &finalReps, &finalWeight);
    if (fields >= 6 && idx >= 0 && idx < EXERCISE_COUNT) {
      exercises[idx].pbWeight = max(0, pb);
      exercises[idx].lastSets = max(0, sets);
      exercises[idx].lastReps = max(0, reps);
      exercises[idx].lastWeight = max(0, weight);
      exercises[idx].inRoutine = inRoutine != 0;
      if (fields >= 7) {
        routineRank[idx] = max(0, rank);
        sawStoredRanks = true;
      }
      if (fields >= 8) exerciseLastSetReps[idx] = max(0, finalReps);
      if (fields >= 9) exerciseLastSetWeight[idx] = max(0, finalWeight);
    }
    start = end + 1;
  }

  if (!sawStoredRanks) {
    for (int c = CAT_PUSH; c <= CAT_LEGS; c++) {
      int rank = 1;
      for (int i = 0; i < EXERCISE_COUNT; i++) {
        if (exercises[i].category == (WorkoutCategory)c && exercises[i].inRoutine) routineRank[i] = rank++;
        else if (exercises[i].category == (WorkoutCategory)c) routineRank[i] = 0;
      }
    }
    saveWorkoutData();
  }
}

void saveWorkoutHistory() {
  String raw;
  raw.reserve(workoutHistoryCount * 20);
  for (int i = 0; i < workoutHistoryCount; i++) {
    HistoryEntry& h = workoutHistory[i];
    raw += String(h.exerciseIndex) + "," + String(h.sets) + "," + String(h.reps) + "," + String(h.weight) +
           "," + String(h.finalReps) + "," + String(h.finalWeight);
    if (i < workoutHistoryCount - 1) raw += '\n';
  }
  writeTextFile("/workout_history.csv", raw);
}

void loadWorkoutHistory() {
  workoutHistoryCount = 0;
  String raw = readTextFile("/workout_history.csv", 8000);
  int start = 0;
  while (start < (int)raw.length() && workoutHistoryCount < 20) {
    int end = raw.indexOf('\n', start);
    if (end < 0) end = raw.length();
    String line = raw.substring(start, end);
    int idx, sets, reps, weight, finalReps = 0, finalWeight = 0;
    int fields = sscanf(line.c_str(), "%d,%d,%d,%d,%d,%d", &idx, &sets, &reps, &weight, &finalReps, &finalWeight);
    if (fields >= 4) {
      if (idx >= 0 && idx < EXERCISE_COUNT) {
        workoutHistory[workoutHistoryCount++] = {idx, max(1, sets), max(1, reps), max(0, weight), max(0, finalReps), max(0, finalWeight)};
      }
    }
    start = end + 1;
  }
  if (selectedIndex >= workoutHistoryCount) selectedIndex = max(0, workoutHistoryCount - 1);
}

void logWorkoutEntry() {
  if (activeExerciseIndex < 0 || activeExerciseIndex >= EXERCISE_COUNT) return;
  Exercise& ex = exercises[activeExerciseIndex];

  ex.lastSets = currentSets;
  ex.lastReps = currentReps;
  ex.lastWeight = currentWeight;
  exerciseLastSetReps[activeExerciseIndex] = currentFinalReps;
  exerciseLastSetWeight[activeExerciseIndex] = currentFinalWeight;
  ex.pbWeight = max(ex.pbWeight, max(currentWeight, currentFinalWeight));
  saveWorkoutData();

  loadWorkoutHistory();
  int keep = min(workoutHistoryCount, 19);
  for (int i = keep; i > 0; i--) workoutHistory[i] = workoutHistory[i - 1];
  workoutHistory[0] = {activeExerciseIndex, currentSets, currentReps, currentWeight, currentFinalReps, currentFinalWeight};
  workoutHistoryCount = min(20, keep + 1);
  saveWorkoutHistory();

  if (routineActive) {
    routinePosition++;
    int count = routineExerciseCount(activeCategory);
    if (routinePosition < count) {
      int nextExercise = routineExerciseAt(activeCategory, routinePosition);
      if (nextExercise >= 0) {
        beginExercise(nextExercise, true);
        return;
      }
    }
    finishRoutine();
    return;
  }

  exerciseListIndex = 1;
  currentScreen = SCREEN_WORKOUT_EXERCISES;
}

void scanBooks() {
  bookCount = 0;
  File dir = storageFS->open("/books");
  if (!dir || !dir.isDirectory()) {
    storageFS->mkdir("/books");
    return;
  }

  File f = dir.openNextFile();
  while (f && bookCount < 24) {
    if (!f.isDirectory()) {
      String name = String(f.name());
      String lower = name;
      lower.toLowerCase();
      if (lower.endsWith(".txt")) {
        int slash = name.lastIndexOf('/');
        if (slash >= 0) name = name.substring(slash + 1);
        bookNames[bookCount++] = name;
      }
    }
    f.close();
    f = dir.openNextFile();
  }
  dir.close();
}

String readerBookmarkPath() {
  if (currentBook < 0 || currentBook >= bookCount) return "/bookmarks/unknown.txt";
  uint32_t h = 2166136261UL;
  String name = bookNames[currentBook];
  for (size_t i = 0; i < name.length(); i++) {
    h ^= (uint8_t)name[i];
    h *= 16777619UL;
  }
  char buf[40];
  snprintf(buf, sizeof(buf), "/bookmarks/%08lX.txt", (unsigned long)h);
  return String(buf);
}

void loadReaderBookmarks() {
  readerBookmarkCount = 0;
  if (currentBook < 0 || currentBook >= bookCount) return;
  String raw = readTextFile(readerBookmarkPath(), 1024);
  int start = 0;
  while (start < (int)raw.length() && readerBookmarkCount < 16) {
    int end = raw.indexOf('\n', start);
    if (end < 0) end = raw.length();
    String line = raw.substring(start, end);
    line.trim();
    if (line.length()) readerBookmarks[readerBookmarkCount++] = (uint32_t)strtoul(line.c_str(), nullptr, 10);
    start = end + 1;
  }
  readerBookmarkIndex = max(0, readerBookmarkCount - 1);
}

void saveReaderBookmarks() {
  String raw;
  for (int i = 0; i < readerBookmarkCount; i++) {
    raw += String(readerBookmarks[i]);
    if (i < readerBookmarkCount - 1) raw += '\n';
  }
  writeTextFile(readerBookmarkPath(), raw);
}

void toggleReaderBookmark() {
  loadReaderBookmarks();
  for (int i = 0; i < readerBookmarkCount; i++) {
    if (readerBookmarks[i] == readerPageStart) {
      for (int j = i; j < readerBookmarkCount - 1; j++) readerBookmarks[j] = readerBookmarks[j + 1];
      readerBookmarkCount--;
      saveReaderBookmarks();
      readerMessage = "Bookmark removed";
      return;
    }
  }
  if (readerBookmarkCount >= 16) {
    for (int i = 1; i < 16; i++) readerBookmarks[i - 1] = readerBookmarks[i];
    readerBookmarkCount = 15;
  }
  readerBookmarks[readerBookmarkCount++] = readerPageStart;
  readerBookmarkIndex = readerBookmarkCount - 1;
  saveReaderBookmarks();
  readerMessage = "Bookmark saved";
}

bool isCurrentBookBible() {
  if (currentBook < 0 || currentBook >= bookCount) return false;
  String n = bookNames[currentBook];
  n.toLowerCase();
  if (n.indexOf("bible") >= 0 || n.indexOf("kjv") >= 0 || n.indexOf("esv") >= 0 || n.indexOf("niv") >= 0) return true;
  String sample = readTextFile("/books/" + bookNames[currentBook], 16000);
  sample.toLowerCase();
  return sample.indexOf("genesis 1:1") >= 0 || sample.indexOf("matthew 1:1") >= 0 || sample.indexOf("john 1:1") >= 0;
}

bool jumpToBibleVerse() {
  if (currentBook < 0 || currentBook >= bookCount) return false;
  String path = "/books/" + bookNames[currentBook];
  File f = storageFS->open(path, FILE_READ);
  if (!f) {
    bibleLookupMessage = "Could not open this book.";
    return false;
  }
  String target = String(bibleBooks[bibleBookIndex]) + " " + String(bibleChapter) + ":" + String(bibleVerse);
  String targetLower = target;
  targetLower.toLowerCase();
  String altLower = targetLower;
  if (bibleBookIndex == 18) altLower.replace("psalms ", "psalm ");

  while (f.available()) {
    uint32_t lineStart = f.position();
    String line = f.readStringUntil('\n');
    String lower = line;
    lower.toLowerCase();
    if (lower.indexOf(targetLower) >= 0 || (altLower != targetLower && lower.indexOf(altLower) >= 0)) {
      f.close();
      previousOffsetCount = 0;
      loadReaderPage(lineStart, false);
      readerMessage = target;
      bibleLookupMessage = "";
      return true;
    }
  }
  f.close();
  bibleLookupMessage = "Reference not found. Use a Bible text formatted like John 3:16 ...";
  return false;
}

bool jumpToChapter() {
  if (currentBook < 0 || currentBook >= bookCount) return false;
  String path = "/books/" + bookNames[currentBook];
  File f = storageFS->open(path, FILE_READ);
  if (!f) { bibleLookupMessage = "Could not open this book."; return false; }
  String target = "chapter " + String(bibleChapter);
  target.toLowerCase();
  int n = bibleChapter;
  String roman;
  struct RomanPart { int value; const char* text; };
  const RomanPart parts[] = {{1000,"M"},{900,"CM"},{500,"D"},{400,"CD"},{100,"C"},{90,"XC"},{50,"L"},{40,"XL"},{10,"X"},{9,"IX"},{5,"V"},{4,"IV"},{1,"I"}};
  for (auto &part : parts) while (n >= part.value) { roman += part.text; n -= part.value; }
  String romanTarget = "chapter " + roman;
  romanTarget.toLowerCase();
  while (f.available()) {
    uint32_t lineStart = f.position();
    String line = f.readStringUntil('\n');
    String lower = line; lower.trim(); lower.toLowerCase();
    if (lower.startsWith(target) || lower.indexOf(target) >= 0 || lower.startsWith(romanTarget) || lower.indexOf(romanTarget) >= 0) {
      f.close(); previousOffsetCount = 0; loadReaderPage(lineStart, false);
      readerMessage = "Chapter " + String(bibleChapter); bibleLookupMessage = ""; return true;
    }
  }
  f.close();
  bibleLookupMessage = "Chapter heading not found. Format headings like Chapter 5.";
  return false;
}

void openBook(int index) {
  if (index < 0 || index >= bookCount) return;
  currentBook = index;
  previousOffsetCount = 0;
  readerOffset = 0;
  readerPageStart = 0;
  readerMessage = "";
  loadReaderBookmarks();
  uint32_t startOffset = readerBookmarkCount ? readerBookmarks[readerBookmarkCount - 1] : 0;
  loadReaderPage(startOffset, false);
  currentScreen = SCREEN_READER_PAGE;
}

void loadReaderPage(uint32_t offset, bool recordPrevious) {
  if (currentBook < 0 || currentBook >= bookCount) return;
  readerMessage = "";
  String path = "/books/" + bookNames[currentBook];
  File f = storageFS->open(path, FILE_READ);
  if (!f) {
    readerPageText = "Could not open this book.";
    readerHasNextPage = false;
    return;
  }

  if (recordPrevious && previousOffsetCount < 32) {
    previousOffsets[previousOffsetCount++] = readerPageStart;
  }

  readerPageStart = offset;
  f.seek(offset);
  readerPageText = "";
  readerPageText.reserve(900);

  // Around 600 characters fits the 416x240 reader area with the default 5x7 font.
  // Stop at a word boundary where practical.
  const size_t maxChars = 610;
  while (f.available() && readerPageText.length() < maxChars) {
    char c = (char)f.read();
    if (c == '\r') continue;
    if (c == '\n') c = ' ';
    readerPageText += c;
  }

  // Read a little further to finish the current word.
  while (f.available() && readerPageText.length() < maxChars + 40) {
    char c = (char)f.read();
    if (c == '\r') continue;
    if (c == '\n') c = ' ';
    readerPageText += c;
    if (c == ' ') break;
  }

  readerOffset = f.position();
  readerHasNextPage = f.available();
  f.close();

  readerPageText.trim();
}

// -----------------------------------------------------------------------------
// CAMERA / PHOTO GALLERY
// -----------------------------------------------------------------------------
void scanPhotos() {
  photoCount = 0;
  File dir = storageFS->open("/photos");
  if (!dir || !dir.isDirectory()) {
    storageFS->mkdir("/photos");
    storageFS->mkdir("/thumbs");
    return;
  }

  File f = dir.openNextFile();
  while (f && photoCount < 48) {
    if (!f.isDirectory()) {
      String name = String(f.name());
      int slash = name.lastIndexOf('/');
      if (slash >= 0) name = name.substring(slash + 1);
      String lower = name;
      lower.toLowerCase();
      if (lower.endsWith(".jpg") || lower.endsWith(".jpeg")) photoNames[photoCount++] = name;
    }
    f.close();
    f = dir.openNextFile();
  }
  dir.close();

  // Device-generated filenames contain a zero-padded number, so descending
  // lexical order gives newest-first gallery order.
  for (int i = 0; i < photoCount - 1; i++) {
    for (int j = i + 1; j < photoCount; j++) {
      if (photoNames[j].compareTo(photoNames[i]) > 0) {
        String t = photoNames[i];
        photoNames[i] = photoNames[j];
        photoNames[j] = t;
      }
    }
  }
  if (photoIndex >= photoCount) photoIndex = max(0, photoCount - 1);
}

bool initCamera() {
  if (cameraInitialized) return true;

  camera_config_t config = {};
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  config.pin_d0 = CAM_Y2;
  config.pin_d1 = CAM_Y3;
  config.pin_d2 = CAM_Y4;
  config.pin_d3 = CAM_Y5;
  config.pin_d4 = CAM_Y6;
  config.pin_d5 = CAM_Y7;
  config.pin_d6 = CAM_Y8;
  config.pin_d7 = CAM_Y9;
  config.pin_xclk = CAM_XCLK;
  config.pin_pclk = CAM_PCLK;
  config.pin_vsync = CAM_VSYNC;
  config.pin_href = CAM_HREF;
  config.pin_sccb_sda = CAM_SIOD;
  config.pin_sccb_scl = CAM_SIOC;
  config.pin_pwdn = -1;
  config.pin_reset = -1;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;
  config.frame_size = psramFound() ? FRAMESIZE_SVGA : FRAMESIZE_VGA;
  config.jpeg_quality = 12;
  config.fb_count = 1;
  config.fb_location = psramFound() ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM;
  config.grab_mode = CAMERA_GRAB_LATEST;

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("Camera init failed: 0x%x\n", err);
    cameraInitialized = false;
    return false;
  }

  cameraInitialized = true;
  // These defaults are intentionally conservative. If the physical camera ends
  // up upside down in the enclosure, set_vflip or set_hmirror can be changed here.
  sensor_t* sensor = esp_camera_sensor_get();
  if (sensor) {
    sensor->set_brightness(sensor, 0);
    sensor->set_contrast(sensor, 1);
  }
  return true;
}

void stopCamera() {
  if (!cameraInitialized) return;
  esp_camera_deinit();
  cameraInitialized = false;
  lastCameraPreviewAt = 0;
}

bool frameToBW(camera_fb_t* fb) {
  if (!fb || !fb->buf || fb->width == 0 || fb->height == 0) return false;
  size_t rgbBytes = fb->width * fb->height * 3;
  uint8_t* rgb = (uint8_t*)ps_malloc(rgbBytes);
  if (!rgb) rgb = (uint8_t*)malloc(rgbBytes);
  if (!rgb) return false;

  bool ok = fmt2rgb888(fb->buf, fb->len, fb->format, rgb);
  if (!ok) {
    free(rgb);
    return false;
  }

  memset(photoBW, 0, sizeof(photoBW));
  static const uint8_t bayer4[16] = {
     0,  8,  2, 10,
    12,  4, 14,  6,
     3, 11,  1,  9,
    15,  7, 13,  5
  };

  for (int y = 0; y < PHOTO_BW_H; y++) {
    size_t sy = (size_t)y * fb->height / PHOTO_BW_H;
    for (int x = 0; x < PHOTO_BW_W; x++) {
      size_t sx = (size_t)x * fb->width / PHOTO_BW_W;
      size_t src = (sy * fb->width + sx) * 3;
      uint8_t r = rgb[src + 0];
      uint8_t g = rgb[src + 1];
      uint8_t b = rgb[src + 2];
      int luminance = (30 * r + 59 * g + 11 * b) / 100;
      int threshold = 62 + bayer4[(y & 3) * 4 + (x & 3)] * 11;
      if (luminance < threshold) {
        size_t bit = (size_t)y * PHOTO_BW_W + x;
        photoBW[bit >> 3] |= (0x80 >> (bit & 7));
      }
    }
  }

  free(rgb);
  photoBWValid = true;
  return true;
}

bool capturePreviewFrame() {
  if (!cameraInitialized && !initCamera()) return false;
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) return false;
  bool ok = frameToBW(fb);
  esp_camera_fb_return(fb);
  return ok;
}

void drawPhotoBitmap(const char* title) {
  display.fillScreen(GxEPD_WHITE);
  drawHeader(title);
  if (photoBWValid) display.drawBitmap(8, 42, photoBW, PHOTO_BW_W, PHOTO_BW_H, GxEPD_BLACK);
  else {
    display.setTextSize(2);
    display.setCursor(70, 120);
    display.print("No image available");
  }
  if (currentScreen == SCREEN_CAMERA) {
    drawFooter("Press: photo   Left: back   Down: gallery");
  } else {
    bool isSS = photoCount && photoIndex < photoCount && screensaverPhoto == photoNames[photoIndex];
    drawFooter(isSS ? "Press: remove screensaver   Up/down: photo   Left: gallery" : "Press: set screensaver   Up/down: photo   Left: gallery");
  }
}

void renderCameraPreview() {
  if (currentScreen != SCREEN_CAMERA) return;
  if (!capturePreviewFrame()) {
    photoBWValid = false;
  }
  lastCameraPreviewAt = millis();

  bool full = fullRefreshCountdown <= 0;
  if (full) {
    display.setFullWindow();
    fullRefreshCountdown = 10;
  } else {
    display.setPartialWindow(0, 0, display.width(), display.height());
    fullRefreshCountdown--;
  }
  display.firstPage();
  do { drawPhotoBitmap("CAMERA"); } while (display.nextPage());
}

bool capturePhoto() {
  if (!cameraInitialized && !initCamera()) return false;
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) return false;

  scanPhotos();
  int maxId = 0;
  for (int i = 0; i < photoCount; i++) {
    int n = 0;
    if (sscanf(photoNames[i].c_str(), "IMG_%d.jpg", &n) == 1) maxId = max(maxId, n);
  }
  char filename[24];
  snprintf(filename, sizeof(filename), "IMG_%05d.jpg", maxId + 1);
  String photoPath = String("/photos/") + filename;

  bool saved = false;
  File out = storageFS->open(photoPath, FILE_WRITE);
  if (out) {
    saved = out.write(fb->buf, fb->len) == fb->len;
    out.close();
  }

  bool thumbOK = frameToBW(fb);
  esp_camera_fb_return(fb);

  if (saved && thumbOK) {
    String stem = String(filename);
    stem.replace(".jpg", ".bin");
    File thumb = storageFS->open(String("/thumbs/") + stem, FILE_WRITE);
    if (thumb) {
      thumb.write(photoBW, sizeof(photoBW));
      thumb.close();
    }
  }

  if (saved) {
    scanPhotos();
    for (int i = 0; i < photoCount; i++) if (photoNames[i] == filename) { photoIndex = i; break; }
    Serial.print("Saved color photo: ");
    Serial.println(photoPath);
  }
  return saved;
}

bool loadPhotoThumbnail(int index) {
  if (index < 0 || index >= photoCount) return false;
  String stem = photoNames[index];
  int dot = stem.lastIndexOf('.');
  if (dot >= 0) stem = stem.substring(0, dot);
  String path = "/thumbs/" + stem + ".bin";
  File f = storageFS->open(path, FILE_READ);
  if (!f || f.size() != PHOTO_BW_BYTES) {
    if (f) f.close();
    photoBWValid = false;
    return false;
  }
  size_t got = f.read(photoBW, PHOTO_BW_BYTES);
  f.close();
  photoBWValid = got == PHOTO_BW_BYTES;
  return photoBWValid;
}

void loadScreensaverSetting() {
  screensaverPhoto = readTextFile("/screensaver.txt", 128);
  screensaverPhoto.trim();
}

void saveScreensaverSetting() {
  writeTextFile("/screensaver.txt", screensaverPhoto);
}

void toggleCurrentPhotoScreensaver() {
  if (photoIndex < 0 || photoIndex >= photoCount) return;
  if (screensaverPhoto == photoNames[photoIndex]) screensaverPhoto = "";
  else screensaverPhoto = photoNames[photoIndex];
  saveScreensaverSetting();
}

bool loadScreensaverThumbnail() {
  if (!screensaverPhoto.length()) return false;
  scanPhotos();
  for (int i = 0; i < photoCount; i++) {
    if (photoNames[i] == screensaverPhoto) return loadPhotoThumbnail(i);
  }
  screensaverPhoto = "";
  saveScreensaverSetting();
  return false;
}

// -----------------------------------------------------------------------------
// WIFI SYNC MODE
// -----------------------------------------------------------------------------
String jsonEscape(const String& s) {
  String out;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '\\' || c == '"') { out += '\\'; out += c; }
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else out += c;
  }
  return out;
}

void setupWebServer() {
  server.on("/", HTTP_GET, []() {
    server.send_P(200, "text/html", SYNC_HTML);
  });

  server.on("/api/status", HTTP_GET, []() {
    loadGoals();
    scanBooks();
    scanPhotos();
    updateBattery(true);
    String json = "{\"storage\":\"" + String(sdMounted ? "microSD" : "LittleFS") +
                  "\",\"battery\":" + String(batteryPercent) +
                  ",\"books\":" + String(bookCount) +
                  ",\"photos\":" + String(photoCount) +
                  ",\"goals\":" + String(goalCount) + "}";
    server.send(200, "application/json", json);
  });

  server.on("/api/time", HTTP_POST, []() {
    String body = server.arg("plain");
    long long epoch = 0;
    int offset = 0;
    if (sscanf(body.c_str(), "%lld,%d", &epoch, &offset) == 2 && epoch > 1700000000LL) {
      struct timeval tv;
      tv.tv_sec = (time_t)epoch;
      tv.tv_usec = 0;
      settimeofday(&tv, nullptr);
      if (offset != timezoneOffsetMinutes) {
        timezoneOffsetMinutes = offset;
        writeTextFile("/timezone.txt", String(timezoneOffsetMinutes));
      }
      statusRefreshRequested = true;
    }
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/goals", HTTP_GET, []() {
    server.send(200, "text/plain", readTextFile("/goals.txt", 6000));
  });

  server.on("/api/goals", HTTP_POST, []() {
    String body = server.arg("plain");
    if (body.length() > 6000) {
      server.send(413, "text/plain", "List too large");
      return;
    }
    bool ok = writeTextFile("/goals.txt", body);
    loadGoals();
    server.send(ok ? 200 : 500, "text/plain", ok ? "OK" : "Save failed");
  });

  server.on("/api/notify", HTTP_POST, []() {
    String body = server.arg("plain");
    body.trim();
    if (body.length() > 120) body = body.substring(0, 120);
    if (body.length()) appendNotification(body);
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/books", HTTP_GET, []() {
    scanBooks();
    String json = "[";
    for (int i = 0; i < bookCount; i++) {
      if (i) json += ',';
      json += "\"";
      json += jsonEscape(bookNames[i]);
      json += "\"";
    }
    json += "]";
    server.send(200, "application/json", json);
  });

  server.on("/api/photos", HTTP_GET, []() {
    scanPhotos();
    String json = "[";
    for (int i = 0; i < photoCount; i++) {
      if (i) json += ',';
      json += "\"";
      json += jsonEscape(photoNames[i]);
      json += "\"";
    }
    json += "]";
    server.send(200, "application/json", json);
  });

  server.on("/photo", HTTP_GET, []() {
    String name = server.arg("name");
    if (!name.length() || name.indexOf('/') >= 0 || name.indexOf('\\') >= 0 || name.indexOf("..") >= 0) {
      server.send(400, "text/plain", "Invalid photo name");
      return;
    }
    String lower = name;
    lower.toLowerCase();
    if (!lower.endsWith(".jpg") && !lower.endsWith(".jpeg")) {
      server.send(400, "text/plain", "JPEG photos only");
      return;
    }
    File f = storageFS->open(String("/photos/") + name, FILE_READ);
    if (!f) {
      server.send(404, "text/plain", "Photo not found");
      return;
    }
    server.sendHeader("Content-Disposition", String("inline; filename=\"") + name + "\"");
    server.streamFile(f, "image/jpeg");
    f.close();
  });

  server.on("/api/server", HTTP_GET, []() {
    // Secrets are never sent back to the phone, only whether they are set.
    String json = "{\"ssid\":\"" + jsonEscape(serverSsid) + "\",\"url\":\"" + jsonEscape(serverUrl) +
                  "\",\"hasPass\":" + String(serverPass.length() ? "true" : "false") +
                  ",\"hasToken\":" + String(serverToken.length() ? "true" : "false") + "}";
    server.send(200, "application/json", json);
  });

  server.on("/api/server", HTTP_POST, []() {
    String body = server.arg("plain");
    String parts[4];
    int start = 0;
    for (int i = 0; i < 4; i++) {
      int nl = body.indexOf('\n', start);
      parts[i] = nl < 0 ? body.substring(start) : body.substring(start, nl);
      parts[i].trim();
      start = nl < 0 ? body.length() : nl + 1;
    }
    if (!parts[2].startsWith("http://")) {
      server.send(400, "text/plain", "Relay address must start with http://");
      return;
    }
    serverSsid = parts[0];
    if (parts[1].length()) serverPass = parts[1];
    serverUrl = parts[2];
    while (serverUrl.endsWith("/")) serverUrl.remove(serverUrl.length() - 1);
    if (parts[3].length()) serverToken = parts[3];
    serverHasData = false;
    serverLineCount = 0;
    serverAskCount = 0;
    bool ok = saveServerConfig();
    server.send(ok ? 200 : 500, "text/plain", ok ? "OK" : "Save failed");
  });

  server.on("/api/exit", HTTP_POST, []() {
    server.send(200, "text/plain", "OK");
    syncExitRequested = true;
  });

  server.on(
    "/upload",
    HTTP_POST,
    []() {
      if (uploadFile) uploadFile.close();
      scanBooks();
      server.sendHeader("Location", "/");
      server.send(303);
    },
    []() {
      HTTPUpload& up = server.upload();
      if (up.status == UPLOAD_FILE_START) {
        String filename = up.filename;
        filename.replace("/", "_");
        filename.replace("\\", "_");
        if (!filename.length()) filename = "book.txt";
        String path = "/books/" + filename;
        uploadFile = storageFS->open(path, FILE_WRITE);
      } else if (up.status == UPLOAD_FILE_WRITE) {
        if (uploadFile) uploadFile.write(up.buf, up.currentSize);
      } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
        if (uploadFile) uploadFile.close();
      }
    }
  );

  // Captive portal style redirect for unknown URLs while connected to the device AP.
  server.onNotFound([]() {
    server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString(), true);
    server.send(302, "text/plain", "");
  });
}

void startSyncMode() {
  if (syncModeActive) return;
  stopCamera();
  serverWifiOff();

  uint64_t chip = ESP.getEfuseMac();
  char id[7];
  snprintf(id, sizeof(id), "%06llX", (unsigned long long)(chip & 0xFFFFFF));
  syncSSID = "INK-" + String(id);

  WiFi.mode(WIFI_AP);
  WiFi.softAP(syncSSID.c_str(), SYNC_PASSWORD);
  delay(100);

  IPAddress ip = WiFi.softAPIP();
  dnsServer.start(53, "*", ip);
  server.begin();
  syncExitRequested = false;
  syncModeActive = true;
  phoneConnected = false;
  lastPhoneCheckAt = 0;

  Serial.print("Sync AP: "); Serial.println(syncSSID);
  Serial.print("Open: http://"); Serial.println(ip);
}

void stopSyncMode() {
  if (!syncModeActive) return;
  dnsServer.stop();
  server.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  syncModeActive = false;
  syncExitRequested = false;
  phoneConnected = false;
  loadGoals();
  loadNotifications();
  scanBooks();
  scanPhotos();
}

// -----------------------------------------------------------------------------
// SERVER DASHBOARD: CONFIG, WI-FI AND RELAY REQUESTS
// -----------------------------------------------------------------------------
String pipeField(const String& line, int index) {
  int start = 0;
  for (int i = 0; i < index; i++) {
    start = line.indexOf('|', start);
    if (start < 0) return "";
    start++;
  }
  int end = line.indexOf('|', start);
  return end < 0 ? line.substring(start) : line.substring(start, end);
}

void loadServerConfig() {
  String text = readTextFile("/server.txt", 1024);
  String* fields[4] = {&serverSsid, &serverPass, &serverUrl, &serverToken};
  int start = 0;
  for (int i = 0; i < 4; i++) {
    int nl = text.indexOf('\n', start);
    *fields[i] = nl < 0 ? text.substring(start) : text.substring(start, nl);
    fields[i]->trim();
    start = nl < 0 ? text.length() : nl + 1;
  }
}

bool saveServerConfig() {
  return writeTextFile("/server.txt", serverSsid + "\n" + serverPass + "\n" + serverUrl + "\n" + serverToken + "\n");
}

bool serverConfigured() {
  return serverSsid.length() && serverUrl.length() && serverToken.length();
}

bool serverWifiConnect() {
  if (WiFi.getMode() == WIFI_STA && WiFi.status() == WL_CONNECTED) return true;
  if (syncModeActive) stopSyncMode();
  WiFi.mode(WIFI_STA);
  WiFi.begin(serverSsid.c_str(), serverPass.c_str());
  unsigned long started = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - started < 15000UL) delay(100);
  if (WiFi.status() != WL_CONNECTED) return false;
  // Being online is a free chance to correct the clock; the date header uses it.
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");
  return true;
}

void serverWifiOff() {
  if (syncModeActive) return; // Sync Mode owns the radio as an access point.
  if (WiFi.getMode() != WIFI_OFF) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }
}

// Returns the HTTP status, or a negative HTTPClient error code.
int serverRequest(bool post, const char* path, const String& body, String& out, uint16_t timeoutMs) {
  HTTPClient http;
  if (!http.begin(serverUrl + path)) return -1;
  http.setConnectTimeout(5000);
  http.setTimeout(timeoutMs);
  http.addHeader("Authorization", "Bearer " + serverToken);
  int code = post ? http.POST(body) : http.GET();
  if (code > 0) out = http.getString();
  http.end();
  return code;
}

String serverErrorText(int code) {
  if (code == 401) return "Relay rejected the token. Check Sync settings.";
  if (code < 0) return "Relay unreachable at " + serverUrl;
  return "Relay error " + String(code);
}

void serverRefresh() {
  if (!serverConfigured()) return;
  if (!(WiFi.getMode() == WIFI_STA && WiFi.status() == WL_CONNECTED)) {
    serverMessage = "Joining " + serverSsid + "...";
    render(false);
  }
  serverLastFetchAt = millis();
  if (!serverWifiConnect()) {
    serverMessage = "Could not join Wi-Fi " + serverSsid;
    return;
  }

  String body;
  int code = serverRequest(false, "/ink/status", "", body, 15000);
  serverLastFetchAt = millis();
  if (code != 200) {
    serverMessage = serverErrorText(code);
    return;
  }

  serverLineCount = 0;
  serverAskCount = 0;
  int start = 0;
  while (start < (int)body.length()) {
    int nl = body.indexOf('\n', start);
    if (nl < 0) nl = body.length();
    String line = body.substring(start, nl);
    line.trim();
    start = nl + 1;
    String kind = pipeField(line, 0);
    if (kind == "TIME") {
      serverUpdatedAt = pipeField(line, 1);
    } else if (kind == "ASK") {
      if (serverAskCount < SERVER_MAX_ASKS) {
        serverAskIds[serverAskCount] = pipeField(line, 1);
        serverAskLabels[serverAskCount] = pipeField(line, 2);
        serverAskCount++;
      }
    } else if ((kind == "SITE" || kind == "RUN" || kind == "NEED") && serverLineCount < SERVER_MAX_LINES) {
      serverLines[serverLineCount++] = line;
    }
  }
  serverScroll = min(serverScroll, max(0, serverLineCount - SERVER_VISIBLE_ROWS));
  serverHasData = true;
  serverMessage = "";
}

// Word-wraps text into the answer pages, keeping the reply's own line breaks.
void setServerAnswer(const String& text) {
  serverAnswerLineCount = 0;
  serverAnswerPage = 0;
  int pos = 0;
  int len = text.length();
  while (pos <= len && serverAnswerLineCount < ANSWER_MAX_LINES) {
    int nl = text.indexOf('\n', pos);
    if (nl < 0) nl = len;
    String para = text.substring(pos, nl);
    pos = nl + 1;
    para.trim();
    if (!para.length()) {
      // Keep one blank line between paragraphs, never at the top of the answer.
      if (serverAnswerLineCount && serverAnswerLines[serverAnswerLineCount - 1].length())
        serverAnswerLines[serverAnswerLineCount++] = "";
      if (nl >= len) break;
      continue;
    }
    int p = 0;
    while (p < (int)para.length() && serverAnswerLineCount < ANSWER_MAX_LINES) {
      int end = min(p + ANSWER_CHARS_PER_LINE, (int)para.length());
      if (end < (int)para.length()) {
        int space = para.lastIndexOf(' ', end);
        if (space > p) end = space;
      }
      String chunk = para.substring(p, end);
      chunk.trim();
      serverAnswerLines[serverAnswerLineCount++] = chunk;
      p = end;
      while (p < (int)para.length() && para[p] == ' ') p++;
    }
    if (nl >= len) break;
  }
  while (serverAnswerLineCount && !serverAnswerLines[serverAnswerLineCount - 1].length()) serverAnswerLineCount--;
}

void serverAsk(int index) {
  if (index < 0 || index >= serverAskCount) return;
  serverAnswerTitle = serverAskLabels[index];
  setServerAnswer("Asking Claude... this can take up to a minute.");
  currentScreen = SCREEN_SERVER_ANSWER;
  render(false);

  if (!serverWifiConnect()) {
    setServerAnswer("Could not join Wi-Fi " + serverSsid + ".");
    return;
  }
  String answer;
  int code = serverRequest(true, "/ink/ask", serverAskIds[index], answer, 60000);
  setServerAnswer(code == 200 ? answer : serverErrorText(code));
}
