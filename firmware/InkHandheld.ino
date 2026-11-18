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
  SCREEN_ABOUT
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
input[type=text]{width:100%;box-sizing:border-box;padding:10px;border:1px solid #555;border-radius:8px}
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
    const b=await fetch('/api/books').then(r=>r.json());
    document.getElementById('books').innerHTML=b.length?b.map(x=>`<div>• ${escapeHtml(x)}</div>`).join(''):'No books uploaded yet.';
    const p=await fetch('/api/photos').then(r=>r.json());
    document.getElementById('photos').innerHTML=p.length?p.map(x=>`<a href="/photo?name=${encodeURIComponent(x)}" target="_blank" style="display:block;min-width:140px;text-decoration:none;color:#111"><img src="/photo?name=${encodeURIComponent(x)}" style="width:140px;height:105px;object-fit:cover;border:1px solid #333;border-radius:6px"><div>${escapeHtml(x)}</div></a>`).join(''):'No photos yet.';
  }catch(e){document.getElementById('status').textContent='Device connection lost.'}
}
async function saveGoals(){await fetch('/api/goals',{method:'POST',headers:{'Content-Type':'text/plain'},body:document.getElementById('goals').value}); alert('Saved');}
async function sendNote(){let el=document.getElementById('note'),v=el.value.trim();if(!v)return;await fetch('/api/notify',{method:'POST',headers:{'Content-Type':'text/plain'},body:v});el.value='';alert('Sent');}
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

  InputEvent dir = INPUT_NONE;
  if (abs(x) > abs(y)) {
    if (x > JOY_DEADZONE) dir = INPUT_RIGHT;
    else if (x < -JOY_DEADZONE) dir = INPUT_LEFT;
  } else {
    if (y > JOY_DEADZONE) dir = INPUT_DOWN;
    else if (y < -JOY_DEADZONE) dir = INPUT_UP;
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
          case 4: loadNotifications(); currentScreen = SCREEN_NOTIFICATIONS; selectedIndex = 0; break;
          case 5: currentScreen = SCREEN_SYNC; selectedIndex = 0; startSyncMode(); break;
          case 6: currentScreen = SCREEN_SETTINGS; selectedIndex = 0; break;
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