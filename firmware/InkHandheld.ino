/*
  InkHandheld.ino
  Ink Handheld v0.7 firmware for a Seeed Studio XIAO ESP32S3 Sense + 3.7" e-paper + analog joystick.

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
  4) The XIAO Sense microSD card is the main storage. It shares the SPI bus with the display and
     uses GPIO21 as SD chip-select. All user data lives under /ink on the card (see README).
     Without a card the same layout is kept in internal LittleFS as a small fallback, and the
     status bar shows NO SD. Files left in LittleFS (or at the card root by v0.6) are moved
     into /ink on the card at the next boot with a card.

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
#include <Adafruit_GFX.h>
#include "esp_camera.h"
#include "img_converters.h"
#include "jpeg_decoder.h"
#include "esp_sleep.h"
#include "driver/rtc_io.h"
#include "driver/gpio.h"
#include <vector>
#include <BLE.h>
#include "host/ble_gatt.h"
#include "os/os_mbuf.h"
#include <time.h>
#include <sys/time.h>

// -----------------------------------------------------------------------------
// PIN MAP
// -----------------------------------------------------------------------------
// Joystick
static const int JOY_X  = D1;   // XIAO D1 = GPIO2, ADC (VRx)
static const int JOY_Y  = D0;   // XIAO D0 = GPIO1, ADC (VRy)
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

#define INK_VERSION "v0.7"

// Screen layout, shared by every screen.
static const int UI_W = 416;
static const int UI_H = 240;
static const int HEADER_H = 44;        // black status + title bar
static const int STATUS_Y = 11;        // date, battery, storage flag, timer
static const int TITLE_Y = 27;         // size-2 screen title
static const int CONTENT_TOP = 48;     // first list row
static const int LIST_BOTTOM = 212;
static const int LIST_BUTTON_Y = 184;  // CLEAR ... button under a five-row list
static const int FOOTER_LINE_Y = 215;
static const int FOOTER_TEXT_Y = 224;
static const int ROW_X = 8;            // selection boxes span ROW_X .. ROW_X + ROW_W
static const int ROW_W = 400;
static const int TEXT_MARGIN_X = 18;   // left edge of body text

// Every screen is drawn into this RAM frame first. render() compares it with the frame on
// the panel and refreshes only the rows that changed, or nothing when nothing did.
GFXcanvas1 ui(UI_W, UI_H);
uint8_t shownFrame[(UI_W + 7) / 8 * UI_H];
bool shownFrameValid = false;
static const int FULL_REFRESH_EVERY = 30;        // partial updates between ghost-clearing full refreshes
static const int CAMERA_FULL_REFRESH_EVERY = 20; // live preview (Ian's build: 20, not 10)
static const int TIMER_FULL_REFRESH_EVERY = 120; // running timer: only the digit band changes each second
typedef void (*RowDrawer)(int index, int y, bool selected);

// -----------------------------------------------------------------------------
// STORAGE
// -----------------------------------------------------------------------------
// Everything the user owns lives under /ink, on the microSD card when one is present.
#define INK_DIR "/ink"
#define PATH_TODAY INK_DIR "/today.txt"
#define PATH_NOTIFICATIONS INK_DIR "/notifications.txt"
#define PATH_SETTINGS INK_DIR "/settings.json"
#define DIR_BOOKS INK_DIR "/books"
#define DIR_BOOKMARKS INK_DIR "/bookmarks"
#define DIR_PHOTOS INK_DIR "/photos"
#define DIR_THUMBS INK_DIR "/thumbs"
#define DIR_WORKOUT INK_DIR "/workout"
#define DIR_SCANS INK_DIR "/scans"
#define PATH_WORKOUT_STATE DIR_WORKOUT "/routine.csv"
#define PATH_WORKOUT_HISTORY DIR_WORKOUT "/history.csv"
#define DIR_CONFLICTS INK_DIR "/old"

fs::FS* storageFS = &LittleFS;
bool sdMounted = false;
uint32_t sdClockHz = 0;          // SPI clock the card passed its read-back probe at
bool storageFault = false;       // last write failed; shown in the status bar
int migratedFileCount = 0;       // files moved into /ink at boot

// -----------------------------------------------------------------------------
// WIFI SYNC (PHONE ACCESS POINT + WEB PAGE)
// -----------------------------------------------------------------------------
WebServer syncServer(80);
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
  SCREEN_TIMER,
  SCREEN_TIMER_SET,
  SCREEN_TIMER_RUN,
  SCREEN_SCAN,
  SCREEN_SCAN_REVIEW,
  SCREEN_REMOTE,
  SCREEN_REMOTE_SLIDES,
  SCREEN_REMOTE_MUSIC,
  SCREEN_TOOLS
};

enum InputEvent {
  INPUT_NONE,
  INPUT_UP,
  INPUT_DOWN,
  INPUT_LEFT,
  INPUT_RIGHT,
  INPUT_SELECT,
  INPUT_MEDIUM_PRESS,  // held about 0.6-1.5 s, then released: leaves the Remote screens
  INPUT_LONG_PRESS
};

Screen currentScreen = SCREEN_HOME;
int selectedIndex = 0;
int fullRefreshCountdown = 0;

enum HomeItem { HOME_TODAY, HOME_READER, HOME_WORKOUT, HOME_TOOLS, HOME_PHOTOS, HOME_NOTIFICATIONS, HOME_SYNC, HOME_SETTINGS, HOME_COUNT };
const char* const homeItems[HOME_COUNT] = {"Today", "Reader", "Workout", "Tools", "Photos", "Notifications", "Sync", "Settings"};
// Tools: one home item for the utilities; add new ones here.
enum ToolItem { TOOL_TIMER, TOOL_SCAN, TOOL_REMOTE, TOOL_COUNT };
const char* const toolItems[TOOL_COUNT] = {"Timer", "Document scanner", "Bluetooth remote"};
// Icons, shared by the Home and Tools lists.
enum Icon { ICON_TODAY, ICON_READER, ICON_WORKOUT, ICON_TOOLS, ICON_PHOTOS, ICON_NOTIFICATIONS, ICON_SYNC, ICON_SETTINGS,
            ICON_TIMER, ICON_SCAN, ICON_REMOTE };
const Icon toolIcons[TOOL_COUNT] = {ICON_TIMER, ICON_SCAN, ICON_REMOTE};
Screen syncReturnScreen = SCREEN_HOME;  // where Sync goes back to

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
unsigned long lastPhoneCheckAt = 0;
int timezoneOffsetMinutes = 0; // JavaScript Date.getTimezoneOffset(): UTC - local

// The selected gallery image remains visible while the ESP32 is in deep sleep.
String screensaverPhoto = "";
String remoteLastHost;            // last Bluetooth host the Remote connected to

String bookNames[24];
int bookCount = 0;
int currentBook = -1;
uint32_t readerOffset = 0;        // byte offset where the NEXT page begins
uint32_t readerPageStart = 0;     // byte offset where the CURRENT page begins
uint32_t previousOffsets[32];
int previousOffsetCount = 0;
String readerPageText;
bool readerHasNextPage = false;
uint32_t readerBookSize = 0;
bool currentBookIsBible = false;  // checked once when the book opens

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
// The photo on screen (viewer, camera preview, lock screen), at most the panel's size.
// Each photo has fill, fit and thumb versions on the card (see PHOTO SIZES).
static const int PHOTO_W = 416;
static const int PHOTO_H = 240;
static const int PHOTO_BW_BYTES = (PHOTO_W + 7) / 8 * PHOTO_H;
uint8_t photoBW[PHOTO_BW_BYTES];
int photoBWW = PHOTO_W, photoBWH = PHOTO_H;  // size of the image in photoBW
bool photoBWValid = false;
bool photoViewFill = false;       // viewer: false = whole photo (letterboxed), true = fill (cropped)
String photoMessage;              // camera footer: last save result

// Document scanner state (Tools > Document scanner).
struct ScanQuad {
  float x[4], y[4];  // corners in source pixels: top-left, top-right, bottom-right, bottom-left
  bool found;        // false: no page found, the quad is the whole frame
};

struct ScanPage {
  uint8_t* g4;      // CCITT G4 data (PSRAM)
  size_t g4Len;
  int width, height;
  float ptW, ptH;   // page size in PDF points (1/72 inch)
};

static const int SCAN_MAX_PAGES = 10;
static const int SCAN_PREVIEW_W = 320;   // live preview: the 4:3 frame, unscaled shape
static const int SCAN_PREVIEW_H = 240;
static const unsigned long SCAN_PREVIEW_INTERVAL_MS = 1500;
ScanPage scanPages[SCAN_MAX_PAGES];
int scanPageCount = 0;
String scanBaseName;                 // /ink/scans/scan-YYYYMMDD-HHMM, fixed at the first page
ScanQuad scanQuad = {};              // last detected page, in preview pixels
int scanQuadW = 0, scanQuadH = 0;    // size of the image scanQuad refers to
uint8_t* scanPageBits = nullptr;     // page waiting for keep / retake
int scanPageW = 0, scanPageH = 0;
float scanPagePtW = 0, scanPagePtH = 0;
const char* scanSizeName = "";
String scanMessage;
unsigned long lastScanPreviewAt = 0;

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

// Timer state lives in RTC memory so a running timer survives deep sleep.
enum TimerMode : uint8_t { TIMER_NONE, TIMER_COUNTDOWN, TIMER_STOPWATCH, TIMER_POMODORO };
static const uint32_t TIMER_MAGIC = 0x494E4B54;  // "INKT": RTC memory holds a real timer
static const int POMODORO_FOCUS_MIN = 25;
static const int POMODORO_BREAK_MIN = 5;
struct RtcTimer {
  uint32_t magic;
  TimerMode mode;
  bool running;
  bool finished;
  bool pomodoroBreak;
  uint16_t pomodoroRound;
  int64_t anchorUs;       // clock when it last started running
  int64_t accumulatedUs;  // run time before anchorUs
  int64_t durationUs;     // countdown or current Pomodoro phase length
};
RTC_DATA_ATTR RtcTimer rtcTimer = {};
int timerSetField = 0;            // set-countdown screen: 0 minutes, 1 seconds, 2 start
int timerSetMinutes = 15;
int timerSetSeconds = 0;
long lastTimerSecond = -1;        // timer screen redraws when this changes
String lastTimerStatus;           // status-bar text, redrawn on other screens when it changes
bool invertFrame = false;         // timer alert flashes
unsigned long lastInputAt = 0;

// -----------------------------------------------------------------------------
// JOYSTICK STATE
// -----------------------------------------------------------------------------
int joyCenterX = 2048;
int joyCenterY = 2048;
const int JOY_DEADZONE = 650;
const int JOY_RELEASE_ZONE = 420;
const bool INVERT_X = false;
const bool INVERT_Y = true;   // Ian's build: the stick's Y axis reads reversed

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
String durationText(uint32_t totalSeconds);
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
bool initCamera(framesize_t size = FRAMESIZE_SVGA);
void stopCamera();
bool capturePhoto();
bool capturePreviewFrame();
void renderCameraPreview();
bool loadPhotoView(int index);
void drawPhotoScreen();
void drawPhotoCentered();
void drawGalleryGrid();
bool jpegSize(const uint8_t* jpg, size_t len, int& w, int& h);
uint8_t* decodeJpegGray(const uint8_t* jpg, size_t len, esp_jpeg_image_scale_t scale, int& w, int& h);
void openBook(int index);
void loadReaderPage(uint32_t offset, bool recordPrevious);
void loadReaderBookmarks();
void saveReaderBookmarks();
void toggleReaderBookmark();
String readerBookmarkPath();
bool isCurrentBookBible();
bool jumpToBibleVerse();
bool jumpToChapter();
void loadSettings();
void saveSettings();
void selectStorage();
void reloadStorage();
String storageSummary();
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
void remoteStart();
void remoteStop();
void updateRemote();
void handleRemoteInput(InputEvent ev);
void drawRemoteMenu();
void drawRemoteSlides();
void drawRemoteMusic();
void drawMenu(const char* const* items, int count, int selected, int top);
void updateScanPreview();
void handleScanInput(InputEvent ev);
void drawScanLive();
void drawScanReview();
bool scanFinish();
bool imageToEpaperBits(const uint8_t* px, int channels, int w, int h, uint8_t* out, int outW, int outH);
void drawWrapped(const String& text, int x, int y, int maxChars, int lineHeight, int maxLines);
bool timerActive();
bool timerCounts();
int64_t clockUs();
int64_t timerElapsedUs();
int64_t timerRemainingUs();
String timerStatusText();
const char* timerModeName();
void updateTimer();
void timerLightSleep();
void timerArmDeepSleepWake();
void timerClockShifted(int64_t deltaUs);
void handleTimerInput(InputEvent ev);
void drawTimerMenu();
void drawTimerSet();
void drawTimerRun();
void drawPhotoTag(int x, int y, const String& text);
void goHome(HomeItem item);
void goTools(ToolItem item);
void drawHeader(const char* title);
String timerStatusText();
void drawIcon(int item, int x, int y, uint16_t color);
void openSync(Screen returnTo);
void closeSync();
uint64_t storageFreeBytes();
String fitText(const String& text, int maxChars);
void drawFooter(const char* text, const String& right = "");
void drawEmptyState(const char* title, const char* hint, bool needsCard = false);
void drawList(int count, int selected, int top, int rowH, int visible, RowDrawer drawRow);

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
  <h2>Photos</h2>
  <small>Photos are stored as full-color JPEGs. Tap one to view or save the color original on your phone.</small>
  <div id="photos" class="row" style="margin-top:12px"></div>
</div>
<div class="card">
  <h2>Scans</h2>
  <small>Documents from Tools &gt; Document scanner, as PDF (one file per scan) and a BMP of each page.</small>
  <div id="scans" style="margin-top:12px"></div>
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
    const sc=await fetch('/api/scans').then(r=>r.json());
    document.getElementById('scans').innerHTML=sc.length?sc.map(x=>`<div><a href="/scan?name=${encodeURIComponent(x)}">${escapeHtml(x)}</a></div>`).join(''):'No scans yet.';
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
  if (esp_sleep_get_wakeup_causes() & (1UL << ESP_SLEEP_WAKEUP_EXT0)) {
    rtc_gpio_deinit(GPIO_NUM_3);
  }

  // Both chip selects were held high through deep sleep; release the holds.
  gpio_hold_dis((gpio_num_t)EPD_CS);
  gpio_hold_dis((gpio_num_t)SD_CS);
  gpio_deep_sleep_hold_dis();

  pinMode(JOY_SW, INPUT_PULLUP);
  pinMode(EPD_CS, OUTPUT);
  digitalWrite(EPD_CS, HIGH);
  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);

  analogReadResolution(12);
  analogSetPinAttenuation(JOY_X, ADC_11db);
  analogSetPinAttenuation(JOY_Y, ADC_11db);
  analogSetPinAttenuation(BATTERY_ADC, ADC_11db);

  // Hardware SPI pins on the XIAO ESP32S3 are D8/D9/D10, shared by the display and the
  // card. Each driver toggles its own chip select; GxEPD2's own SPI.begin() is a no-op
  // once the bus is up, so the pins set here stay in force.
  SPI.begin(EPD_SCK, EPD_MISO, EPD_MOSI, -1);

  // Storage before anything reads a file. The card is mounted before the display is
  // initialised so an unconfigured card never sees display traffic on the shared bus.
  if (!LittleFS.begin(true)) Serial.println("LittleFS mount failed");
  selectStorage();

  // Init e-paper. Rotation 1 makes the 240x416 native panel 416x240 landscape.
  display.init(115200, true, 10, false);
  display.setRotation(1);
  display.setTextColor(GxEPD_BLACK);

  setupWebServer();
  initializeDefaultRoutineOrder();
  loadGoals();
  loadNotifications();
  loadWorkoutData();
  loadWorkoutHistory();
  scanBooks();
  scanPhotos();
  loadSettings();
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
  if (esp_sleep_get_wakeup_causes() & (1UL << ESP_SLEEP_WAKEUP_EXT0)) {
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
    syncServer.handleClient();
    if (syncExitRequested) {
      closeSync();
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

  updateScanPreview();
  updateRemote();

  // Timer: the timer screen redraws once a second (partial refresh of the digits only);
  // other screens redraw when the status-bar minute text changes.
  updateTimer();
  if (timerActive() && currentScreen != SCREEN_CAMERA && currentScreen != SCREEN_SCAN) {
    if (currentScreen == SCREEN_TIMER_RUN) {
      long second = (long)((rtcTimer.mode == TIMER_STOPWATCH ? timerElapsedUs() : timerRemainingUs() + 999999) / 1000000);
      if (second != lastTimerSecond) {
        lastTimerSecond = second;
        render(false);
      }
    } else {
      String status = timerStatusText();
      if (status != lastTimerStatus) {
        lastTimerStatus = status;
        render(false);
      }
    }
  }

  InputEvent ev = readJoystickEvent();
  if (ev != INPUT_NONE) handleInput(ev);

  timerLightSleep();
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
    if (!longPressFired && millis() - buttonDownAt >= 600) return INPUT_MEDIUM_PRESS;
    if (!longPressFired && millis() - buttonDownAt >= 35) return INPUT_SELECT;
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
void goHome(HomeItem item) {
  currentScreen = SCREEN_HOME;
  selectedIndex = item;
}

void goTools(ToolItem item) {
  currentScreen = SCREEN_TOOLS;
  selectedIndex = item;
}

void openTool(int item) {
  if (item == TOOL_TIMER) {
    currentScreen = timerActive() ? SCREEN_TIMER_RUN : SCREEN_TIMER;
    selectedIndex = 0;
  } else if (item == TOOL_SCAN) {
    currentScreen = SCREEN_SCAN;
    scanMessage = "Line up the page in the frame";
    photoBWValid = false;
    lastScanPreviewAt = 0;
    fullRefreshCountdown = min(fullRefreshCountdown, CAMERA_FULL_REFRESH_EVERY);
  } else if (item == TOOL_REMOTE) {
    currentScreen = SCREEN_REMOTE;
    selectedIndex = 0;
    remoteStart();
  }
}

// The Tools list: the same row style and icons as Home, so more tools can join it.
void drawTools() {
  drawHeader("TOOLS");
  drawList(TOOL_COUNT, selectedIndex, CONTENT_TOP + 4, 30, 5, [](int i, int y, bool sel) {
    drawIcon(toolIcons[i], TEXT_MARGIN_X, y + 4, sel ? GxEPD_WHITE : GxEPD_BLACK);
    ui.setTextSize(2);
    ui.setCursor(TEXT_MARGIN_X + 30, y + 7);
    ui.print(toolItems[i]);
    ui.setTextSize(1);
    String note = i == TOOL_TIMER && timerActive() ? timerStatusText() : (i == TOOL_REMOTE && remoteLastHost.length() ? fitText(remoteLastHost, 16) : String(""));
    ui.setCursor(ROW_X + ROW_W - 12 - note.length() * 6, y + 11);
    ui.print(note);
  });
  drawFooter("Up/down: move   Press: open   Left: back");
}

// Sync can be opened from Home or from an empty screen; leaving it returns there.
void openSync(Screen returnTo) {
  syncReturnScreen = returnTo;
  currentScreen = SCREEN_SYNC;
  startSyncMode();
}

void closeSync() {
  stopSyncMode();
  if (syncReturnScreen == SCREEN_HOME) goHome(HOME_SYNC);
  else {
    currentScreen = syncReturnScreen;
    selectedIndex = 0;
  }
}

void handleInput(InputEvent ev) {
  // Only the Remote's Slides and Music screens give a medium press its own meaning.
  if (ev == INPUT_MEDIUM_PRESS && currentScreen != SCREEN_REMOTE_SLIDES && currentScreen != SCREEN_REMOTE_MUSIC) ev = INPUT_SELECT;
  migratedFileCount = 0;  // the one-time "Moved N files" footer goes away on first input
  lastInputAt = millis();
  if (ev == INPUT_LONG_PRESS) {
    if (scanPageCount) scanFinish();  // kept scan pages are saved, never lost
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
          case HOME_TODAY: currentScreen = SCREEN_GOALS; selectedIndex = 0; break;
          case HOME_READER: scanBooks(); currentScreen = SCREEN_READER_LIST; selectedIndex = 0; break;
          case HOME_WORKOUT: currentScreen = SCREEN_WORKOUT_HUB; break;
          case HOME_TOOLS: currentScreen = SCREEN_TOOLS; selectedIndex = 0; break;
          case HOME_PHOTOS: currentScreen = SCREEN_PHOTO_HUB; break;
          case HOME_NOTIFICATIONS: loadNotifications(); currentScreen = SCREEN_NOTIFICATIONS; selectedIndex = 0; break;
          case HOME_SYNC: openSync(SCREEN_HOME); break;
          case HOME_SETTINGS: currentScreen = SCREEN_SETTINGS; selectedIndex = 0; break;
        }
      }
      render(false);
      break;

    case SCREEN_GOALS: {
      int total = goalCount + 1; // final item is CLEAR COMPLETED
      if (ev == INPUT_LEFT) goHome(HOME_TODAY);
      else if (goalCount == 0 && ev == INPUT_SELECT) openSync(SCREEN_GOALS);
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
      if (ev == INPUT_LEFT) goHome(HOME_READER);
      else if (bookCount == 0 && ev == INPUT_SELECT) openSync(SCREEN_READER_LIST);
      else if (ev == INPUT_UP && bookCount) selectedIndex = (selectedIndex - 1 + bookCount) % bookCount;
      else if (ev == INPUT_DOWN && bookCount) selectedIndex = (selectedIndex + 1) % bookCount;
      else if (ev == INPUT_SELECT && bookCount) openBook(selectedIndex);
      render(false);
      break;

    case SCREEN_READER_PAGE:
      if (ev == INPUT_LEFT) {
        // Left turns back a page; with no earlier page to go to it leaves the book.
        if (previousOffsetCount > 0) {
          readerOffset = previousOffsets[--previousOffsetCount];
          loadReaderPage(readerOffset, false);
        } else {
          currentScreen = SCREEN_READER_LIST;
          selectedIndex = currentBook < 0 ? 0 : currentBook;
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
      bool bible = currentBookIsBible;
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
        goHome(HOME_WORKOUT);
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
          photoMessage = "";
          fullRefreshCountdown = min(fullRefreshCountdown, CAMERA_FULL_REFRESH_EVERY);
          lastCameraPreviewAt = 0;
          renderCameraPreview();
          return;
        }
      } else if (ev == INPUT_RIGHT) {
        scanPhotos();
        photoIndex = 0;
        currentScreen = SCREEN_GALLERY;
      } else if (ev == INPUT_DOWN) {
        openSync(SCREEN_PHOTO_HUB);
      } else if (ev == INPUT_LEFT) {
        goHome(HOME_PHOTOS);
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
      } else if ((ev == INPUT_DOWN || ev == INPUT_RIGHT) && photoCount) {
        photoIndex = (photoIndex + 1) % photoCount;
      } else if (ev == INPUT_SELECT && photoCount) {
        photoViewFill = false;
        loadPhotoView(photoIndex);  // shows "could not be read" if it fails
        currentScreen = SCREEN_PHOTO_VIEW;
      }
      render(false);
      break;

    case SCREEN_PHOTO_VIEW:
      if (ev == INPUT_LEFT) {
        currentScreen = SCREEN_GALLERY;
      } else if ((ev == INPUT_UP || ev == INPUT_DOWN) && photoCount) {
        if (ev == INPUT_UP) photoIndex = (photoIndex - 1 + photoCount) % photoCount;
        else photoIndex = (photoIndex + 1) % photoCount;
        loadPhotoView(photoIndex);
      } else if (ev == INPUT_SELECT && photoCount) {
        photoViewFill = !photoViewFill;  // whole photo <-> fill the screen
        loadPhotoView(photoIndex);
      } else if (ev == INPUT_RIGHT && photoCount) {
        toggleCurrentPhotoScreensaver();
      }
      render(false);
      break;

    case SCREEN_NOTIFICATIONS: {
      int total = notificationCount + 1; // final item is CLEAR NOTIFICATIONS
      if (ev == INPUT_LEFT) goHome(HOME_NOTIFICATIONS);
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
        closeSync();
        render(false);
      }
      break;

    case SCREEN_SETTINGS:
      if (ev == INPUT_LEFT) goHome(HOME_SETTINGS);
      else if (ev == INPUT_UP) selectedIndex = (selectedIndex - 1 + 4) % 4;
      else if (ev == INPUT_DOWN) selectedIndex = (selectedIndex + 1) % 4;
      else if (ev == INPUT_SELECT) {
        if (selectedIndex == 0) enterDeepSleep();
        if (selectedIndex == 1) { fullRefreshCountdown = 0; render(true); return; }
        if (selectedIndex == 2) reloadStorage();
        if (selectedIndex == 3) { currentScreen = SCREEN_ABOUT; selectedIndex = 0; }
      }
      render(false);
      break;

    case SCREEN_TOOLS:
      if (ev == INPUT_LEFT) goHome(HOME_TOOLS);
      else if (ev == INPUT_UP) selectedIndex = (selectedIndex - 1 + TOOL_COUNT) % TOOL_COUNT;
      else if (ev == INPUT_DOWN) selectedIndex = (selectedIndex + 1) % TOOL_COUNT;
      else if (ev == INPUT_SELECT) openTool(selectedIndex);
      render(false);
      break;

    case SCREEN_REMOTE:
    case SCREEN_REMOTE_SLIDES:
    case SCREEN_REMOTE_MUSIC:
      handleRemoteInput(ev);
      render(false);
      break;

    case SCREEN_SCAN:
    case SCREEN_SCAN_REVIEW:
      handleScanInput(ev);
      render(false);
      break;

    case SCREEN_TIMER:
    case SCREEN_TIMER_SET:
    case SCREEN_TIMER_RUN:
      handleTimerInput(ev);
      render(false);
      break;

    case SCREEN_ABOUT:
      if (ev == INPUT_LEFT || ev == INPUT_SELECT) {
        currentScreen = SCREEN_SETTINGS;
        selectedIndex = 3;
        render(false);
      }
      break;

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

// Shortens text to maxChars, ending in "..." when it had to cut.
String fitText(const String& text, int maxChars) {
  if ((int)text.length() <= maxChars) return text;
  if (maxChars <= 3) return text.substring(0, max(0, maxChars));
  String out = text.substring(0, maxChars - 3);
  out.trim();
  return out + "...";
}

// Like fitText, but keeps both ends ("A very long ti...the screen") so similar names in a
// list stay tell-apart.
String fitMiddle(const String& text, int maxChars) {
  if ((int)text.length() <= maxChars || maxChars < 9) return fitText(text, maxChars);
  int head = (maxChars - 3) * 3 / 5;
  int tail = maxChars - 3 - head;
  return text.substring(0, head) + "..." + text.substring(text.length() - tail);
}

// A book's display name: the file name without .txt.
String bookTitle(int index) {
  if (index < 0 || index >= bookCount) return "BOOK";
  String name = bookNames[index];
  String lower = name;
  lower.toLowerCase();
  if (lower.endsWith(".txt")) name = name.substring(0, name.length() - 4);
  return name;
}

void drawHeader(const char* title) {
  ui.fillRect(0, 0, UI_W, HEADER_H, GxEPD_BLACK);
  ui.setTextColor(GxEPD_WHITE);

  // Status row: date left; storage warning, phone icon and battery right.
  ui.setTextSize(1);
  ui.setCursor(TEXT_MARGIN_X - 9, STATUS_Y);
  String date = currentDateText();
  ui.print(date);
  // A running timer shows next to the date on every other screen.
  if (currentScreen != SCREEN_TIMER_RUN && timerActive()) {
    ui.setCursor(TEXT_MARGIN_X - 9 + (date.length() + 2) * 6, STATUS_Y);
    ui.print(timerStatusText());
  }

  String batt = String(batteryPercent) + "%";
  int x = UI_W - 9 - batt.length() * 6;
  ui.setCursor(x, STATUS_Y);
  ui.print(batt);
  if (phoneConnected) {
    x -= 16;
    ui.drawRoundRect(x, STATUS_Y - 2, 7, 11, 2, GxEPD_WHITE);
    ui.drawPixel(x + 3, STATUS_Y + 6, GxEPD_WHITE);
  }
  const char* storageFlag = !sdMounted ? "NO SD" : (storageFault ? "SD ERROR" : "");
  if (storageFlag[0]) {
    x -= 12 + (int)strlen(storageFlag) * 6;
    ui.setCursor(x, STATUS_Y);
    ui.print(storageFlag);
  }

  // Screen title centered on the lower row, cut with "..." when too long.
  String t = fitText(title, (UI_W - 16) / 12);
  ui.setTextSize(2);
  ui.setCursor((UI_W - (int)t.length() * 12) / 2, TITLE_Y);
  ui.print(t);

  ui.setTextColor(GxEPD_BLACK);
  ui.setTextSize(1);
}

void drawIcon(int item, int x, int y, uint16_t color) {
  if (item == ICON_TODAY) {  // calendar
    ui.drawRect(x, y + 1, 16, 15, color);
    ui.drawFastHLine(x, y + 5, 16, color);
    ui.drawFastVLine(x + 4, y - 1, 5, color);
    ui.drawFastVLine(x + 11, y - 1, 5, color);
  } else if (item == ICON_READER) {  // open book
    ui.drawRect(x, y + 1, 16, 14, color);
    ui.drawFastVLine(x + 8, y + 2, 12, color);
    ui.drawLine(x + 2, y + 4, x + 6, y + 5, color);
    ui.drawLine(x + 10, y + 5, x + 14, y + 4, color);
  } else if (item == ICON_WORKOUT) {  // dumbbell
    ui.drawFastHLine(x + 3, y + 8, 11, color);
    ui.drawRect(x, y + 4, 3, 9, color);
    ui.drawRect(x + 14, y + 4, 3, 9, color);
    ui.drawFastVLine(x + 4, y + 6, 5, color);
    ui.drawFastVLine(x + 12, y + 6, 5, color);
  } else if (item == ICON_TIMER) {  // stopwatch
    ui.drawCircle(x + 8, y + 10, 6, color);
    ui.drawFastHLine(x + 6, y + 1, 5, color);
    ui.drawFastVLine(x + 8, y + 2, 2, color);
    ui.drawLine(x + 8, y + 10, x + 8, y + 6, color);
    ui.drawLine(x + 8, y + 10, x + 11, y + 10, color);
  } else if (item == ICON_REMOTE) {  // Bluetooth rune
    ui.drawLine(x + 8, y + 1, x + 8, y + 16, color);
    ui.drawLine(x + 8, y + 1, x + 12, y + 5, color);
    ui.drawLine(x + 12, y + 5, x + 4, y + 12, color);
    ui.drawLine(x + 8, y + 16, x + 12, y + 12, color);
    ui.drawLine(x + 12, y + 12, x + 4, y + 5, color);
  } else if (item == ICON_TOOLS) {  // wrench
    ui.drawCircle(x + 12, y + 5, 4, color);
    ui.fillRect(x + 12, y + 1, 5, 4, color == GxEPD_BLACK ? GxEPD_WHITE : GxEPD_BLACK);
    for (int t = -1; t <= 1; t++) ui.drawLine(x + 9 + t, y + 8, x + 2 + t, y + 15, color);
  } else if (item == ICON_SCAN) {  // page with scan corners
    ui.drawRect(x + 4, y + 2, 10, 14, color);
    ui.drawFastHLine(x + 6, y + 6, 6, color);
    ui.drawFastHLine(x + 6, y + 9, 6, color);
    ui.drawFastHLine(x + 6, y + 12, 4, color);
    ui.drawFastHLine(x, y, 3, color);
    ui.drawFastVLine(x, y, 3, color);
    ui.drawFastHLine(x + 15, y + 17, 3, color);
    ui.drawFastVLine(x + 17, y + 15, 3, color);
  } else if (item == ICON_PHOTOS) {  // camera
    ui.drawRoundRect(x, y + 3, 17, 13, 2, color);
    ui.drawRect(x + 4, y + 1, 6, 3, color);
    ui.drawCircle(x + 8, y + 9, 3, color);
  } else if (item == ICON_NOTIFICATIONS) {  // bell
    ui.drawLine(x + 4, y + 12, x + 4, y + 6, color);
    ui.drawLine(x + 12, y + 12, x + 12, y + 6, color);
    ui.drawCircle(x + 8, y + 6, 4, color);
    ui.fillRect(x + 5, y + 6, 7, 6, color == GxEPD_BLACK ? GxEPD_WHITE : GxEPD_BLACK);
    ui.drawFastHLine(x + 2, y + 12, 13, color);
    ui.drawFastHLine(x + 7, y + 14, 3, color);
  } else if (item == ICON_SYNC) {  // phone with signal arcs
    ui.drawRoundRect(x + 1, y + 2, 8, 13, 2, color);
    ui.drawPixel(x + 5, y + 12, color);
    ui.drawLine(x + 12, y + 5, x + 13, y + 8, color);
    ui.drawLine(x + 13, y + 8, x + 12, y + 11, color);
    ui.drawLine(x + 15, y + 3, x + 16, y + 8, color);
    ui.drawLine(x + 16, y + 8, x + 15, y + 13, color);
  } else if (item == ICON_SETTINGS) {  // gear
    ui.drawCircle(x + 8, y + 8, 5, color);
    ui.drawCircle(x + 8, y + 8, 2, color);
    for (int a = 0; a < 8; a++) {
      float r = a * PI / 4;
      ui.drawLine(x + 8 + (int)round(cos(r) * 5), y + 8 + (int)round(sin(r) * 5),
                  x + 8 + (int)round(cos(r) * 7), y + 8 + (int)round(sin(r) * 7), color);
    }
  }
}

void drawHomeMenu() {
  // Every item fits between the header and footer; rows share the space evenly.
  const int rowH = min(23, (FOOTER_LINE_Y - CONTENT_TOP) / HOME_COUNT);
  const int top = CONTENT_TOP + (FOOTER_LINE_Y - CONTENT_TOP - rowH * HOME_COUNT) / 2;
  for (int i = 0; i < HOME_COUNT; i++) {
    int y = top + i * rowH;
    bool selected = i == selectedIndex;
    uint16_t fg = selected ? GxEPD_WHITE : GxEPD_BLACK;
    if (selected) ui.fillRoundRect(ROW_X, y, ROW_W, rowH - 1, 4, GxEPD_BLACK);
    ui.setTextColor(fg);
    drawIcon(i, TEXT_MARGIN_X, y + (rowH - 18) / 2, fg);  // home items use the first icons in order
    ui.setTextSize(2);
    ui.setCursor(TEXT_MARGIN_X + 30, y + (rowH - 15) / 2);
    ui.print(homeItems[i]);
    if (i == HOME_NOTIFICATIONS && notificationCount) {
      ui.setTextSize(1);
      String n = String(notificationCount);
      ui.setCursor(ROW_X + ROW_W - 12 - n.length() * 6, y + (rowH - 7) / 2);
      ui.print(n);
    }
  }
  ui.setTextColor(GxEPD_BLACK);
  ui.setTextSize(1);
}

// Footer hint on the left, optional short status (page %, counts) on the right.
void drawFooter(const char* text, const String& right) {
  ui.drawFastHLine(0, FOOTER_LINE_Y, UI_W, GxEPD_BLACK);
  ui.setTextSize(1);
  ui.setTextColor(GxEPD_BLACK);
  int room = (UI_W - 2 * (TEXT_MARGIN_X - 8)) / 6 - (right.length() ? right.length() + 2 : 0);
  ui.setCursor(TEXT_MARGIN_X - 8, FOOTER_TEXT_Y);
  ui.print(fitText(text, room));
  if (right.length()) {
    ui.setCursor(UI_W - (TEXT_MARGIN_X - 8) - right.length() * 6, FOOTER_TEXT_Y);
    ui.print(right);
  }
}

void drawWorkoutTimer() {
  if (!workoutTimerRunning) return;
  String t = String("TIME ") + workoutTimerText();
  ui.setTextColor(GxEPD_WHITE);
  ui.setTextSize(1);
  ui.setCursor((UI_W - (int)t.length() * 6) / 2, STATUS_Y);
  ui.print(t);
  ui.setTextColor(GxEPD_BLACK);
}

// One scrolling list layout for every list screen: rows of rowH starting at top, the
// selected row filled black with white text, and a scroll bar when not everything fits.
// drawRow(index, y, selected) prints one row; the text colour is already set.
void drawList(int count, int selected, int top, int rowH, int visible, RowDrawer drawRow) {
  int first = constrain(selected - visible / 2, 0, max(0, count - visible));
  bool scroll = count > visible;
  int w = ROW_W - (scroll ? 7 : 0);
  for (int row = 0, i = first; i < count && row < visible; row++, i++) {
    int y = top + row * rowH;
    bool sel = i == selected;
    if (sel) ui.fillRoundRect(ROW_X, y, w, rowH - 3, 4, GxEPD_BLACK);
    ui.setTextColor(sel ? GxEPD_WHITE : GxEPD_BLACK);
    ui.setTextSize(1);
    drawRow(i, y, sel);
  }
  ui.setTextColor(GxEPD_BLACK);
  ui.setTextSize(1);
  if (scroll) {
    int trackH = visible * rowH - 3;
    int thumbH = max(10, trackH * visible / count);
    int thumbY = top + (trackH - thumbH) * first / max(1, count - visible);
    ui.drawFastVLine(ROW_X + ROW_W - 2, top, trackH, GxEPD_BLACK);
    ui.fillRect(ROW_X + ROW_W - 4, thumbY, 5, thumbH, GxEPD_BLACK);
  }
}

// The button under a list (CLEAR COMPLETED, CLEAR NOTIFICATIONS), right-aligned.
void drawListButton(const char* label, bool selected) {
  int w = strlen(label) * 6 + 32;
  int x = ROW_X + ROW_W - w;
  if (selected) ui.fillRoundRect(x, LIST_BUTTON_Y, w, 25, 5, GxEPD_BLACK);
  else ui.drawRoundRect(x, LIST_BUTTON_Y, w, 25, 5, GxEPD_BLACK);
  ui.setTextColor(selected ? GxEPD_WHITE : GxEPD_BLACK);
  ui.setTextSize(1);
  ui.setCursor(x + 16, LIST_BUTTON_Y + 9);
  ui.print(label);
  ui.setTextColor(GxEPD_BLACK);
}

// Empty list: a short headline and a one-line hint, plus a card notice where files are
// expected on the card.
void drawEmptyState(const char* title, const char* hint, bool needsCard) {
  ui.setTextColor(GxEPD_BLACK);
  ui.setTextSize(2);
  ui.setCursor(TEXT_MARGIN_X, 86);
  ui.print(title);
  ui.setTextSize(1);
  ui.setCursor(TEXT_MARGIN_X, 114);
  ui.print(fitText(hint, (UI_W - 2 * TEXT_MARGIN_X) / 6));
  if (needsCard && !sdMounted) {
    ui.setCursor(TEXT_MARGIN_X, 134);
    ui.print("No SD card: insert one, then Settings > Check for SD card.");
  }
}

// Size-2 menu rows (Settings).
void drawMenu(const char* const* items, int count, int selected, int top) {
  static const char* const* menuItems;
  menuItems = items;
  int visible = max(1, (LIST_BOTTOM - top) / 28);
  drawList(count, selected, top, 28, visible, [](int i, int y, bool) {
    ui.setTextSize(2);
    ui.setCursor(TEXT_MARGIN_X, y + 5);
    ui.print(menuItems[i]);
  });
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
    ui.setCursor(x, y + line * lineHeight);
    ui.print(chunk);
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
  return durationText((millis() - workoutStartedAt) / 1000UL);
}

String weightLabel(const Exercise& ex, int weight) {
  if (weight == 0 && ex.bodyweightAllowed) return "BW";
  return String(weight) + " lb";
}

// Circular menu: pushing the joystick toward a label selects it at once.
void drawWheel(const char* top, const char* right, const char* bottom, const char* left, const char* center) {
  const int cx = UI_W / 2;
  const int cy = 128;
  ui.drawCircle(cx, cy, 42, GxEPD_BLACK);
  ui.drawCircle(cx, cy, 43, GxEPD_BLACK);
  ui.setTextSize(2);
  ui.setCursor(cx - (int)strlen(center) * 6, cy - 7);
  ui.print(center);

  struct WheelItem { const char* text; int x; int y; int w; };
  const WheelItem items[4] = {
    {top,    140, 62, 136},
    {right,  288, 128, 122},
    {bottom, 140, 196, 136},
    {left,     6, 128, 122}
  };
  for (const WheelItem& item : items) {
    int textSize = ((int)strlen(item.text) * 12 > item.w - 4) ? 1 : 2;
    int charW = textSize == 1 ? 6 : 12;
    int textW = strlen(item.text) * charW;
    ui.setTextSize(textSize);
    ui.setCursor(max(item.x + 2, item.x + (item.w - textW) / 2), item.y - (textSize == 1 ? 4 : 7));
    ui.print(item.text);
  }
  ui.drawLine(cx, cy - 44, cx, 74, GxEPD_BLACK);
  ui.drawLine(cx + 44, cy, 286, cy, GxEPD_BLACK);
  ui.drawLine(cx, cy + 44, cx, 184, GxEPD_BLACK);
  ui.drawLine(cx - 44, cy, 130, cy, GxEPD_BLACK);
  ui.setTextSize(1);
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

String durationText(uint32_t totalSeconds) {
  uint32_t hours = totalSeconds / 3600UL;
  uint32_t minutes = (totalSeconds % 3600UL) / 60UL;
  uint32_t seconds = totalSeconds % 60UL;
  char buf[16];
  if (hours > 0) snprintf(buf, sizeof(buf), "%lu:%02lu:%02lu", (unsigned long)hours, (unsigned long)minutes, (unsigned long)seconds);
  else snprintf(buf, sizeof(buf), "%02lu:%02lu", (unsigned long)minutes, (unsigned long)seconds);
  return String(buf);
}

String percentText(uint32_t pos, uint32_t size) {
  if (!size) return "";
  return String(min(100, (int)((pos * 100ULL) / size))) + "%";
}

void drawCurrentScreen() {
  ui.fillScreen(GxEPD_WHITE);
  ui.setTextColor(GxEPD_BLACK);
  ui.setTextSize(1);

  switch (currentScreen) {
    case SCREEN_HOME: {
      drawHeader("INK");
      drawHomeMenu();
      if (migratedFileCount > 0) drawFooter((String("Moved ") + migratedFileCount + " files into /ink on the SD card").c_str());
      else drawFooter("Move: joystick   Select: press   Sleep: hold");
      break;
    }

    case SCREEN_GOALS: {
      drawHeader("TODAY");
      if (!goalCount) {
        drawEmptyState("No goals yet.", "Press to open Sync and add them from your phone.");
        drawFooter("Press: open Sync   Left: back");
        break;
      }
      drawList(goalCount, selectedIndex, CONTENT_TOP, 26, 5, [](int i, int y, bool sel) {
        uint16_t fg = sel ? GxEPD_WHITE : GxEPD_BLACK;
        ui.drawRect(TEXT_MARGIN_X, y + 5, 13, 13, fg);
        if (goals[i].done) {
          ui.drawLine(TEXT_MARGIN_X + 2, y + 11, TEXT_MARGIN_X + 6, y + 16, fg);
          ui.drawLine(TEXT_MARGIN_X + 6, y + 16, TEXT_MARGIN_X + 12, y + 7, fg);
        }
        ui.setCursor(TEXT_MARGIN_X + 22, y + 8);
        ui.print(fitText(goals[i].text, 58));
      });
      int done = 0;
      for (int i = 0; i < goalCount; i++) done += goals[i].done ? 1 : 0;
      drawListButton("CLEAR COMPLETED", selectedIndex == goalCount);
      drawFooter("Up/down: move   Press: check   Left: back", String(done) + "/" + String(goalCount) + " done");
      break;
    }

    case SCREEN_READER_LIST: {
      drawHeader("READER");
      if (!bookCount) {
        drawEmptyState("No books yet.", "Copy .txt books to /ink/books, or press to upload by Sync.", true);
        drawFooter("Press: open Sync   Left: back");
        break;
      }
      drawList(bookCount, selectedIndex, CONTENT_TOP, 26, 6, [](int i, int y, bool) {
        ui.setCursor(TEXT_MARGIN_X, y + 8);
        ui.print(fitMiddle(bookTitle(i), 64));
      });
      drawFooter("Up/down: move   Press: open   Left: back", String(bookCount) + (bookCount == 1 ? " book" : " books"));
      break;
    }

    case SCREEN_READER_PAGE: {
      drawHeader(bookTitle(currentBook).c_str());
      drawWrapped(readerPageText, TEXT_MARGIN_X - 6, CONTENT_TOP + 8, 65, 16, readerMessage.length() ? 8 : 10);
      if (readerMessage.length()) {
        ui.fillRect(ROW_X, 186, ROW_W, 25, GxEPD_WHITE);
        ui.drawRoundRect(ROW_X, 186, ROW_W, 25, 4, GxEPD_BLACK);
        ui.setCursor(TEXT_MARGIN_X - 4, 195);
        ui.print(fitText(readerMessage, 64));
      }
      drawFooter("Left/right: page   Down: books   Press: tools", percentText(readerPageStart, readerBookSize));
      break;
    }

    case SCREEN_READER_TOOLS: {
      drawHeader("READER TOOLS");
      drawWheel("BOOKMARK", "BOOKMARKS", currentBookIsBible ? "BIBLE LOOKUP" : "CHAPTER LOOKUP", "BACK", "READ");
      drawFooter("Push a direction to select");
      break;
    }

    case SCREEN_READER_BOOKMARKS: {
      drawHeader("BOOKMARKS");
      if (!readerBookmarkCount) {
        drawEmptyState("No bookmarks yet.", "Reader Tools > Bookmark saves the current page.");
        drawFooter("Left: back");
        break;
      }
      drawList(readerBookmarkCount, readerBookmarkIndex, CONTENT_TOP, 26, 6, [](int i, int y, bool) {
        ui.setCursor(TEXT_MARGIN_X, y + 8);
        ui.print("Bookmark ");
        ui.print(i + 1);
        String pct = percentText(readerBookmarks[i], readerBookSize);
        ui.setCursor(ROW_X + ROW_W - 18 - pct.length() * 6, y + 8);
        ui.print(pct);
      });
      drawFooter("Press: open   Right: delete   Left: back");
      break;
    }

    case SCREEN_BIBLE_LOOKUP: {
      bool bible = currentBookIsBible;
      drawHeader(bible ? "BIBLE LOOKUP" : "CHAPTER LOOKUP");
      if (bible) {
        const int xs[4] = {8, 160, 250, 340};
        const int ws[4] = {144, 82, 82, 68};
        const char* labels[4] = {"BOOK", "CHAPTER", "VERSE", "GO"};
        for (int i = 0; i < 4; i++) {
          bool sel = i == bibleLookupField;
          if (sel) ui.fillRoundRect(xs[i], 72, ws[i], 68, 6, GxEPD_BLACK);
          else ui.drawRoundRect(xs[i], 72, ws[i], 68, 6, GxEPD_BLACK);
          ui.setTextColor(sel ? GxEPD_WHITE : GxEPD_BLACK);
          ui.setTextSize(1);
          ui.setCursor(xs[i] + 8, 82);
          ui.print(labels[i]);
          ui.setTextSize(i == 0 ? 1 : 2);
          if (i == 0) { ui.setCursor(xs[i] + 8, 112); ui.print(fitText(bibleBooks[bibleBookIndex], 22)); }
          else if (i == 1) { ui.setCursor(xs[i] + 8, 106); ui.print(bibleChapter); }
          else if (i == 2) { ui.setCursor(xs[i] + 8, 106); ui.print(bibleVerse); }
          else { ui.setCursor(xs[i] + 22, 106); ui.print("GO"); }
        }
        ui.setTextColor(GxEPD_BLACK);
        ui.setTextSize(1);
        ui.setCursor(TEXT_MARGIN_X, 154);
        ui.print("Find: ");
        ui.print(String(bibleBooks[bibleBookIndex]) + " " + String(bibleChapter) + ":" + String(bibleVerse));
      } else {
        const int x1 = 52, x2 = 244;
        for (int i = 0; i < 2; i++) {
          int x = i == 0 ? x1 : x2, w = i == 0 ? 150 : 120;
          bool sel = bibleLookupField == i;
          if (sel) ui.fillRoundRect(x, 72, w, 78, 6, GxEPD_BLACK);
          else ui.drawRoundRect(x, 72, w, 78, 6, GxEPD_BLACK);
          ui.setTextColor(sel ? GxEPD_WHITE : GxEPD_BLACK);
          ui.setTextSize(1);
          ui.setCursor(x + 12, 84);
          ui.print(i == 0 ? "CHAPTER" : "FIND");
          ui.setTextSize(3);
          ui.setCursor(x + 12, 110);
          if (i == 0) ui.print(bibleChapter);
          else ui.print("GO");
        }
        ui.setTextColor(GxEPD_BLACK);
        ui.setTextSize(1);
        ui.setCursor(TEXT_MARGIN_X, 164);
        ui.print("Looks for a heading such as Chapter ");
        ui.print(bibleChapter);
      }
      if (bibleLookupMessage.length()) {
        ui.setCursor(TEXT_MARGIN_X, 186);
        ui.print(fitText(bibleLookupMessage, 64));
      }
      drawFooter("Left/right: field   Up/down: change   Press: next/go");
      break;
    }

    case SCREEN_WORKOUT_HUB: {
      drawHeader("WORKOUT");
      drawWorkoutTimer();
      drawWheel("WORKOUT", "ADD EXERCISE", "HISTORY", "EXIT", "GYM");
      drawFooter("Push a direction to select");
      break;
    }

    case SCREEN_WORKOUT_CATEGORY: {
      drawHeader(editingRoutine ? "EDIT ROUTINE" : "CHOOSE WORKOUT");
      drawWorkoutTimer();
      drawWheel("PUSH", "BACK", "LEGS", "EXIT", editingRoutine ? "EDIT" : "START");
      drawFooter("Push a direction to select   Left: workout menu");
      break;
    }

    case SCREEN_WORKOUT_EXERCISES: {
      String title = String(categoryName(activeCategory)) + " WORKOUT";
      drawHeader(title.c_str());
      drawWorkoutTimer();
      drawList(categoryExerciseCount(activeCategory) + 1, exerciseListIndex, CONTENT_TOP, 26, 6, [](int item, int y, bool) {
        ui.setCursor(TEXT_MARGIN_X, y + 8);
        if (item == 0) {
          ui.print("START ROUTINE  (");
          ui.print(routineExerciseCount(activeCategory));
          ui.print(" exercises)");
          return;
        }
        int idx = categoryExerciseAt(activeCategory, item - 1);
        if (idx < 0) return;
        Exercise& ex = exercises[idx];
        ui.print(fitText(ex.name, 30));
        ui.setCursor(206, y + 8);
        ui.print("PB ");
        if (ex.pbWeight > 0) { ui.print(ex.pbWeight); ui.print("lb"); } else ui.print("--");
        ui.setCursor(288, y + 8);
        ui.print("Last ");
        if (ex.lastSets > 0) {
          ui.print(ex.lastSets); ui.print("x"); ui.print(ex.lastReps); ui.print(" ");
          ui.print(weightLabel(ex, ex.lastWeight));
        } else ui.print("--");
      });
      drawFooter("Up/down: move   Press: open   Left: categories");
      break;
    }

    case SCREEN_WORKOUT_ROUTINE_EDIT: {
      String title = String("EDIT ") + categoryName(activeCategory) + " ROUTINE";
      drawHeader(title.c_str());
      drawWorkoutTimer();
      drawList(categoryExerciseCount(activeCategory), routineEditIndex, CONTENT_TOP, 26, 6, [](int pos, int y, bool sel) {
        int idx = categoryExerciseAt(activeCategory, pos);
        if (idx < 0) return;
        uint16_t fg = sel ? GxEPD_WHITE : GxEPD_BLACK;
        ui.drawRect(TEXT_MARGIN_X, y + 4, 15, 15, fg);
        if (routineRank[idx] > 0) ui.fillRect(TEXT_MARGIN_X + 4, y + 8, 7, 7, fg);
        ui.setCursor(TEXT_MARGIN_X + 24, y + 8);
        ui.print(exercises[idx].name);
        ui.setCursor(330, y + 8);
        if (routineRank[idx] > 0) { ui.print("#"); ui.print(routineRank[idx]); }
        else ui.print("optional");
      });
      drawFooter("Press: add/remove (order added = workout order)   Left: back");
      break;
    }

    case SCREEN_WORKOUT_COMPLETE: {
      drawHeader("WORKOUT COMPLETE");
      String summary = String(categoryName(activeCategory)) + "  -  " + String(lastWorkoutExerciseCount) + " exercises";
      ui.setCursor((UI_W - summary.length() * 6) / 2, 66);
      ui.print(summary);
      String t = durationText(lastWorkoutDurationSeconds);
      ui.drawRoundRect(92, 88, 232, 80, 8, GxEPD_BLACK);
      ui.setCursor(178, 100);
      ui.print("TOTAL TIME");
      ui.setTextSize(3);
      ui.setCursor((UI_W - t.length() * 18) / 2, 124);
      ui.print(t);
      ui.setTextSize(1);
      drawFooter("Press or Left: workout menu");
      break;
    }

    case SCREEN_WORKOUT_LOG: {
      Exercise& ex = exercises[activeExerciseIndex];
      drawHeader(ex.name);
      drawWorkoutTimer();
      ui.setCursor(ROW_X + 2, 50);
      ui.print("PB ");
      if (ex.pbWeight > 0) { ui.print(ex.pbWeight); ui.print("lb"); } else ui.print("--");
      ui.setCursor(86, 50);
      ui.print("LAST ");
      if (ex.lastSets > 0) { ui.print(ex.lastSets); ui.print("x"); ui.print(ex.lastReps); ui.print(" @ "); ui.print(weightLabel(ex, ex.lastWeight)); }
      else ui.print("--");
      if (exerciseLastSetReps[activeExerciseIndex] > 0) {
        ui.setCursor(280, 50);
        ui.print("FINAL "); ui.print(exerciseLastSetReps[activeExerciseIndex]); ui.print(" @ ");
        ui.print(weightLabel(ex, exerciseLastSetWeight[activeExerciseIndex]));
      }
      const int topY = 62, topH = 62;
      const int topX[3] = {8, 144, 280};
      const char* labels[3] = {"SETS", "REPS", "WEIGHT"};
      for (int i = 0; i < 3; i++) {
        bool sel = i == logField;
        if (sel) ui.fillRoundRect(topX[i], topY, 128, topH, 6, GxEPD_BLACK);
        else ui.drawRoundRect(topX[i], topY, 128, topH, 6, GxEPD_BLACK);
        ui.setTextColor(sel ? GxEPD_WHITE : GxEPD_BLACK);
        ui.setTextSize(1);
        ui.setCursor(topX[i] + 9, topY + 9);
        ui.print(labels[i]);
        String v = i == 0 ? String(currentSets) : (i == 1 ? String(currentReps) : weightLabel(ex, currentWeight));
        int size = v.length() > 5 ? 2 : 3;
        ui.setTextSize(size);
        ui.setCursor(topX[i] + (128 - (int)v.length() * 6 * size) / 2, topY + 28);
        ui.print(v);
      }
      ui.setTextColor(GxEPD_BLACK);
      ui.setTextSize(1);
      ui.setCursor(ROW_X + 2, 132);
      ui.print("LAST SET");
      const int sy = 144;
      const int sx[2] = {8, 128};
      const int sw[2] = {112, 122};
      const char* sl[2] = {"REPS", "WEIGHT"};
      for (int j = 0; j < 2; j++) {
        int field = j + 3;
        bool sel = field == logField;
        if (sel) ui.fillRoundRect(sx[j], sy, sw[j], 62, 5, GxEPD_BLACK);
        else ui.drawRoundRect(sx[j], sy, sw[j], 62, 5, GxEPD_BLACK);
        ui.setTextColor(sel ? GxEPD_WHITE : GxEPD_BLACK);
        ui.setTextSize(1);
        ui.setCursor(sx[j] + 8, sy + 9);
        ui.print(sl[j]);
        String v = field == 3 ? String(currentFinalReps) : weightLabel(ex, currentFinalWeight);
        ui.setTextSize(2);
        ui.setCursor(sx[j] + (sw[j] - (int)v.length() * 12) / 2, sy + 32);
        ui.print(v);
      }
      bool logSel = logField == 5;
      if (logSel) ui.fillRoundRect(262, 144, 146, 62, 7, GxEPD_BLACK);
      else ui.drawRoundRect(262, 144, 146, 62, 7, GxEPD_BLACK);
      ui.setTextColor(logSel ? GxEPD_WHITE : GxEPD_BLACK);
      ui.setTextSize(3);
      ui.setCursor(262 + (146 - 54) / 2, 165);
      ui.print("LOG");
      ui.setTextColor(GxEPD_BLACK);
      ui.setTextSize(1);
      drawFooter("Left/right: field   Up/down: change   Press: next/log");
      break;
    }

    case SCREEN_WORKOUT_HISTORY: {
      drawHeader("WORKOUT HISTORY");
      drawWorkoutTimer();
      if (!workoutHistoryCount) {
        drawEmptyState("No workouts logged yet.", "Logged exercises show here, newest first.");
        drawFooter("Left: back");
        break;
      }
      drawList(workoutHistoryCount, selectedIndex, CONTENT_TOP, 32, 5, [](int i, int y, bool) {
        HistoryEntry& h = workoutHistory[i];
        const Exercise& ex = exercises[h.exerciseIndex];
        ui.setCursor(TEXT_MARGIN_X, y + 6);
        ui.print(ex.name);
        ui.setCursor(250, y + 6);
        ui.print(h.sets); ui.print("x"); ui.print(h.reps); ui.print(" @ "); ui.print(weightLabel(ex, h.weight));
        if (h.finalReps > 0) {
          ui.setCursor(250, y + 17);
          ui.print("last "); ui.print(h.finalReps); ui.print(" @ "); ui.print(weightLabel(ex, h.finalWeight));
        }
      });
      drawFooter("Press: repeat exercise   Left: back");
      break;
    }

    case SCREEN_PHOTO_HUB: {
      drawHeader("PHOTOS");
      drawWheel("CAMERA", "GALLERY", "PHONE SYNC", "EXIT", "PHOTO");
      drawFooter("Push a direction to select");
      break;
    }

    case SCREEN_CAMERA:
      drawPhotoScreen();
      break;

    case SCREEN_GALLERY: {
      drawHeader("PHOTO GALLERY");
      if (!photoCount) {
        drawEmptyState("No photos yet.", "Open Camera and press the joystick to take one.", true);
        drawFooter("Left: back");
        break;
      }
      drawGalleryGrid();
      drawFooter("Up/down: move   Press: view   Left: back", String(photoIndex + 1) + "/" + String(photoCount));
      break;
    }

    case SCREEN_PHOTO_VIEW: {
      drawPhotoScreen();
      break;
    }

    case SCREEN_NOTIFICATIONS: {
      drawHeader("NOTIFICATIONS");
      if (!notificationCount) {
        drawEmptyState("Nothing new.", "Use Sync to send a note from your phone.");
        drawFooter("Left: back");
        break;
      }
      drawList(notificationCount, selectedIndex, CONTENT_TOP, 26, 5, [](int i, int y, bool) {
        ui.setCursor(TEXT_MARGIN_X, y + 8);
        ui.print(fitText(notifications[i], 63));
      });
      drawListButton("CLEAR NOTIFICATIONS", selectedIndex == notificationCount);
      drawFooter("Up/down: move   Press: clear   Left: back");
      break;
    }

    case SCREEN_SYNC: {
      drawHeader("SYNC");
      ui.setCursor(TEXT_MARGIN_X, 60);
      ui.print("Connect your phone to:");
      ui.setTextSize(2);
      ui.setCursor(TEXT_MARGIN_X, 76);
      ui.print(syncSSID);
      ui.setTextSize(1);
      ui.setCursor(TEXT_MARGIN_X, 102);
      ui.print("Password: ");
      ui.print(SYNC_PASSWORD);
      ui.setCursor(TEXT_MARGIN_X, 120);
      ui.print("Then open: http://192.168.4.1");
      ui.setCursor(TEXT_MARGIN_X, 146);
      ui.print("Today list, notes, books, photos and the date.");
      ui.setCursor(TEXT_MARGIN_X, 164);
      ui.print(sdMounted ? "Files go to /ink on the microSD card." : "No SD card: files go to internal flash.");
      drawFooter("Press or Left: exit Sync");
      break;
    }

    case SCREEN_SETTINGS: {
      drawHeader("SETTINGS");
      ui.setCursor(TEXT_MARGIN_X, 54);
      ui.print(storageSummary());
      if (sdMounted) {
        String clock = String(sdClockHz / 1000000UL) + " MHz";
        ui.setCursor(ROW_X + ROW_W - 10 - clock.length() * 6, 54);
        ui.print(clock);
      }
      const char* settingsItems[] = {"Sleep now", "Full refresh", sdMounted ? "Remount SD card" : "Check for SD card", "About"};
      drawMenu(settingsItems, 4, selectedIndex, 70);
      drawFooter("Press: choose   Left: back   Hold anywhere: sleep");
      break;
    }

    case SCREEN_TOOLS:
      drawTools();
      break;

    case SCREEN_REMOTE:
      drawRemoteMenu();
      break;

    case SCREEN_REMOTE_SLIDES:
      drawRemoteSlides();
      break;

    case SCREEN_REMOTE_MUSIC:
      drawRemoteMusic();
      break;

    case SCREEN_SCAN:
      drawScanLive();
      break;

    case SCREEN_SCAN_REVIEW:
      drawScanReview();
      break;

    case SCREEN_TIMER:
      drawTimerMenu();
      break;

    case SCREEN_TIMER_SET:
      drawTimerSet();
      break;

    case SCREEN_TIMER_RUN:
      drawTimerRun();
      break;

    case SCREEN_ABOUT: {
      drawHeader("ABOUT");
      ui.setTextSize(2);
      ui.setCursor(TEXT_MARGIN_X, 62);
      ui.print("Ink Handheld " INK_VERSION);
      ui.setTextSize(1);
      ui.setCursor(TEXT_MARGIN_X, 92);
      ui.print("XIAO ESP32S3 Sense, 3.7 inch 416x240 e-paper");
      ui.setCursor(TEXT_MARGIN_X, 110);
      ui.print("Today, reader, workout, timer, camera, scan, remote");
      ui.setCursor(TEXT_MARGIN_X, 136);
      ui.print(storageSummary());
      ui.setCursor(TEXT_MARGIN_X, 154);
      ui.print("Battery ");
      ui.print(batteryVoltage, 2);
      ui.print(" V");
      drawFooter("Press or Left: back");
      break;
    }
  }
}

// Draws the current screen into the RAM frame, then sends only what changed: nothing at
// all when the frame is identical, otherwise a partial refresh of the band of rows that
// changed. A full refresh clears ghosting every FULL_REFRESH_EVERY partial updates
// (CAMERA_FULL_REFRESH_EVERY on the live camera preview), or when forced.
void render(bool forceFull) {
  drawCurrentScreen();
  if (invertFrame) {
    uint8_t* buf = ui.getBuffer();
    for (size_t i = 0; i < sizeof(shownFrame); i++) buf[i] = ~buf[i];
  }
  const uint8_t* frame = ui.getBuffer();
  const int rowBytes = (UI_W + 7) / 8;
  int y0 = -1, y1 = -1;
  for (int y = 0; y < UI_H; y++) {
    if (memcmp(frame + y * rowBytes, shownFrame + y * rowBytes, rowBytes) != 0) {
      if (y0 < 0) y0 = y;
      y1 = y;
    }
  }
  if (!forceFull && shownFrameValid && y0 < 0) return;

  bool full = forceFull || !shownFrameValid || fullRefreshCountdown <= 0;
  if (full) {
    display.setFullWindow();
    fullRefreshCountdown = currentScreen == SCREEN_CAMERA || currentScreen == SCREEN_SCAN ? CAMERA_FULL_REFRESH_EVERY
                           : currentScreen == SCREEN_TIMER_RUN ? TIMER_FULL_REFRESH_EVERY
                                                               : FULL_REFRESH_EVERY;
  } else {
    display.setPartialWindow(0, y0, UI_W, y1 - y0 + 1);
    fullRefreshCountdown--;
  }
  display.firstPage();
  do {
    display.drawBitmap(0, 0, frame, UI_W, UI_H, GxEPD_WHITE, GxEPD_BLACK);
  } while (display.nextPage());
  memcpy(shownFrame, frame, sizeof(shownFrame));
  shownFrameValid = true;
}

// -----------------------------------------------------------------------------
// DEEP SLEEP / "POWER" BUTTON BEHAVIOR
// -----------------------------------------------------------------------------
void enterDeepSleep() {
  if (syncModeActive) stopSyncMode();
  remoteStop();

  bool haveScreensaver = loadScreensaverThumbnail();
  ui.fillScreen(GxEPD_WHITE);
  ui.setTextColor(GxEPD_BLACK);
  if (haveScreensaver && photoBWValid) {
    // E-paper keeps this image visible with zero display refresh power during sleep.
    drawPhotoCentered();
  } else {
    ui.setTextSize(2);
    ui.setCursor(58, 104);
    ui.print("Sleeping");
    ui.setTextSize(1);
    ui.setCursor(58, 132);
    ui.print("Press joystick to wake");
  }
  if (timerCounts() && rtcTimer.running) {
    drawPhotoTag(4, UI_H - 21, String(timerModeName()) + " running: wakes when it ends");
  }
  display.setFullWindow();
  display.firstPage();
  do {
    display.drawBitmap(0, 0, ui.getBuffer(), UI_W, UI_H, GxEPD_WHITE, GxEPD_BLACK);
  } while (display.nextPage());
  memcpy(shownFrame, ui.getBuffer(), sizeof(shownFrame));

  // Do not use display.hibernate() when RST is absent. powerOff() is safer because
  // hibernation normally needs reset to wake the display controller again.
  display.powerOff();

  WiFi.disconnect(true, true);
  WiFi.mode(WIFI_OFF);

  // Unmount the card so nothing is left half-written, then hold both chip selects high
  // through deep sleep so neither device sees a floating select line.
  if (sdMounted) SD.end();
  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);
  digitalWrite(EPD_CS, HIGH);
  gpio_hold_en((gpio_num_t)SD_CS);
  gpio_hold_en((gpio_num_t)EPD_CS);
  gpio_deep_sleep_hold_en();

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
  timerArmDeepSleepWake();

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

// Writes through a temporary file so a power cut mid-write never leaves a half file.
bool writeTextFile(const String& path, const String& contents) {
  String tmp = path + ".tmp";
  File f = storageFS->open(tmp, FILE_WRITE);
  bool ok = f && f.print(contents) == contents.length();
  if (f) f.close();
  if (ok) {
    storageFS->remove(path);
    ok = storageFS->rename(tmp, path);
  } else {
    storageFS->remove(tmp);
  }
  storageFault = !ok;
  return ok;
}

// -----------------------------------------------------------------------------
// STORAGE: MICROSD FIRST, LITTLEFS FALLBACK, MIGRATION
// -----------------------------------------------------------------------------
bool sdProbe() {
  // A write and read-back proves the clock works on this bus, not just card detection.
  const char* path = INK_DIR "/.probe";
  uint8_t out[512], in[512];
  for (int i = 0; i < 512; i++) out[i] = (uint8_t)(i * 7 + 3);
  File f = SD.open(path, FILE_WRITE);
  if (!f) return false;
  bool ok = f.write(out, sizeof(out)) == sizeof(out);
  f.close();
  f = SD.open(path, FILE_READ);
  ok = ok && f && f.read(in, sizeof(in)) == sizeof(in) && memcmp(in, out, sizeof(in)) == 0;
  if (f) f.close();
  SD.remove(path);
  return ok;
}

bool mountSD() {
  // 20 MHz is used when the card passes the read-back probe with the display's lines on the
  // same bus; slower clocks are tried if it does not.
  static const uint32_t clocks[] = {20000000UL, 10000000UL, 4000000UL};
  for (uint32_t hz : clocks) {
    digitalWrite(EPD_CS, HIGH);
    digitalWrite(SD_CS, HIGH);
    if (SD.begin(SD_CS, SPI, hz, "/sd", 5, false) && SD.cardType() != CARD_NONE) {
      SD.mkdir(INK_DIR);
      if (sdProbe()) {
        sdClockHz = hz;
        return true;
      }
    }
    SD.end();
  }
  sdClockHz = 0;
  return false;
}

void makeInkDirs(fs::FS& fs) {
  const char* dirs[] = {INK_DIR, DIR_BOOKS, DIR_BOOKMARKS, DIR_PHOTOS, DIR_THUMBS, DIR_WORKOUT, DIR_SCANS};
  for (const char* d : dirs) fs.mkdir(d);
}

void makeParentDirs(fs::FS& fs, const String& path) {
  for (int slash = path.indexOf('/', 1); slash > 0; slash = path.indexOf('/', slash + 1)) {
    fs.mkdir(path.substring(0, slash));
  }
}

bool copyFile(fs::FS& src, const String& from, fs::FS& dst, const String& to) {
  File in = src.open(from, FILE_READ);
  if (!in) return false;
  File out = dst.open(to, FILE_WRITE);
  if (!out) {
    in.close();
    return false;
  }
  uint8_t buf[1024];
  bool ok = true;
  while (ok && in.available()) {
    size_t n = in.read(buf, sizeof(buf));
    ok = n > 0 && out.write(buf, n) == n;
  }
  in.close();
  out.close();
  if (!ok) dst.remove(to);
  return ok;
}

// Moves a file or folder tree. A file that already exists at the destination is kept, and
// the incoming copy goes under /ink/old/ instead, so nothing is overwritten or lost.
void moveTree(fs::FS& src, fs::FS& dst, const String& from, const String& to) {
  File f = src.open(from, FILE_READ);
  if (!f) return;
  bool sameFs = &src == &dst;
  if (f.isDirectory()) {
    std::vector<String> names;
    for (File c = f.openNextFile(); c; c = f.openNextFile()) {
      String name = c.name();
      int slash = name.lastIndexOf('/');
      names.push_back(slash >= 0 ? name.substring(slash + 1) : name);
      c.close();
    }
    f.close();
    if (sameFs && !dst.exists(to)) {
      makeParentDirs(dst, to);
      if (dst.rename(from, to)) {
        migratedFileCount += names.size();
        return;
      }
    }
    dst.mkdir(to);
    for (const String& name : names) moveTree(src, dst, from + "/" + name, to + "/" + name);
    src.rmdir(from);
    return;
  }
  f.close();
  String target = to;
  if (dst.exists(target)) {
    String rel = to.startsWith(INK_DIR "/") ? to.substring(strlen(INK_DIR)) : to;
    target = String(DIR_CONFLICTS) + rel;
    for (int n = 2; dst.exists(target); n++) target = String(DIR_CONFLICTS) + rel + "." + String(n);
  }
  makeParentDirs(dst, target);
  bool moved = sameFs ? dst.rename(from, target) : (copyFile(src, from, dst, target) && src.remove(from));
  if (moved) migratedFileCount++;
}

// v0.6 kept every file at the filesystem root, on the card or in LittleFS.
struct LegacyPath {
  const char* from;
  const char* to;
};
const LegacyPath LEGACY_PATHS[] = {
  {"/goals.txt", PATH_TODAY},
  {"/notifications.txt", PATH_NOTIFICATIONS},
  {"/workout_state.csv", PATH_WORKOUT_STATE},
  {"/workout_history.csv", PATH_WORKOUT_HISTORY},
  {"/timezone.txt", INK_DIR "/timezone.txt"},  // folded into settings.json by loadSettings()
  {"/screensaver.txt", INK_DIR "/screensaver.txt"},
  {"/books", DIR_BOOKS},
  {"/bookmarks", DIR_BOOKMARKS},
  {"/photos", DIR_PHOTOS},
  {"/thumbs", DIR_THUMBS},
};

void migrateLegacyLayout(fs::FS& src, fs::FS& dst) {
  // The removed Server dashboard kept a home Wi-Fi password and token here.
  src.remove("/server.txt");
  for (const LegacyPath& p : LEGACY_PATHS) {
    if (src.exists(p.from)) moveTree(src, dst, p.from, p.to);
  }
}

void selectStorage() {
  migratedFileCount = 0;
  sdMounted = mountSD();
  storageFS = sdMounted ? (fs::FS*)&SD : (fs::FS*)&LittleFS;
  if (sdMounted) {
    migrateLegacyLayout(SD, SD);
    migrateLegacyLayout(LittleFS, SD);
    // Data written to the LittleFS fallback while no card was present moves to the card.
    if (LittleFS.exists(INK_DIR)) moveTree(LittleFS, SD, INK_DIR, INK_DIR);
  } else {
    migrateLegacyLayout(LittleFS, LittleFS);
  }
  makeInkDirs(*storageFS);
  storageFault = false;
  Serial.printf("Storage: %s", sdMounted ? "microSD" : "LittleFS (no SD card)");
  if (sdMounted) Serial.printf(" at %lu MHz", (unsigned long)(sdClockHz / 1000000UL));
  Serial.printf(", %d files migrated\n", migratedFileCount);
}

uint64_t storageTotalBytes() { return sdMounted ? SD.totalBytes() : (uint64_t)LittleFS.totalBytes(); }
uint64_t storageUsedBytes() { return sdMounted ? SD.usedBytes() : (uint64_t)LittleFS.usedBytes(); }
uint64_t storageFreeBytes() {
  uint64_t total = storageTotalBytes(), used = storageUsedBytes();
  return total > used ? total - used : 0;
}

String formatBytes(uint64_t bytes) {
  char buf[16];
  if (bytes >= 1000000000ULL) snprintf(buf, sizeof(buf), "%.1f GB", bytes / 1e9);
  else if (bytes >= 1000000ULL) snprintf(buf, sizeof(buf), "%.1f MB", bytes / 1e6);
  else snprintf(buf, sizeof(buf), "%lu KB", (unsigned long)(bytes / 1000ULL));
  return String(buf);
}

// "microSD: 27.1 GB free of 29.7 GB" or "No SD card: 1.2 MB free in flash".
String storageSummary() {
  if (sdMounted) return "microSD: " + formatBytes(storageFreeBytes()) + " free of " + formatBytes(storageTotalBytes());
  return "No SD card: " + formatBytes(storageFreeBytes()) + " free in flash";
}

// Remount (for example after a card is inserted), then reload everything kept on storage.
void reloadStorage() {
  if (sdMounted) SD.end();
  selectStorage();
  loadSettings();
  loadGoals();
  loadNotifications();
  loadWorkoutData();
  loadWorkoutHistory();
  scanBooks();
  scanPhotos();
}

// settings.json holds the device settings:
// {"timezoneOffsetMinutes":300,"screensaver":"IMG_00003.jpg","remoteHost":"Ian's MacBook"}
String jsonStringField(const String& json, const char* key) {
  String needle = String("\"") + key + "\":\"";
  int i = json.indexOf(needle);
  if (i < 0) return "";
  String out;
  for (i += needle.length(); i < (int)json.length() && json[i] != '"'; i++) {
    if (json[i] == '\\' && i + 1 < (int)json.length()) i++;
    out += json[i];
  }
  return out;
}

bool jsonIntField(const String& json, const char* key, int& value) {
  String needle = String("\"") + key + "\":";
  int i = json.indexOf(needle);
  if (i < 0) return false;
  value = json.substring(i + needle.length()).toInt();
  return true;
}

void saveSettings() {
  writeTextFile(PATH_SETTINGS, "{\"timezoneOffsetMinutes\":" + String(timezoneOffsetMinutes) +
                ",\"screensaver\":\"" + jsonEscape(screensaverPhoto) + "\",\"remoteHost\":\"" + jsonEscape(remoteLastHost) + "\"}\n");
}

void loadSettings() {
  String json = readTextFile(PATH_SETTINGS, 1024);
  if (json.length()) {
    jsonIntField(json, "timezoneOffsetMinutes", timezoneOffsetMinutes);
    screensaverPhoto = jsonStringField(json, "screensaver");
    remoteLastHost = jsonStringField(json, "remoteHost");
    return;
  }
  // First boot after v0.6: fold the old one-value files into settings.json.
  String tz = readTextFile(INK_DIR "/timezone.txt", 32);
  if (tz.length()) timezoneOffsetMinutes = tz.toInt();
  screensaverPhoto = readTextFile(INK_DIR "/screensaver.txt", 128);
  screensaverPhoto.trim();
  saveSettings();
  storageFS->remove(INK_DIR "/timezone.txt");
  storageFS->remove(INK_DIR "/screensaver.txt");
}

void loadGoals() {
  goalCount = 0;
  String raw = readTextFile(PATH_TODAY, 6000);
  if (!raw.length()) {
    raw = "[ ] Review today's priorities\n[ ] Read for 20 minutes\n[ ] Workout";
    writeTextFile(PATH_TODAY, raw);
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
  writeTextFile(PATH_TODAY, raw);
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
  String raw = readTextFile(PATH_NOTIFICATIONS, 4000);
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
  writeTextFile(PATH_NOTIFICATIONS, raw);
  loadNotifications();
}

void clearNotifications() {
  writeTextFile(PATH_NOTIFICATIONS, "");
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
  writeTextFile(PATH_WORKOUT_STATE, raw);
}

void loadWorkoutData() {
  String raw = readTextFile(PATH_WORKOUT_STATE, 14000);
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
  writeTextFile(PATH_WORKOUT_HISTORY, raw);
}

void loadWorkoutHistory() {
  workoutHistoryCount = 0;
  String raw = readTextFile(PATH_WORKOUT_HISTORY, 8000);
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
  File dir = storageFS->open(DIR_BOOKS);
  if (!dir || !dir.isDirectory()) {
    storageFS->mkdir(DIR_BOOKS);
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
  if (currentBook < 0 || currentBook >= bookCount) return DIR_BOOKMARKS "/unknown.txt";
  uint32_t h = 2166136261UL;
  String name = bookNames[currentBook];
  for (size_t i = 0; i < name.length(); i++) {
    h ^= (uint8_t)name[i];
    h *= 16777619UL;
  }
  char buf[40];
  snprintf(buf, sizeof(buf), DIR_BOOKMARKS "/%08lX.txt", (unsigned long)h);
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
  String sample = readTextFile(DIR_BOOKS "/" + bookNames[currentBook], 16000);
  sample.toLowerCase();
  return sample.indexOf("genesis 1:1") >= 0 || sample.indexOf("matthew 1:1") >= 0 || sample.indexOf("john 1:1") >= 0;
}

bool jumpToBibleVerse() {
  if (currentBook < 0 || currentBook >= bookCount) return false;
  String path = DIR_BOOKS "/" + bookNames[currentBook];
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
  String path = DIR_BOOKS "/" + bookNames[currentBook];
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
  currentBookIsBible = isCurrentBookBible();
  loadReaderBookmarks();
  uint32_t startOffset = readerBookmarkCount ? readerBookmarks[readerBookmarkCount - 1] : 0;
  loadReaderPage(startOffset, false);
  currentScreen = SCREEN_READER_PAGE;
}

void loadReaderPage(uint32_t offset, bool recordPrevious) {
  if (currentBook < 0 || currentBook >= bookCount) return;
  readerMessage = "";
  String path = DIR_BOOKS "/" + bookNames[currentBook];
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
  readerBookSize = f.size();
  readerHasNextPage = f.available();
  f.close();

  readerPageText.trim();
}

// -----------------------------------------------------------------------------
// CAMERA / PHOTO GALLERY
// -----------------------------------------------------------------------------
void scanPhotos() {
  photoCount = 0;
  File dir = storageFS->open(DIR_PHOTOS);
  if (!dir || !dir.isDirectory()) {
    storageFS->mkdir(DIR_PHOTOS);
    storageFS->mkdir(DIR_THUMBS);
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

// Photos use SVGA (800 x 600); the scanner uses UXGA (1600 x 1200). Switching size
// restarts the camera so the frame buffer fits.
framesize_t cameraFrameSize = FRAMESIZE_SVGA;
bool initCamera(framesize_t size) {
  if (cameraInitialized && cameraFrameSize == size) return true;
  if (cameraInitialized) stopCamera();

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
  config.frame_size = psramFound() ? size : FRAMESIZE_VGA;
  config.jpeg_quality = size == FRAMESIZE_UXGA ? 10 : 12;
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
  cameraFrameSize = size;
  // The camera is mounted rotated 180 degrees in the enclosure, so the sensor mirrors and
  // flips its output: frames arrive upright, and the preview, saved photos and scanner all
  // use them as they come.
  sensor_t* sensor = esp_camera_sensor_get();
  if (sensor) {
    sensor->set_hmirror(sensor, 1);
    sensor->set_vflip(sensor, 1);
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

// Converts an RGB888 (channels 3) or grey (channels 1) image into a 1-bit e-paper image (bit set = black) of outW x outH,
// cropped to fill. Camera JPEGs come out flat and grey on e-paper, so the image is
// 1) area-averaged down to luminance, 2) auto-levelled (darkest and brightest 0.5% clipped),
// 3) given a gentle S-curve, 4) sharpened with an unsharp mask, and
// 5) Atkinson dithered, which keeps highlights and shadows clean (it drops a quarter of
// the error) and reads punchier on e-paper than Floyd-Steinberg or ordered dithering.
bool imageToEpaperBits(const uint8_t* px, int channels, int w, int h, uint8_t* out, int outW, int outH) {
  if (!px || w <= 0 || h <= 0) return false;
  const int n = outW * outH;
  int16_t* lum = (int16_t*)ps_malloc(n * sizeof(int16_t));
  int16_t* blur = (int16_t*)ps_malloc(n * sizeof(int16_t));
  if (!lum || !blur) {
    free(lum);
    free(blur);
    return false;
  }

  // 1) Crop to the output aspect ratio round the centre, then average each output pixel's
  // source box. One scale factor (sx == sy) for both directions, so nothing is squashed;
  // callers that want the whole image pass an output of the image's own aspect ratio.
  float cropW = w, cropH = h;
  if ((float)w / h > (float)outW / outH) cropW = h * (float)outW / outH;
  else cropH = w * (float)outH / outW;
  float x0 = (w - cropW) / 2, y0 = (h - cropH) / 2;
  float sx = cropW / outW, sy = cropH / outH;
  uint32_t hist[256] = {0};
  for (int y = 0; y < outH; y++) {
    int ya = (int)(y0 + y * sy), yb = max(ya + 1, (int)(y0 + (y + 1) * sy));
    for (int x = 0; x < outW; x++) {
      int xa = (int)(x0 + x * sx), xb = max(xa + 1, (int)(x0 + (x + 1) * sx));
      uint32_t sum = 0, count = 0;
      for (int yy = ya; yy < yb && yy < h; yy++) {
        const uint8_t* p = px + ((size_t)yy * w + xa) * channels;
        for (int xx = xa; xx < xb && xx < w; xx++, p += channels) {
          sum += channels == 1 ? 256 * p[0] : 77 * p[0] + 150 * p[1] + 29 * p[2];  // Rec.601 luma, x256
          count++;
        }
      }
      int v = count ? (int)(sum / (count * 256)) : 0;
      lum[y * outW + x] = v;
      hist[v]++;
    }
  }

  // 2) Auto levels from the histogram; the gain is capped so a nearly flat scene
  // (a blank wall) does not turn into amplified noise.
  int lo = 0, hi = 255;
  for (uint32_t acc = 0; lo < 255 && (acc += hist[lo]) < (uint32_t)n / 200; lo++) {}
  for (uint32_t acc = 0; hi > 0 && (acc += hist[hi]) < (uint32_t)n / 200; hi--) {}
  if (hi - lo < 64) {
    int mid = (hi + lo) / 2;
    lo = max(0, mid - 32);
    hi = min(255, mid + 32);
  }

  // 3) Levels and S-curve through one lookup table. (A gamma lift was tried on sample
  // photos and washed out mid-tones such as petals and sky, so the curve stays linear.)
  uint8_t curve[256];
  for (int v = 0; v < 256; v++) {
    float t = constrain((v - lo) / (float)(hi - lo), 0.0f, 1.0f);
    t = t + 0.35f * t * (1 - t) * (2 * t - 1);  // gentle S-curve for contrast
    curve[v] = (uint8_t)constrain((int)lroundf(t * 255), 0, 255);
  }
  for (int i = 0; i < n; i++) lum[i] = curve[lum[i]];

  // 4) Unsharp mask: v + 0.8 * (v - 3x3 box blur).
  for (int y = 0; y < outH; y++) {
    for (int x = 0; x < outW; x++) {
      int sum = 0, count = 0;
      for (int dy = -1; dy <= 1; dy++) {
        int yy = y + dy;
        if (yy < 0 || yy >= outH) continue;
        for (int dx = -1; dx <= 1; dx++) {
          int xx = x + dx;
          if (xx < 0 || xx >= outW) continue;
          sum += lum[yy * outW + xx];
          count++;
        }
      }
      blur[y * outW + x] = sum / count;
    }
  }
  for (int i = 0; i < n; i++) lum[i] = constrain(lum[i] + (lum[i] - blur[i]) * 4 / 5, 0, 255);

  // 5) Atkinson dither: 1/8 of the error to each of six neighbours. Output rows start on
  // a byte, (outW + 7) / 8 bytes each, as drawBitmap expects.
  const int rowBytes = (outW + 7) / 8;
  memset(out, 0, (size_t)rowBytes * outH);
  for (int y = 0; y < outH; y++) {
    for (int x = 0; x < outW; x++) {
      int i = y * outW + x;
      int v = lum[i];
      int q = v < 128 ? 0 : 255;
      if (!q) out[y * rowBytes + (x >> 3)] |= 0x80 >> (x & 7);
      int e = (v - q) / 8;
      if (!e) continue;
      if (x + 1 < outW) lum[i + 1] += e;
      if (x + 2 < outW) lum[i + 2] += e;
      if (y + 1 < outH) {
        if (x > 0) lum[i + outW - 1] += e;
        lum[i + outW] += e;
        if (x + 1 < outW) lum[i + outW + 1] += e;
      }
      if (y + 2 < outH) lum[i + 2 * outW] += e;
    }
  }
  free(lum);
  free(blur);
  return true;
}

// -----------------------------------------------------------------------------
// PHOTO SIZES: ONE SCALE FACTOR FOR X AND Y, ALWAYS
// -----------------------------------------------------------------------------
// Every image is scaled by a single factor in both directions, then either cropped round
// its centre to fill a box (cover) or shown whole inside it with white bars (contain).
//   fill  416 x 240 cover   lock screen, viewer in fill mode
//   fit   up to 416 x 240   viewer (whole photo, letterboxed), camera preview
//   thumb 88 x 66 cover     gallery grid
// Each is stored on the card as /ink/thumbs/<photo>.<kind>.bin: "INK3", width and height
// (16-bit little-endian), then the 1-bit rows, (width + 7) / 8 bytes each, 1 = black.

// Largest w x h with the image's aspect ratio that fits in boxW x boxH.
void containSize(int w, int h, int boxW, int boxH, int& outW, int& outH) {
  if ((int64_t)w * boxH >= (int64_t)h * boxW) {  // wider than the box: full width
    outW = boxW;
    outH = max(1, (int)lroundf((float)h * boxW / w));
  } else {
    outH = boxH;
    outW = max(1, (int)lroundf((float)w * boxH / h));
  }
}

// Width and height of a JPEG at full scale, from the decoder.
bool jpegSize(const uint8_t* jpg, size_t len, int& w, int& h) {
  esp_jpeg_image_cfg_t cfg = {};
  cfg.indata = (uint8_t*)jpg;
  cfg.indata_size = len;
  cfg.out_format = JPEG_IMAGE_FORMAT_RGB565;
  cfg.out_scale = JPEG_IMAGE_SCALE_0;
  esp_jpeg_image_output_t info = {};
  if (esp_jpeg_get_image_info(&cfg, &info) != ESP_OK || !info.width || !info.height) return false;
  w = info.width;
  h = info.height;
  return true;
}

// EXIF orientation (1-8) from a JPEG's APP1 segment; 1 when there is none.
int jpegExifOrientation(const uint8_t* jpg, size_t len) {
  size_t i = 2;
  while (i + 4 < len && jpg[i] == 0xFF) {
    uint8_t marker = jpg[i + 1];
    size_t segLen = (jpg[i + 2] << 8) | jpg[i + 3];
    if (marker == 0xDA) break;  // image data starts: no EXIF before it
    const uint8_t* p = jpg + i + 4;
    if (marker == 0xE1 && segLen > 16 && i + 2 + segLen <= len && !memcmp(p, "Exif\0\0", 6)) {
      const uint8_t* t = p + 6;
      size_t tlen = segLen - 8;
      bool le = t[0] == 'I';
      auto u16 = [&](size_t o) -> uint32_t { return o + 2 <= tlen ? (le ? t[o] | (t[o + 1] << 8) : (t[o] << 8) | t[o + 1]) : 0; };
      auto u32 = [&](size_t o) -> uint32_t { return o + 4 <= tlen ? (le ? u16(o) | (u16(o + 2) << 16) : (u16(o) << 16) | u16(o + 2)) : 0; };
      uint32_t ifd = u32(4);
      uint32_t entries = u16(ifd);
      for (uint32_t e = 0; e < entries && e < 64; e++) {
        size_t at = ifd + 2 + e * 12;
        if (u16(at) == 0x0112) {
          uint32_t v = u16(at + 8);
          return v >= 1 && v <= 8 ? (int)v : 1;
        }
      }
      return 1;
    }
    i += 2 + segLen;
  }
  return 1;
}

// Applies an EXIF orientation to a grey image, returning a new buffer (the old one is
// freed). Orientations 5-8 swap width and height.
uint8_t* orientGray(uint8_t* src, int& w, int& h, int orientation) {
  if (orientation <= 1 || orientation > 8) return src;
  bool swap = orientation >= 5;
  int W = w, H = h, ow = swap ? H : W, oh = swap ? W : H;
  uint8_t* out = (uint8_t*)ps_malloc((size_t)ow * oh);
  if (!out) return src;
  for (int y = 0; y < oh; y++) {
    for (int x = 0; x < ow; x++) {
      int sx, sy;
      switch (orientation) {
        case 2: sx = W - 1 - x; sy = y; break;
        case 3: sx = W - 1 - x; sy = H - 1 - y; break;
        case 4: sx = x; sy = H - 1 - y; break;
        case 5: sx = y; sy = x; break;
        case 6: sx = y; sy = H - 1 - x; break;
        case 7: sx = W - 1 - y; sy = H - 1 - x; break;
        default: sx = W - 1 - y; sy = x; break;  // 8
      }
      out[(size_t)y * ow + x] = src[(size_t)sy * W + sx];
    }
  }
  free(src);
  w = ow;
  h = oh;
  return out;
}

// Decodes any JPEG to grey, shrunk by the decoder (1/2, 1/4, 1/8) until its longer side is
// at most maxSide, and turned upright by its EXIF orientation.
uint8_t* decodePhotoGray(const uint8_t* jpg, size_t len, int maxSide, int& w, int& h) {
  int fw, fh;
  if (!jpegSize(jpg, len, fw, fh)) return nullptr;
  int s = 0;
  while (s < 3 && max(fw, fh) >> s > maxSide) s++;
  uint8_t* gray = decodeJpegGray(jpg, len, (esp_jpeg_image_scale_t)s, w, h);
  return gray ? orientGray(gray, w, h, jpegExifOrientation(jpg, len)) : nullptr;
}

enum PhotoKind { PHOTO_FILL, PHOTO_FIT, PHOTO_THUMB };
static const char* const PHOTO_KIND_EXT[3] = {".fill.bin", ".fit.bin", ".thumb.bin"};
static const int THUMB_W = 88, THUMB_H = 66;

String photoStem(const String& name) {
  int dot = name.lastIndexOf('.');
  return dot >= 0 ? name.substring(0, dot) : name;
}

String photoKindPath(const String& name, PhotoKind kind) {
  return String(DIR_THUMBS "/") + photoStem(name) + PHOTO_KIND_EXT[kind];
}

// Converts a grey image into one kind, into out (PHOTO_BW_BYTES), and reports its size.
bool grayToKind(const uint8_t* gray, int w, int h, PhotoKind kind, uint8_t* out, int& ow, int& oh) {
  if (kind == PHOTO_FILL) { ow = PHOTO_W; oh = PHOTO_H; }
  else if (kind == PHOTO_THUMB) { ow = THUMB_W; oh = THUMB_H; }
  else containSize(w, h, PHOTO_W, PHOTO_H, ow, oh);
  return imageToEpaperBits(gray, 1, w, h, out, ow, oh);
}

bool savePhotoKind(const String& name, PhotoKind kind, const uint8_t* bits, int w, int h) {
  File f = storageFS->open(photoKindPath(name, kind), FILE_WRITE);
  if (!f) return false;
  uint8_t hdr[8] = {'I', 'N', 'K', '3', (uint8_t)w, (uint8_t)(w >> 8), (uint8_t)h, (uint8_t)(h >> 8)};
  size_t bytes = (size_t)(w + 7) / 8 * h;
  bool ok = f.write(hdr, 8) == 8 && f.write(bits, bytes) == bytes;
  f.close();
  return ok;
}

bool loadPhotoKind(const String& name, PhotoKind kind, uint8_t* bits, size_t cap, int& w, int& h) {
  File f = storageFS->open(photoKindPath(name, kind), FILE_READ);
  if (!f) return false;
  uint8_t hdr[8];
  bool ok = f.read(hdr, 8) == 8 && !memcmp(hdr, "INK3", 4);
  if (ok) {
    w = hdr[4] | (hdr[5] << 8);
    h = hdr[6] | (hdr[7] << 8);
    size_t bytes = (size_t)(w + 7) / 8 * h;
    ok = w > 0 && h > 0 && bytes <= cap && f.size() == 8 + bytes && f.read(bits, bytes) == bytes;
  }
  f.close();
  return ok;
}

// Builds and saves all three kinds of a photo from its grey image.
bool savePhotoKinds(const String& name, const uint8_t* gray, int w, int h) {
  uint8_t* bits = (uint8_t*)ps_malloc(PHOTO_BW_BYTES);
  if (!bits) return false;
  bool ok = true;
  for (int k = PHOTO_FILL; k <= PHOTO_THUMB; k++) {
    int ow, oh;
    ok = ok && grayToKind(gray, w, h, (PhotoKind)k, bits, ow, oh) && savePhotoKind(name, (PhotoKind)k, bits, ow, oh);
  }
  free(bits);
  // v0.6/v0.7-beta single-size files are replaced by the three kinds.
  storageFS->remove(String(DIR_THUMBS "/") + photoStem(name) + ".bin");
  return ok;
}

// Rebuilds a photo's three kinds from its JPEG (any size or orientation).
bool rebuildPhotoKinds(const String& name) {
  File f = storageFS->open(String(DIR_PHOTOS "/") + name, FILE_READ);
  if (!f) return false;
  size_t len = f.size();
  uint8_t* jpg = (uint8_t*)ps_malloc(len);
  bool ok = jpg && f.read(jpg, len) == len;
  f.close();
  int w = 0, h = 0;
  uint8_t* gray = ok ? decodePhotoGray(jpg, len, 1600, w, h) : nullptr;
  free(jpg);
  ok = gray && savePhotoKinds(name, gray, w, h);
  free(gray);
  return ok;
}

// Loads one kind into dst, rebuilding the photo's files from the JPEG when needed.
bool loadPhotoImage(const String& name, PhotoKind kind, uint8_t* dst, size_t cap, int& w, int& h) {
  if (loadPhotoKind(name, kind, dst, cap, w, h)) return true;
  return rebuildPhotoKinds(name) && loadPhotoKind(name, kind, dst, cap, w, h);
}

// The viewer's current photo: whole (fit) or filling the screen (fill).
bool loadPhotoView(int index) {
  if (index < 0 || index >= photoCount) return false;
  photoBWValid = loadPhotoImage(photoNames[index], photoViewFill ? PHOTO_FILL : PHOTO_FIT, photoBW, sizeof(photoBW), photoBWW, photoBWH);
  return photoBWValid;
}

// Camera frame -> grey (full frame, no crop) for the preview and for saving.
uint8_t* frameToGray(camera_fb_t* fb, int& w, int& h) {
  if (!fb || !fb->buf || !fb->len) return nullptr;
  return decodeJpegGray(fb->buf, fb->len, JPEG_IMAGE_SCALE_0, w, h);
}

// Live preview: the whole sensor frame, letterboxed exactly as the saved photo's fit view.
bool capturePreviewFrame() {
  if (!initCamera()) return false;
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) return false;
  int w, h;
  uint8_t* gray = frameToGray(fb, w, h);
  esp_camera_fb_return(fb);
  bool ok = gray && grayToKind(gray, w, h, PHOTO_FIT, photoBW, photoBWW, photoBWH);
  free(gray);
  photoBWValid = ok;
  return ok;
}

// A black label box with white text, laid over a photo.
void drawPhotoTag(int x, int y, const String& text) {
  int w = text.length() * 6 + 12;
  ui.fillRoundRect(x, y, w, 17, 4, GxEPD_BLACK);
  ui.setTextColor(GxEPD_WHITE);
  ui.setTextSize(1);
  ui.setCursor(x + 6, y + 5);
  ui.print(text);
  ui.setTextColor(GxEPD_BLACK);
}

// photoBW centred on a white screen (bars show wherever the photo is narrower or shorter).
void drawPhotoCentered() {
  ui.drawBitmap((UI_W - photoBWW) / 2, (UI_H - photoBWH) / 2, photoBW, photoBWW, photoBWH, GxEPD_BLACK);
}

// Camera preview and viewer: the photo, with its name, position and controls in tags.
void drawPhotoScreen() {
  bool camera = currentScreen == SCREEN_CAMERA;
  if (photoBWValid) drawPhotoCentered();
  else drawEmptyState("No image available", camera ? "The camera did not return a frame." : "This photo could not be read.");
  if (camera) {
    drawPhotoTag(4, 4, photoMessage.length() ? "CAMERA  " + photoMessage : String("CAMERA"));
    drawPhotoTag(4, UI_H - 21, "Press: photo   Down: gallery   Left: back");
  } else {
    bool isLock = photoCount && photoIndex < photoCount && screensaverPhoto == photoNames[photoIndex];
    String name = photoCount && photoIndex < photoCount ? photoNames[photoIndex] : String("PHOTO");
    drawPhotoTag(4, 4, name + "  " + String(photoIndex + 1) + "/" + String(photoCount) + (photoViewFill ? "  FILL" : "  WHOLE") +
                           (isLock ? "  LOCK SCREEN" : ""));
    drawPhotoTag(4, UI_H - 21, String("Press: ") + (photoViewFill ? "whole" : "fill") + "  Up/down: photo  Right: " +
                                   (isLock ? "unset" : "set") + " lock screen  Left: back");
  }
}

// The live preview is slow on purpose: about one e-paper frame per second, partial
// refresh, with a full refresh every CAMERA_FULL_REFRESH_EVERY frames.
void renderCameraPreview() {
  if (currentScreen != SCREEN_CAMERA) return;
  if (!capturePreviewFrame()) photoBWValid = false;
  lastCameraPreviewAt = millis();
  render(false);
}

bool capturePhoto() {
  photoMessage = "Not saved: camera error";
  if (!initCamera()) return false;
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
  String photoPath = String(DIR_PHOTOS "/") + filename;

  bool saved = false;
  // Keep a margin so a full fallback flash never blocks saving the Today list or settings.
  bool outOfSpace = storageFreeBytes() <= fb->len + 3 * PHOTO_BW_BYTES + 65536;
  if (!outOfSpace) {
    File out = storageFS->open(photoPath, FILE_WRITE);
    if (out) {
      saved = out.write(fb->buf, fb->len) == fb->len;
      out.close();
      if (!saved) storageFS->remove(photoPath);
    }
  }
  storageFault = !saved;
  photoMessage = saved ? "Saved " + String(filename) : (outOfSpace ? "Not saved: storage full" : "Not saved: write failed");

  int w, h;
  uint8_t* gray = frameToGray(fb, w, h);
  esp_camera_fb_return(fb);
  if (gray && saved) savePhotoKinds(filename, gray, w, h);
  if (gray) grayToKind(gray, w, h, PHOTO_FIT, photoBW, photoBWW, photoBWH);  // preview shows what was saved
  free(gray);

  if (saved) {
    scanPhotos();
    for (int i = 0; i < photoCount; i++) if (photoNames[i] == filename) { photoIndex = i; break; }
    Serial.print("Saved color photo: ");
    Serial.println(photoPath);
  }
  return saved;
}

// Gallery grid: 4 x 2 thumbnails per page, cached in RAM for the page on screen.
static const int GALLERY_COLS = 4, GALLERY_ROWS = 2, GALLERY_PAGE = GALLERY_COLS * GALLERY_ROWS;
static const int THUMB_BYTES = (THUMB_W + 7) / 8 * THUMB_H;
uint8_t thumbCache[GALLERY_PAGE][THUMB_BYTES];
int thumbCacheFor[GALLERY_PAGE] = {-1, -1, -1, -1, -1, -1, -1, -1};
String thumbCacheName[GALLERY_PAGE];
bool thumbCacheOk[GALLERY_PAGE];

void drawGalleryGrid() {
  int page = photoIndex / GALLERY_PAGE;
  const int gapX = (ROW_W - GALLERY_COLS * THUMB_W) / (GALLERY_COLS - 1);
  for (int slot = 0; slot < GALLERY_PAGE; slot++) {
    int i = page * GALLERY_PAGE + slot;
    if (i >= photoCount) break;
    if (thumbCacheFor[slot] != i || thumbCacheName[slot] != photoNames[i]) {
      int w, h;
      thumbCacheOk[slot] = loadPhotoImage(photoNames[i], PHOTO_THUMB, thumbCache[slot], THUMB_BYTES, w, h) && w == THUMB_W && h == THUMB_H;
      thumbCacheFor[slot] = i;
      thumbCacheName[slot] = photoNames[i];
    }
    int x = ROW_X + (slot % GALLERY_COLS) * (THUMB_W + gapX);
    int y = CONTENT_TOP + 4 + (slot / GALLERY_COLS) * (THUMB_H + 16);
    if (thumbCacheOk[slot]) ui.drawBitmap(x, y, thumbCache[slot], THUMB_W, THUMB_H, GxEPD_BLACK);
    else {
      ui.drawRect(x, y, THUMB_W, THUMB_H, GxEPD_BLACK);
      ui.setCursor(x + 26, y + 29);
      ui.print("? ?");
    }
    bool sel = i == photoIndex;
    if (sel) for (int t = 1; t <= 3; t++) ui.drawRect(x - t, y - t, THUMB_W + 2 * t, THUMB_H + 2 * t, GxEPD_BLACK);
    String label = photoStem(photoNames[i]);
    if (screensaverPhoto == photoNames[i]) label = "LOCK " + label.substring(max(0, (int)label.length() - 5));
    label = fitText(label, THUMB_W / 6);
    if (sel) ui.fillRect(x - 3, y + THUMB_H + 3, THUMB_W + 6, 11, GxEPD_BLACK);
    ui.setTextColor(sel ? GxEPD_WHITE : GxEPD_BLACK);
    ui.setCursor(x + (THUMB_W - (int)label.length() * 6) / 2, y + THUMB_H + 5);
    ui.print(label);
    ui.setTextColor(GxEPD_BLACK);
  }
}

void toggleCurrentPhotoScreensaver() {
  if (photoIndex < 0 || photoIndex >= photoCount) return;
  if (screensaverPhoto == photoNames[photoIndex]) screensaverPhoto = "";
  else screensaverPhoto = photoNames[photoIndex];
  saveSettings();
}

// Lock screen: the chosen photo filling the screen (cover).
bool loadScreensaverThumbnail() {
  if (!screensaverPhoto.length()) return false;
  scanPhotos();
  for (int i = 0; i < photoCount; i++) {
    if (photoNames[i] == screensaverPhoto) {
      photoBWValid = loadPhotoImage(photoNames[i], PHOTO_FILL, photoBW, sizeof(photoBW), photoBWW, photoBWH);
      return photoBWValid;
    }
  }
  screensaverPhoto = "";
  saveSettings();
  return false;
}

// -----------------------------------------------------------------------------
// TIMER: COUNTDOWN, STOPWATCH, POMODORO
// -----------------------------------------------------------------------------
// Time comes from the RTC-backed system clock, which keeps running through deep sleep,
// and the timer state lives in RTC memory, so a timer survives sleep. A running countdown
// or Pomodoro phase sets a deep-sleep wake-up for its end.
int64_t clockUs() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  return (int64_t)tv.tv_sec * 1000000LL + tv.tv_usec;
}

int64_t timerElapsedUs() {
  return rtcTimer.accumulatedUs + (rtcTimer.running ? clockUs() - rtcTimer.anchorUs : 0);
}

bool timerActive() { return rtcTimer.magic == TIMER_MAGIC && rtcTimer.mode != TIMER_NONE; }
bool timerCounts() { return timerActive() && rtcTimer.mode != TIMER_STOPWATCH; }

int64_t timerRemainingUs() { return max((int64_t)0, rtcTimer.durationUs - timerElapsedUs()); }

void timerStart(TimerMode mode, int64_t durationUs) {
  rtcTimer.magic = TIMER_MAGIC;
  rtcTimer.mode = mode;
  rtcTimer.durationUs = durationUs;
  rtcTimer.accumulatedUs = 0;
  rtcTimer.anchorUs = clockUs();
  rtcTimer.running = true;
  rtcTimer.finished = false;
  if (mode == TIMER_POMODORO) {
    rtcTimer.pomodoroBreak = false;
    rtcTimer.pomodoroRound = 1;
  }
  lastTimerSecond = -1;
}

void timerPauseResume() {
  if (!timerActive() || rtcTimer.finished) return;
  if (rtcTimer.running) {
    rtcTimer.accumulatedUs += clockUs() - rtcTimer.anchorUs;
    rtcTimer.running = false;
  } else {
    rtcTimer.anchorUs = clockUs();
    rtcTimer.running = true;
  }
}

void timerRestart() {
  if (!timerActive()) return;
  rtcTimer.accumulatedUs = 0;
  rtcTimer.anchorUs = clockUs();
  rtcTimer.running = true;
  rtcTimer.finished = false;
}

void timerStop() {
  rtcTimer.mode = TIMER_NONE;
  rtcTimer.running = false;
  rtcTimer.finished = false;
}

// Setting the clock from the phone must not move a running timer.
void timerClockShifted(int64_t deltaUs) {
  if (timerActive() && rtcTimer.running) rtcTimer.anchorUs += deltaUs;
}

// "25:00", "1:05:00".
String timerClockText(int64_t us, bool roundUp) {
  int64_t s = roundUp ? (us + 999999) / 1000000 : us / 1000000;
  return durationText((uint32_t)s);
}

// The figure the timer screen shows: time left for a countdown, time so far for a stopwatch.
String timerDisplayText() {
  if (rtcTimer.mode == TIMER_STOPWATCH) return timerClockText(timerElapsedUs(), false);
  return timerClockText(timerRemainingUs(), true);
}

const char* timerModeName() {
  if (rtcTimer.mode == TIMER_STOPWATCH) return "STOPWATCH";
  if (rtcTimer.mode == TIMER_POMODORO) return rtcTimer.pomodoroBreak ? "BREAK" : "FOCUS";
  return "TIMER";
}

// Status bar text on other screens, in whole minutes so it changes at most once a minute.
String timerStatusText() {
  if (!timerActive()) return "";
  int64_t us = rtcTimer.mode == TIMER_STOPWATCH ? timerElapsedUs() : timerRemainingUs();
  String t = rtcTimer.finished ? String("DONE")
             : (rtcTimer.mode != TIMER_STOPWATCH && us < 60000000LL) ? String("<1m")
             : String((long)((us + (rtcTimer.mode == TIMER_STOPWATCH ? 0 : 59999999LL)) / 60000000LL)) + "m";
  return String(rtcTimer.mode == TIMER_STOPWATCH ? "SW" : (rtcTimer.mode == TIMER_POMODORO ? timerModeName() : "TIMER")) +
         " " + t + (rtcTimer.running || rtcTimer.finished ? "" : " ||");
}

// Flashes the whole panel black/white a few times, then shows the timer screen.
void timerAlert() {
  stopCamera();
  remoteStop();
  if (syncModeActive) stopSyncMode();
  currentScreen = SCREEN_TIMER_RUN;
  render(false);
  for (int i = 0; i < 6; i++) {
    invertFrame = !invertFrame;
    render(false);
  }
  invertFrame = false;
  render(false);
}

// Called from loop(): ends countdowns, moves Pomodoro between focus and break.
void updateTimer() {
  if (!timerCounts() || !rtcTimer.running || rtcTimer.finished) return;
  if (timerRemainingUs() > 0) return;
  if (rtcTimer.mode == TIMER_POMODORO) {
    // Next phase starts at the exact end of this one, so no time is lost.
    rtcTimer.anchorUs += rtcTimer.durationUs - rtcTimer.accumulatedUs;
    rtcTimer.accumulatedUs = 0;
    rtcTimer.pomodoroBreak = !rtcTimer.pomodoroBreak;
    if (!rtcTimer.pomodoroBreak) rtcTimer.pomodoroRound++;
    rtcTimer.durationUs = (rtcTimer.pomodoroBreak ? POMODORO_BREAK_MIN : POMODORO_FOCUS_MIN) * 60000000LL;
  } else {
    rtcTimer.accumulatedUs = rtcTimer.durationUs;
    rtcTimer.running = false;
    rtcTimer.finished = true;
  }
  timerAlert();
}

// Light sleep between the once-a-second timer updates when nobody is using the
// joystick. A press wakes it at once; a stick direction is read at the next wake.
void timerLightSleep() {
  if (currentScreen != SCREEN_TIMER_RUN || !timerActive() || !rtcTimer.running) return;
  if (syncModeActive || cameraInitialized || millis() - lastInputAt < 10000UL) return;
  if (digitalRead(JOY_SW) == LOW || buttonWasDown) return;
  int64_t us = rtcTimer.mode == TIMER_STOPWATCH ? 1000000 - timerElapsedUs() % 1000000 : timerRemainingUs() % 1000000;
  if (us < 20000) return;
  esp_sleep_enable_timer_wakeup((uint64_t)us);
  gpio_wakeup_enable((gpio_num_t)JOY_SW, GPIO_INTR_LOW_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  esp_light_sleep_start();
}

// Before deep sleep: wake at the end of a running countdown or Pomodoro phase.
void timerArmDeepSleepWake() {
  if (timerCounts() && rtcTimer.running && !rtcTimer.finished) {
    esp_sleep_enable_timer_wakeup((uint64_t)max((int64_t)1000000, timerRemainingUs()));
  }
}

// Countdown presets on the Timer screen, in seconds; 0 marks the special rows.
struct TimerPreset {
  const char* label;
  int seconds;
  TimerMode mode;
};
const TimerPreset TIMER_PRESETS[] = {
  {"Countdown 1 min", 60, TIMER_COUNTDOWN},
  {"Countdown 5 min", 300, TIMER_COUNTDOWN},
  {"Countdown 10 min", 600, TIMER_COUNTDOWN},
  {"Countdown 25 min", 1500, TIMER_COUNTDOWN},
  {"Countdown: set time", 0, TIMER_COUNTDOWN},
  {"Stopwatch", 0, TIMER_STOPWATCH},
  {"Pomodoro 25 / 5", POMODORO_FOCUS_MIN * 60, TIMER_POMODORO},
};
const int TIMER_PRESET_COUNT = sizeof(TIMER_PRESETS) / sizeof(TIMER_PRESETS[0]);

// The Timer list starts with "Running timer" while one is active.
int timerMenuCount() { return TIMER_PRESET_COUNT + (timerActive() ? 1 : 0); }

void timerMenuSelect(int index) {
  if (timerActive()) {
    if (index == 0) {
      currentScreen = SCREEN_TIMER_RUN;
      return;
    }
    index--;
  }
  const TimerPreset& p = TIMER_PRESETS[index];
  if (p.mode == TIMER_COUNTDOWN && p.seconds == 0) {
    timerSetField = 0;
    currentScreen = SCREEN_TIMER_SET;
    return;
  }
  timerStart(p.mode, (int64_t)p.seconds * 1000000LL);
  currentScreen = SCREEN_TIMER_RUN;
}

void drawTimerMenu() {
  drawHeader("TIMER");
  drawList(timerMenuCount(), selectedIndex, CONTENT_TOP, 26, 6, [](int i, int y, bool) {
    ui.setCursor(TEXT_MARGIN_X, y + 8);
    if (timerActive()) {
      if (i == 0) {
        ui.print("Running: ");
        ui.print(timerModeName());
        ui.print(" ");
        ui.print(rtcTimer.finished ? String("done") : timerDisplayText());
        return;
      }
      i--;
    }
    ui.print(TIMER_PRESETS[i].label);
  });
  drawFooter("Up/down: move   Press: start   Left: back");
}

void drawTimerSet() {
  drawHeader("SET COUNTDOWN");
  const char* labels[3] = {"MINUTES", "SECONDS", "START"};
  const int xs[3] = {40, 168, 296};
  for (int i = 0; i < 3; i++) {
    bool sel = i == timerSetField;
    if (sel) ui.fillRoundRect(xs[i], 72, 112, 84, 6, GxEPD_BLACK);
    else ui.drawRoundRect(xs[i], 72, 112, 84, 6, GxEPD_BLACK);
    ui.setTextColor(sel ? GxEPD_WHITE : GxEPD_BLACK);
    ui.setTextSize(1);
    ui.setCursor(xs[i] + 10, 82);
    ui.print(labels[i]);
    char buf[8];
    if (i == 0) snprintf(buf, sizeof(buf), "%d", timerSetMinutes);
    else if (i == 1) snprintf(buf, sizeof(buf), "%02d", timerSetSeconds);
    else snprintf(buf, sizeof(buf), "GO");
    ui.setTextSize(4);
    ui.setCursor(xs[i] + (112 - (int)strlen(buf) * 24) / 2, 104);
    ui.print(buf);
  }
  ui.setTextColor(GxEPD_BLACK);
  ui.setTextSize(1);
  ui.setCursor(TEXT_MARGIN_X, 176);
  ui.print("Hold up/down to change faster.");
  drawFooter("Left/right: field   Up/down: change   Press: next/start");
}

void drawTimerRun() {
  drawHeader(timerModeName());
  if (!timerActive()) {
    drawEmptyState("No timer running.", "Pick a countdown, the stopwatch or Pomodoro.");
    drawFooter("Left: back");
    return;
  }
  // Line above the digits: what is running.
  String what;
  if (rtcTimer.mode == TIMER_POMODORO) what = String(rtcTimer.pomodoroBreak ? "Break after round " : "Focus round ") + rtcTimer.pomodoroRound;
  else if (rtcTimer.mode == TIMER_COUNTDOWN) what = "Countdown " + timerClockText(rtcTimer.durationUs, true);
  else what = "Stopwatch";
  ui.setCursor((UI_W - (int)what.length() * 6) / 2, 56);
  ui.print(what);

  // Big digits, size 8 (48 x 64 px per character).
  String t = timerDisplayText();
  int size = t.length() > 6 ? 6 : 8;
  ui.setTextSize(size);
  ui.setCursor((UI_W - (int)t.length() * 6 * size) / 2, 74);
  ui.print(t);
  ui.setTextSize(1);

  // Progress bar for countdowns and Pomodoro phases.
  if (timerCounts() && rtcTimer.durationUs > 0) {
    int w = ROW_W - 20;
    int filled = (int)(w * min((int64_t)rtcTimer.durationUs, timerElapsedUs()) / rtcTimer.durationUs);
    ui.drawRect(ROW_X + 10, 150, w, 10, GxEPD_BLACK);
    ui.fillRect(ROW_X + 10, 150, filled, 10, GxEPD_BLACK);
  }

  if (rtcTimer.finished) {
    ui.fillRoundRect(118, 170, 180, 28, 6, GxEPD_BLACK);
    ui.setTextColor(GxEPD_WHITE);
    ui.setTextSize(2);
    ui.setCursor(118 + (180 - 9 * 12) / 2, 177);
    ui.print("TIME'S UP");
    ui.setTextColor(GxEPD_BLACK);
    ui.setTextSize(1);
    drawFooter("Press: dismiss   Right: again   Left: back");
  } else {
    const char* state = rtcTimer.running ? "" : "PAUSED";
    ui.setCursor((UI_W - (int)strlen(state) * 6) / 2, 176);
    ui.print(state);
    drawFooter(rtcTimer.mode == TIMER_COUNTDOWN ? "Press: pause  Right: restart  Up: +1 min  Down: stop  Left: back"
                                                : "Press: pause   Right: restart   Down: stop   Left: back");
  }
}

void handleTimerInput(InputEvent ev) {
  if (currentScreen == SCREEN_TIMER) {
    int count = timerMenuCount();
    if (ev == INPUT_LEFT) goTools(TOOL_TIMER);
    else if (ev == INPUT_UP) selectedIndex = (selectedIndex - 1 + count) % count;
    else if (ev == INPUT_DOWN) selectedIndex = (selectedIndex + 1) % count;
    else if (ev == INPUT_SELECT) timerMenuSelect(selectedIndex);
  } else if (currentScreen == SCREEN_TIMER_SET) {
    bool fast = millis() - directionStartedAt > 1500;  // held: bigger steps
    if (ev == INPUT_LEFT) {
      if (timerSetField > 0) timerSetField--;
      else currentScreen = SCREEN_TIMER;
    } else if (ev == INPUT_RIGHT) {
      timerSetField = min(2, timerSetField + 1);
    } else if (ev == INPUT_UP || ev == INPUT_DOWN) {
      int step = ev == INPUT_UP ? 1 : -1;
      if (timerSetField == 0) timerSetMinutes = constrain(timerSetMinutes + step * (fast ? 5 : 1), 0, 180);
      else if (timerSetField == 1) timerSetSeconds = (timerSetSeconds + step * (fast ? 10 : 1) + 60) % 60;
    } else if (ev == INPUT_SELECT) {
      if (timerSetField < 2) timerSetField++;
      else if (timerSetMinutes * 60 + timerSetSeconds > 0) {
        timerStart(TIMER_COUNTDOWN, (int64_t)(timerSetMinutes * 60 + timerSetSeconds) * 1000000LL);
        currentScreen = SCREEN_TIMER_RUN;
      }
    }
  } else if (currentScreen == SCREEN_TIMER_RUN) {
    if (ev == INPUT_LEFT) {
      currentScreen = SCREEN_TIMER;  // the timer keeps running; the status bar shows it
      selectedIndex = 0;
    } else if (!timerActive()) {
      return;
    } else if (rtcTimer.finished) {
      if (ev == INPUT_SELECT) { timerStop(); currentScreen = SCREEN_TIMER; selectedIndex = 0; }
      else if (ev == INPUT_RIGHT) timerRestart();
    } else if (ev == INPUT_SELECT) {
      timerPauseResume();
    } else if (ev == INPUT_RIGHT) {
      if (rtcTimer.mode == TIMER_POMODORO) timerStart(TIMER_POMODORO, POMODORO_FOCUS_MIN * 60000000LL);
      else timerRestart();
    } else if (ev == INPUT_UP && rtcTimer.mode == TIMER_COUNTDOWN) {
      rtcTimer.durationUs += 60000000LL;
    } else if (ev == INPUT_DOWN) {
      timerStop();
      currentScreen = SCREEN_TIMER;
      selectedIndex = 0;
    }
  }
}

// -----------------------------------------------------------------------------
// DOCUMENT SCANNER: PAGE DETECTION, PERSPECTIVE CORRECTION, CLEAN-UP
// -----------------------------------------------------------------------------
// The camera captures UXGA (1600 x 1200, the sensor's largest size). The page is found on
// a quarter-size copy, then the full-size grey image is warped to an upright page and
// thresholded against a local paper-brightness map straight into a 1-bit page, so no
// warped grey copy is ever held. Pages are stored CCITT G4 compressed in a real PDF.

// Decodes a camera JPEG to 8-bit grey at 1/1, 1/2, 1/4 or 1/8 scale. The RGB565 output is
// converted to grey in place (each grey byte lands at or before the pixel it came from),
// so a full UXGA frame needs 3.84 MB of PSRAM at the peak and 1.92 MB after.
uint8_t* decodeJpegGray(const uint8_t* jpg, size_t len, esp_jpeg_image_scale_t scale, int& w, int& h) {
  esp_jpeg_image_cfg_t cfg = {};
  cfg.indata = (uint8_t*)jpg;
  cfg.indata_size = len;
  cfg.out_format = JPEG_IMAGE_FORMAT_RGB565;
  cfg.out_scale = scale;
  esp_jpeg_image_output_t info = {};
  if (esp_jpeg_get_image_info(&cfg, &info) != ESP_OK) return nullptr;
  w = info.width;
  h = info.height;
  size_t n = (size_t)w * h;
  uint8_t* buf = (uint8_t*)ps_malloc(n * 2);
  if (!buf) return nullptr;
  cfg.outbuf = buf;
  cfg.outbuf_size = n * 2;
  cfg.priv.read = 0;
  if (esp_jpeg_decode(&cfg, &info) != ESP_OK) {
    free(buf);
    return nullptr;
  }
  // Use the size the decoder reports for what it actually wrote (never larger than asked).
  if (info.width && info.height && (size_t)info.width * info.height <= n) {
    w = info.width;
    h = info.height;
    n = (size_t)w * h;
  }
  for (size_t i = 0; i < n; i++) {
    uint16_t v = buf[2 * i] | (buf[2 * i + 1] << 8);  // RGB565, little-endian (no byte swap)
    int r = (v >> 11) << 3, g = ((v >> 5) & 63) << 2, b = (v & 31) << 3;
    buf[i] = (77 * r + 150 * g + 29 * b) >> 8;
  }
  uint8_t* shrunk = (uint8_t*)realloc(buf, n);
  return shrunk ? shrunk : buf;
}

// Finds the page: the largest bright region after a blur and an Otsu threshold, with its
// corners taken as the region's extreme points along the two diagonals. Works on a small
// grey image (about 400 x 300); corners come back in that image's pixels.
ScanQuad detectPage(const uint8_t* gray, int w, int h) {
  ScanQuad q = {{0, (float)w - 1, (float)w - 1, 0}, {0, 0, (float)h - 1, (float)h - 1}, false};
  int n = w * h;
  uint8_t* img = (uint8_t*)ps_malloc(n);
  int32_t* queue = (int32_t*)ps_malloc(n * sizeof(int32_t));
  uint8_t* seen = (uint8_t*)ps_malloc(n);
  if (!img || !queue || !seen) {
    free(img);
    free(queue);
    free(seen);
    return q;
  }
  // 3x3 box blur and histogram.
  uint32_t hist[256] = {0};
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      int sum = 0, c = 0;
      for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
          int xx = x + dx, yy = y + dy;
          if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
          sum += gray[yy * w + xx];
          c++;
        }
      img[y * w + x] = sum / c;
      hist[img[y * w + x]]++;
    }
  }
  // Otsu threshold.
  double total = 0;
  for (int i = 0; i < 256; i++) total += (double)i * hist[i];
  double sumB = 0, best = -1;
  uint32_t wB = 0;
  int threshold = 128;
  for (int t = 0; t < 256; t++) {
    wB += hist[t];
    if (!wB) continue;
    uint32_t wF = n - wB;
    if (!wF) break;
    sumB += (double)t * hist[t];
    double mB = sumB / wB, mF = (total - sumB) / wF;
    double between = (double)wB * wF * (mB - mF) * (mB - mF);
    if (between > best) {
      best = between;
      threshold = t;
    }
  }
  // Largest 4-connected bright region.
  memset(seen, 0, n);
  int bestStart = -1, bestSize = 0;
  for (int start = 0; start < n; start++) {
    if (seen[start] || img[start] <= threshold) continue;
    int head = 0, tail = 0;
    queue[tail++] = start;
    seen[start] = 1;
    while (head < tail) {
      int p = queue[head++];
      int x = p % w, y = p / w;
      const int nb[4] = {x > 0 ? p - 1 : -1, x < w - 1 ? p + 1 : -1, y > 0 ? p - w : -1, y < h - 1 ? p + w : -1};
      for (int k : nb) {
        if (k >= 0 && !seen[k] && img[k] > threshold) {
          seen[k] = 1;
          queue[tail++] = k;
        }
      }
    }
    if (tail > bestSize) {
      bestSize = tail;
      bestStart = start;
    }
  }
  if (bestStart >= 0 && bestSize > n / 10) {
    // Walk the winning region again (marking it 2) and keep its diagonal extremes.
    int head = 0, tail = 0;
    queue[tail++] = bestStart;
    seen[bestStart] = 2;
    int minSum = INT32_MAX, maxSum = INT32_MIN, minDiff = INT32_MAX, maxDiff = INT32_MIN;
    int tl = bestStart, br = bestStart, tr = bestStart, bl = bestStart;
    while (head < tail) {
      int p = queue[head++];
      int x = p % w, y = p / w;
      if (x + y < minSum) { minSum = x + y; tl = p; }
      if (x + y > maxSum) { maxSum = x + y; br = p; }
      if (x - y > maxDiff) { maxDiff = x - y; tr = p; }
      if (x - y < minDiff) { minDiff = x - y; bl = p; }
      const int nb[4] = {x > 0 ? p - 1 : -1, x < w - 1 ? p + 1 : -1, y > 0 ? p - w : -1, y < h - 1 ? p + w : -1};
      for (int k : nb) {
        if (k >= 0 && seen[k] == 1) {
          seen[k] = 2;
          queue[tail++] = k;
        }
      }
    }
    const int corners[4] = {tl, tr, br, bl};
    ScanQuad found;
    for (int i = 0; i < 4; i++) {
      found.x[i] = corners[i] % w + 0.5f;
      found.y[i] = corners[i] / w + 0.5f;
    }
    // Accept a convex quadrilateral covering at least 12% of the frame.
    float area = 0;
    bool convex = true;
    for (int i = 0; i < 4; i++) {
      int j = (i + 1) % 4, k = (i + 2) % 4;
      area += found.x[i] * found.y[j] - found.x[j] * found.y[i];
      float cross = (found.x[j] - found.x[i]) * (found.y[k] - found.y[j]) - (found.y[j] - found.y[i]) * (found.x[k] - found.x[j]);
      if (cross <= 0) convex = false;
    }
    if (convex && fabsf(area) / 2 > 0.12f * n) {
      found.found = true;
      q = found;
    }
  }
  free(img);
  free(queue);
  free(seen);
  return q;
}

// Page shape: A4 or US Letter when the detected sides are within 7% of it, else as found.
// Returns height / width of the page; landscape pages give values below 1.
float scanPageRatio(const ScanQuad& q, const char*& sizeName) {
  auto len = [&](int a, int b) { return sqrtf(sq(q.x[a] - q.x[b]) + sq(q.y[a] - q.y[b])); };
  float w = (len(0, 1) + len(3, 2)) / 2, h = (len(0, 3) + len(1, 2)) / 2;
  float r = h / max(1.0f, w);
  const float a4 = 297.0f / 210.0f, letter = 11.0f / 8.5f;
  struct { float ratio; const char* name; } sizes[4] = {{a4, "A4"}, {letter, "Letter"}, {1 / a4, "A4 landscape"}, {1 / letter, "Letter landscape"}};
  for (auto& s : sizes) {
    if (fabsf(r - s.ratio) / s.ratio < 0.07f) {
      sizeName = s.name;
      return s.ratio;
    }
  }
  sizeName = "as found";
  return r;
}

// Solves the 3x3 homography taking (0,0) (W,0) (W,H) (0,H) to the quad's corners.
bool scanHomography(const ScanQuad& q, float W, float H, double m[9]) {
  const double src[4][2] = {{0, 0}, {W, 0}, {W, H}, {0, H}};
  double A[8][9];
  for (int i = 0; i < 4; i++) {
    double x = src[i][0], y = src[i][1], u = q.x[i], v = q.y[i];
    double r1[9] = {x, y, 1, 0, 0, 0, -u * x, -u * y, u};
    double r2[9] = {0, 0, 0, x, y, 1, -v * x, -v * y, v};
    memcpy(A[2 * i], r1, sizeof(r1));
    memcpy(A[2 * i + 1], r2, sizeof(r2));
  }
  for (int c = 0; c < 8; c++) {  // Gaussian elimination with partial pivoting
    int pivot = c;
    for (int r = c + 1; r < 8; r++) if (fabs(A[r][c]) > fabs(A[pivot][c])) pivot = r;
    if (fabs(A[pivot][c]) < 1e-12) return false;
    for (int k = 0; k < 9; k++) std::swap(A[c][k], A[pivot][k]);
    for (int r = 0; r < 8; r++) {
      if (r == c) continue;
      double f = A[r][c] / A[c][c];
      for (int k = c; k < 9; k++) A[r][k] -= f * A[c][k];
    }
  }
  for (int i = 0; i < 8; i++) m[i] = A[i][8] / A[i][i];
  m[8] = 1;
  return true;
}

// Paper brightness per 32 x 32 block: the mean of the block's brighter half, smoothed.
// Ink then counts as "noticeably darker than the paper around it", which copes with
// shadows and uneven light much better than one global threshold.
static const int SCAN_BG_BLOCK = 32;
uint8_t* scanBackground(const uint8_t* gray, int w, int h, int& gw, int& gh) {
  gw = (w + SCAN_BG_BLOCK - 1) / SCAN_BG_BLOCK;
  gh = (h + SCAN_BG_BLOCK - 1) / SCAN_BG_BLOCK;
  uint8_t* grid = (uint8_t*)ps_malloc(gw * gh);
  uint8_t* tmp = (uint8_t*)ps_malloc(gw * gh);
  if (!grid || !tmp) {
    free(grid);
    free(tmp);
    return nullptr;
  }
  for (int by = 0; by < gh; by++) {
    for (int bx = 0; bx < gw; bx++) {
      int x0 = bx * SCAN_BG_BLOCK, y0 = by * SCAN_BG_BLOCK;
      int x1 = min(w, x0 + SCAN_BG_BLOCK), y1 = min(h, y0 + SCAN_BG_BLOCK);
      uint32_t sum = 0, count = 0;
      for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) sum += gray[y * w + x], count++;
      int mean = sum / max((uint32_t)1, count);
      uint32_t bsum = 0, bcount = 0;
      for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
          if (gray[y * w + x] >= mean) bsum += gray[y * w + x], bcount++;
      grid[by * gw + bx] = bcount ? bsum / bcount : mean;
    }
  }
  // A block full of ink reads darker than real paper: take the max of each 3x3 neighbourhood,
  // then average, so text-heavy blocks borrow the paper level from their neighbours.
  for (int pass = 0; pass < 2; pass++) {
    for (int y = 0; y < gh; y++) {
      for (int x = 0; x < gw; x++) {
        int best = 0, sum = 0, c = 0;
        for (int dy = -1; dy <= 1; dy++)
          for (int dx = -1; dx <= 1; dx++) {
            int xx = x + dx, yy = y + dy;
            if (xx < 0 || yy < 0 || xx >= gw || yy >= gh) continue;
            int v = grid[yy * gw + xx];
            best = max(best, v);
            sum += v;
            c++;
          }
        tmp[y * gw + x] = pass == 0 ? best : sum / c;
      }
    }
    memcpy(grid, tmp, gw * gh);
  }
  free(tmp);
  return grid;
}

// Warps the quad to an upright W x H page and thresholds it into 1-bit (1 = black).
bool scanWarp(const uint8_t* gray, int w, int h, const ScanQuad& q, int W, int H, uint8_t* bits) {
  double m[9];
  if (!scanHomography(q, W, H, m)) return false;
  int gw, gh;
  uint8_t* bg = scanBackground(gray, w, h, gw, gh);
  if (!bg) return false;
  int rowBytes = (W + 7) / 8;
  memset(bits, 0, (size_t)rowBytes * H);
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      double d = m[6] * (x + 0.5) + m[7] * (y + 0.5) + m[8];
      float sx = (m[0] * (x + 0.5) + m[1] * (y + 0.5) + m[2]) / d - 0.5f;
      float sy = (m[3] * (x + 0.5) + m[4] * (y + 0.5) + m[5]) / d - 0.5f;
      if (sx < 0 || sy < 0 || sx > w - 1.001f || sy > h - 1.001f) continue;
      int ix = (int)sx, iy = (int)sy;
      float fx = sx - ix, fy = sy - iy;
      const uint8_t* p = gray + iy * w + ix;
      float g = (p[0] * (1 - fx) + p[1] * fx) * (1 - fy) + (p[w] * (1 - fx) + p[w + 1] * fx) * fy;
      float bx = constrain(sx / SCAN_BG_BLOCK - 0.5f, 0.0f, gw - 1.001f), by = constrain(sy / SCAN_BG_BLOCK - 0.5f, 0.0f, gh - 1.001f);
      int jx = min((int)bx, gw - 2 < 0 ? 0 : gw - 2), jy = min((int)by, gh - 2 < 0 ? 0 : gh - 2);
      float ux = gw > 1 ? bx - jx : 0, uy = gh > 1 ? by - jy : 0;
      const uint8_t* b = bg + jy * gw + jx;
      int bxs = gw > 1 ? 1 : 0, bys = gh > 1 ? gw : 0;
      float paper = (b[0] * (1 - ux) + b[bxs] * ux) * (1 - uy) + (b[bys] * (1 - ux) + b[bys + bxs] * ux) * uy;
      // 0.75 keeps small print whole without bloating it (0.80 thickened strokes and 0.65
      // broke letters on blurred test pages).
      if (g < paper * 0.75f - 4) bits[y * rowBytes + (x >> 3)] |= 0x80 >> (x & 7);
    }
  }
  free(bg);
  // Clear a thin margin: the corners sit on the paper's edge, so the edge itself or its
  // shadow would otherwise show as a line along the border.
  int margin = max(4, W / 80);
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      if (y >= margin && y < H - margin && x == margin) x = W - margin;
      if (x >= W) break;
      bits[y * rowBytes + (x >> 3)] &= ~(0x80 >> (x & 7));
    }
  }
  // Remove lone black specks (no black neighbour in the 3x3 around them).
  for (int y = 1; y < H - 1; y++) {
    for (int x = 1; x < W - 1; x++) {
      auto black = [&](int xx, int yy) { return (bits[yy * rowBytes + (xx >> 3)] >> (7 - (xx & 7))) & 1; };
      if (!black(x, y)) continue;
      int nbs = black(x - 1, y - 1) + black(x, y - 1) + black(x + 1, y - 1) + black(x - 1, y) + black(x + 1, y) +
                black(x - 1, y + 1) + black(x, y + 1) + black(x + 1, y + 1);
      if (!nbs) bits[y * rowBytes + (x >> 3)] &= ~(0x80 >> (x & 7));
    }
  }
  return true;
}

// -----------------------------------------------------------------------------
// CCITT GROUP 4 (T.6) ENCODER
// -----------------------------------------------------------------------------
struct G4Code { uint16_t code; uint8_t len; };
// Terminating codes for runs 0-63, then make-up codes for 64-1728 (index 63 + run/64).
static const G4Code G4_WHITE[] = {
  {0x35, 8}, {0x7, 6}, {0x7, 4}, {0x8, 4}, {0xB, 4}, {0xC, 4}, {0xE, 4}, {0xF, 4}, {0x13, 5}, {0x14, 5}, {0x7, 5},
  {0x8, 5}, {0x8, 6}, {0x3, 6}, {0x34, 6}, {0x35, 6}, {0x2A, 6}, {0x2B, 6}, {0x27, 7}, {0xC, 7}, {0x8, 7}, {0x17, 7},
  {0x3, 7}, {0x4, 7}, {0x28, 7}, {0x2B, 7}, {0x13, 7}, {0x24, 7}, {0x18, 7}, {0x2, 8}, {0x3, 8}, {0x1A, 8}, {0x1B, 8},
  {0x12, 8}, {0x13, 8}, {0x14, 8}, {0x15, 8}, {0x16, 8}, {0x17, 8}, {0x28, 8}, {0x29, 8}, {0x2A, 8}, {0x2B, 8},
  {0x2C, 8}, {0x2D, 8}, {0x4, 8}, {0x5, 8}, {0xA, 8}, {0xB, 8}, {0x52, 8}, {0x53, 8}, {0x54, 8}, {0x55, 8}, {0x24, 8},
  {0x25, 8}, {0x58, 8}, {0x59, 8}, {0x5A, 8}, {0x5B, 8}, {0x4A, 8}, {0x4B, 8}, {0x32, 8}, {0x33, 8}, {0x34, 8},
  // make-up 64 .. 1728
  {0x1B, 5}, {0x12, 5}, {0x17, 6}, {0x37, 7}, {0x36, 8}, {0x37, 8}, {0x64, 8}, {0x65, 8}, {0x68, 8}, {0x67, 8},
  {0xCC, 9}, {0xCD, 9}, {0xD2, 9}, {0xD3, 9}, {0xD4, 9}, {0xD5, 9}, {0xD6, 9}, {0xD7, 9}, {0xD8, 9}, {0xD9, 9},
  {0xDA, 9}, {0xDB, 9}, {0x98, 9}, {0x99, 9}, {0x9A, 9}, {0x18, 6}, {0x9B, 9},
};
static const G4Code G4_BLACK[] = {
  {0x37, 10}, {0x2, 3}, {0x3, 2}, {0x2, 2}, {0x3, 3}, {0x3, 4}, {0x2, 4}, {0x3, 5}, {0x5, 6}, {0x4, 6}, {0x4, 7},
  {0x5, 7}, {0x7, 7}, {0x4, 8}, {0x7, 8}, {0x18, 9}, {0x17, 10}, {0x18, 10}, {0x8, 10}, {0x67, 11}, {0x68, 11},
  {0x6C, 11}, {0x37, 11}, {0x28, 11}, {0x17, 11}, {0x18, 11}, {0xCA, 12}, {0xCB, 12}, {0xCC, 12}, {0xCD, 12},
  {0x68, 12}, {0x69, 12}, {0x6A, 12}, {0x6B, 12}, {0xD2, 12}, {0xD3, 12}, {0xD4, 12}, {0xD5, 12}, {0xD6, 12},
  {0xD7, 12}, {0x6C, 12}, {0x6D, 12}, {0xDA, 12}, {0xDB, 12}, {0x54, 12}, {0x55, 12}, {0x56, 12}, {0x57, 12},
  {0x64, 12}, {0x65, 12}, {0x52, 12}, {0x53, 12}, {0x24, 12}, {0x37, 12}, {0x38, 12}, {0x27, 12}, {0x28, 12},
  {0x58, 12}, {0x59, 12}, {0x2B, 12}, {0x2C, 12}, {0x5A, 12}, {0x66, 12}, {0x67, 12},
  // make-up 64 .. 1728
  {0xF, 10}, {0xC8, 12}, {0xC9, 12}, {0x5B, 12}, {0x33, 12}, {0x34, 12}, {0x35, 12}, {0x6C, 13}, {0x6D, 13},
  {0x4A, 13}, {0x4B, 13}, {0x4C, 13}, {0x4D, 13}, {0x72, 13}, {0x73, 13}, {0x74, 13}, {0x75, 13}, {0x76, 13},
  {0x77, 13}, {0x52, 13}, {0x53, 13}, {0x54, 13}, {0x55, 13}, {0x5A, 13}, {0x5B, 13}, {0x64, 13}, {0x65, 13},
};
// Extended make-up codes 1792 .. 2560, shared by both colours.
static const G4Code G4_EXTENDED[] = {
  {0x8, 11}, {0xC, 11}, {0xD, 11}, {0x12, 12}, {0x13, 12}, {0x14, 12}, {0x15, 12}, {0x16, 12}, {0x17, 12},
  {0x1C, 12}, {0x1D, 12}, {0x1E, 12}, {0x1F, 12},
};
// Vertical mode codes for b1 - a1 = -3 .. 3 (VR3 .. VL3).
static const G4Code G4_VERTICAL[7] = {{0x3, 7}, {0x3, 6}, {0x3, 3}, {0x1, 1}, {0x2, 3}, {0x2, 6}, {0x2, 7}};

struct BitWriter {
  uint8_t* buf;
  size_t cap, len;
  uint32_t acc;
  int nbits;
  bool overflow;
  void put(uint32_t code, int n) {
    acc = (acc << n) | (code & ((1u << n) - 1));
    nbits += n;
    while (nbits >= 8) {
      nbits -= 8;
      if (len < cap) buf[len++] = (uint8_t)(acc >> nbits);
      else overflow = true;
    }
  }
  void flush() {
    if (nbits > 0) put(0, 8 - nbits);
  }
};

void g4PutRun(BitWriter& bw, int run, bool black) {
  const G4Code* t = black ? G4_BLACK : G4_WHITE;
  while (run >= 2624) {
    bw.put(G4_EXTENDED[12].code, G4_EXTENDED[12].len);  // 2560
    run -= 2560;
  }
  if (run >= 64) {
    int mk = run / 64 * 64;
    if (mk >= 1792) bw.put(G4_EXTENDED[(mk - 1792) / 64].code, G4_EXTENDED[(mk - 1792) / 64].len);
    else bw.put(t[63 + mk / 64].code, t[63 + mk / 64].len);
    run -= mk;
  }
  bw.put(t[run].code, t[run].len);
}

inline int g4Pixel(const uint8_t* row, int x) { return (row[x >> 3] >> (7 - (x & 7))) & 1; }

// First position at or after start whose colour differs from colour (or width).
int g4FindDiff(const uint8_t* row, int start, int width, int colour) {
  int x = start;
  while (x < width && g4Pixel(row, x) == colour) x++;
  return x;
}

// Encodes a 1-bit image (rows of (width+7)/8 bytes, 1 = black) as CCITT G4 (K = -1).
// Returns the number of bytes written, or 0 if out was too small.
size_t g4Encode(const uint8_t* bits, int width, int height, uint8_t* out, size_t cap) {
  int rowBytes = (width + 7) / 8;
  uint8_t* white = (uint8_t*)calloc(rowBytes, 1);  // the imaginary all-white line above the page
  if (!white) return 0;
  BitWriter bw = {out, cap, 0, 0, 0, false};
  for (int y = 0; y < height; y++) {
    const uint8_t* cur = bits + (size_t)y * rowBytes;
    const uint8_t* ref = y ? cur - rowBytes : white;
    int a0 = 0;
    int a1 = g4Pixel(cur, 0) ? 0 : g4FindDiff(cur, 0, width, 0);
    int b1 = g4Pixel(ref, 0) ? 0 : g4FindDiff(ref, 0, width, 0);
    for (;;) {
      int b2 = b1 < width ? g4FindDiff(ref, b1, width, g4Pixel(ref, b1)) : width;
      if (b2 >= a1) {
        int d = b1 - a1;
        if (d < -3 || d > 3) {  // horizontal mode
          int a2 = a1 < width ? g4FindDiff(cur, a1, width, g4Pixel(cur, a1)) : width;
          bw.put(0x1, 3);
          bool startBlack = (a0 + a1 != 0) && g4Pixel(cur, a0);
          g4PutRun(bw, a1 - a0, startBlack);
          g4PutRun(bw, a2 - a1, !startBlack);
          a0 = a2;
        } else {  // vertical mode
          bw.put(G4_VERTICAL[d + 3].code, G4_VERTICAL[d + 3].len);
          a0 = a1;
        }
      } else {  // pass mode
        bw.put(0x1, 4);
        a0 = b2;
      }
      if (a0 >= width) break;
      int colour = g4Pixel(cur, a0);
      a1 = g4FindDiff(cur, a0, width, colour);
      b1 = g4FindDiff(ref, a0, width, !colour);
      b1 = g4FindDiff(ref, b1, width, colour);
    }
  }
  bw.put(0x001, 12);  // EOFB
  bw.put(0x001, 12);
  bw.flush();
  free(white);
  return bw.overflow ? 0 : bw.len;
}

// -----------------------------------------------------------------------------
// PDF 1.4 AND BMP WRITERS
// -----------------------------------------------------------------------------
size_t pdfPrint(File& f, size_t& pos, const String& s) {
  size_t n = f.print(s);
  pos += n;
  return n;
}

// Writes the pages as one PDF: each page is an image XObject (1-bit DeviceGray,
// CCITTFaxDecode K -1) drawn over the whole page. Object 1 is the catalog, 2 the page tree,
// 3 the document info, then three objects per page (page, contents, image).
bool writeScanPdf(fs::FS& fs, const String& path, const ScanPage* pages, int count, const String& created) {
  File f = fs.open(path, FILE_WRITE);
  if (!f) return false;
  const int objects = 3 + 3 * count;
  std::vector<size_t> offset(objects + 1, 0);
  size_t pos = 0;
  pdfPrint(f, pos, "%PDF-1.4\n");
  const uint8_t binaryMark[] = {'%', 0xE2, 0xE3, 0xCF, 0xD3, '\n'};
  pos += f.write(binaryMark, sizeof(binaryMark));
  for (int i = 0; i < count; i++) {
    const ScanPage& p = pages[i];
    int pageObj = 4 + 3 * i, contentObj = pageObj + 1, imageObj = pageObj + 2;
    char num[48];
    auto fmt = [&](float v) { snprintf(num, sizeof(num), "%.2f", v); return String(num); };
    offset[pageObj] = pos;
    pdfPrint(f, pos, String(pageObj) + " 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " + fmt(p.ptW) + " " + fmt(p.ptH) +
                     "] /Resources << /XObject << /Im0 " + imageObj + " 0 R >> >> /Contents " + contentObj + " 0 R >>\nendobj\n");
    String content = "q " + fmt(p.ptW) + " 0 0 " + fmt(p.ptH) + " 0 0 cm /Im0 Do Q\n";
    offset[contentObj] = pos;
    pdfPrint(f, pos, String(contentObj) + " 0 obj\n<< /Length " + content.length() + " >>\nstream\n" + content + "endstream\nendobj\n");
    offset[imageObj] = pos;
    pdfPrint(f, pos, String(imageObj) + " 0 obj\n<< /Type /XObject /Subtype /Image /Width " + p.width + " /Height " + p.height +
                     " /ColorSpace /DeviceGray /BitsPerComponent 1 /Filter /CCITTFaxDecode /DecodeParms << /K -1 /Columns " +
                     p.width + " /Rows " + p.height + " /BlackIs1 false >> /Length " + (unsigned long)p.g4Len + " >>\nstream\n");
    if (f.write(p.g4, p.g4Len) != p.g4Len) {
      f.close();
      fs.remove(path);
      return false;
    }
    pos += p.g4Len;
    pdfPrint(f, pos, "\nendstream\nendobj\n");
  }
  offset[2] = pos;
  String kids;
  for (int i = 0; i < count; i++) kids += String(4 + 3 * i) + " 0 R ";
  pdfPrint(f, pos, "2 0 obj\n<< /Type /Pages /Kids [" + kids + "] /Count " + count + " >>\nendobj\n");
  offset[3] = pos;
  pdfPrint(f, pos, "3 0 obj\n<< /Producer (Ink Handheld " INK_VERSION ") /Title (Scan)" +
                   (created.length() ? " /CreationDate (D:" + created + ")" : String("")) + " >>\nendobj\n");
  offset[1] = pos;
  pdfPrint(f, pos, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
  size_t xref = pos;
  pdfPrint(f, pos, "xref\n0 " + String(objects + 1) + "\n0000000000 65535 f \n");
  for (int i = 1; i <= objects; i++) {
    char line[24];
    snprintf(line, sizeof(line), "%010lu 00000 n \n", (unsigned long)offset[i]);
    pdfPrint(f, pos, line);
  }
  pdfPrint(f, pos, "trailer\n<< /Size " + String(objects + 1) + " /Root 1 0 R /Info 3 0 R >>\nstartxref\n" + String((unsigned long)xref) + "\n%%EOF\n");
  bool ok = f.size() == pos;
  f.close();
  return ok;
}

// A 1-bit BMP of the page (white = palette 0, black = palette 1), rows bottom-up.
bool writeScanBmp(fs::FS& fs, const String& path, const uint8_t* bits, int width, int height) {
  File f = fs.open(path, FILE_WRITE);
  if (!f) return false;
  int rowBytes = (width + 7) / 8, stride = (rowBytes + 3) & ~3;
  uint32_t dataSize = (uint32_t)stride * height, offBits = 14 + 40 + 8, fileSize = offBits + dataSize;
  uint8_t hdr[62] = {'B', 'M'};
  auto put32 = [&](int at, uint32_t v) { for (int i = 0; i < 4; i++) hdr[at + i] = v >> (8 * i); };
  auto put16 = [&](int at, uint16_t v) { hdr[at] = v; hdr[at + 1] = v >> 8; };
  put32(2, fileSize);
  put32(10, offBits);
  put32(14, 40);
  put32(18, width);
  put32(22, height);
  put16(26, 1);
  put16(28, 1);
  put32(34, dataSize);
  put32(38, 5669);  // 144 dpi in pixels per metre, a nominal value
  put32(42, 5669);
  put32(46, 2);
  // palette: 0 = white, 1 = black (BGRA)
  hdr[54] = hdr[55] = hdr[56] = 0xFF;
  bool ok = f.write(hdr, sizeof(hdr)) == sizeof(hdr);
  uint8_t* row = (uint8_t*)calloc(stride, 1);
  for (int y = height - 1; ok && y >= 0; y--) {
    memcpy(row, bits + (size_t)y * rowBytes, rowBytes);
    ok = f.write(row, stride) == (size_t)stride;
  }
  free(row);
  f.close();
  if (!ok) fs.remove(path);
  return ok;
}

// -----------------------------------------------------------------------------
// DOCUMENT SCANNER: SCREENS AND FILES
// -----------------------------------------------------------------------------

// PDF CreationDate and file stamp from the local clock, or "" when the clock is not set.
String scanTimestamp(bool forPdf) {
  time_t now = time(nullptr);
  if (now < 1700000000) return "";
  time_t local = now - (time_t)timezoneOffsetMinutes * 60;
  struct tm t;
  gmtime_r(&local, &t);
  char buf[24];
  if (forPdf) strftime(buf, sizeof(buf), "%Y%m%d%H%M%S", &t);
  else strftime(buf, sizeof(buf), "%Y%m%d-%H%M", &t);
  return String(buf);
}

String nextScanBaseName() {
  storageFS->mkdir(DIR_SCANS);
  String stamp = scanTimestamp(false);
  String base = String(DIR_SCANS "/scan-") + (stamp.length() ? stamp : String("nodate"));
  String candidate = base;
  for (int n = 2; storageFS->exists(candidate + ".pdf") || storageFS->exists(candidate + "-p1.bmp"); n++) candidate = base + "-" + n;
  return candidate;
}

void freeScanPages() {
  for (int i = 0; i < scanPageCount; i++) free(scanPages[i].g4);
  scanPageCount = 0;
  free(scanPageBits);
  scanPageBits = nullptr;
  scanBaseName = "";
}

// Grabs one frame and runs page detection on a quarter-size grey copy; also leaves an
// e-paper preview of it in photoBW.
bool scanPreviewFrame() {
  if (!initCamera(FRAMESIZE_UXGA)) return false;
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) return false;
  int w, h;
  uint8_t* gray = decodeJpegGray(fb->buf, fb->len, JPEG_IMAGE_SCALE_1_4, w, h);
  esp_camera_fb_return(fb);
  if (!gray) return false;
  scanQuad = detectPage(gray, w, h);
  scanQuadW = w;
  scanQuadH = h;
  bool ok = imageToEpaperBits(gray, 1, w, h, photoBW, SCAN_PREVIEW_W, SCAN_PREVIEW_H);
  free(gray);
  photoBWValid = ok;
  return ok;
}

// Shows "Working..." while the page is processed (a few seconds).
void scanShowBusy(const char* what) {
  scanMessage = what;
  render(false);
}

// Captures the page at full size, warps and cleans it, and shows it for review.
bool scanCapture() {
  if (scanPageCount >= SCAN_MAX_PAGES) {
    scanMessage = "Page limit reached: finish this PDF";
    return false;
  }
  scanShowBusy("Capturing...");
  if (!initCamera(FRAMESIZE_UXGA)) { scanMessage = "Camera error"; return false; }
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) { scanMessage = "Camera error"; return false; }
  int w, h;
  uint8_t* gray = decodeJpegGray(fb->buf, fb->len, JPEG_IMAGE_SCALE_0, w, h);
  esp_camera_fb_return(fb);
  if (!gray) { scanMessage = "Not enough memory to decode"; return false; }
  scanShowBusy("Finding the page...");

  // Detect on a quarter-size box-filtered copy of the same frame.
  int sw = w / 4, sh = h / 4;
  uint8_t* small = (uint8_t*)ps_malloc(sw * sh);
  if (!small) { free(gray); scanMessage = "Out of memory"; return false; }
  for (int y = 0; y < sh; y++)
    for (int x = 0; x < sw; x++) {
      int sum = 0;
      for (int dy = 0; dy < 4; dy++)
        for (int dx = 0; dx < 4; dx++) sum += gray[(y * 4 + dy) * w + x * 4 + dx];
      small[y * sw + x] = sum / 16;
    }
  ScanQuad q = detectPage(small, sw, sh);
  free(small);
  scanQuad = q;
  scanQuadW = sw;
  scanQuadH = sh;
  ScanQuad full = q;
  for (int i = 0; i < 4; i++) {
    full.x[i] = q.x[i] * w / sw;
    full.y[i] = q.y[i] * h / sh;
  }

  // Output size: the page's longer side gets about 1.25x the pixels it covers in the
  // photo (no point inventing more), between 800 and 1700 px; width a multiple of 8.
  float ratio = scanPageRatio(full, scanSizeName);
  auto edge = [&](int a, int b) { return sqrtf(sq(full.x[a] - full.x[b]) + sq(full.y[a] - full.y[b])); };
  float longest = max(max(edge(0, 1), edge(3, 2)), max(edge(0, 3), edge(1, 2)));
  int longSide = constrain((int)(longest * 1.25f), 800, 1700);
  int W = ratio >= 1 ? (int)(longSide / ratio) : longSide;
  int H = ratio >= 1 ? longSide : (int)(longSide * ratio);
  W = (W + 7) / 8 * 8;
  free(scanPageBits);
  scanPageBits = (uint8_t*)ps_malloc((size_t)W / 8 * H);
  if (!scanPageBits) { free(gray); scanMessage = "Out of memory"; return false; }
  scanShowBusy("Straightening and cleaning...");
  bool ok = scanWarp(gray, w, h, full, W, H, scanPageBits);
  free(gray);
  if (!ok) { scanMessage = "Could not straighten the page"; return false; }
  scanPageW = W;
  scanPageH = H;
  // A4 / Letter pages get their real size; other shapes keep A4's width.
  if (!strcmp(scanSizeName, "A4")) { scanPagePtW = 595.28f; scanPagePtH = 841.89f; }
  else if (!strcmp(scanSizeName, "A4 landscape")) { scanPagePtW = 841.89f; scanPagePtH = 595.28f; }
  else if (!strcmp(scanSizeName, "Letter")) { scanPagePtW = 612; scanPagePtH = 792; }
  else if (!strcmp(scanSizeName, "Letter landscape")) { scanPagePtW = 792; scanPagePtH = 612; }
  else { scanPagePtW = 595.28f; scanPagePtH = 595.28f * H / W; }
  scanMessage = q.found ? "" : "No page edges found: whole frame used";
  return true;
}

// Keeps the reviewed page: compresses it into the PDF's page list and saves its BMP.
bool scanKeepPage() {
  if (!scanPageBits) return false;
  if (!scanBaseName.length()) scanBaseName = nextScanBaseName();
  size_t rawLen = (size_t)scanPageW / 8 * scanPageH;
  uint8_t* g4 = (uint8_t*)ps_malloc(rawLen + rawLen / 2 + 64);
  size_t len = g4 ? g4Encode(scanPageBits, scanPageW, scanPageH, g4, rawLen + rawLen / 2 + 64) : 0;
  if (!len) {
    free(g4);
    scanMessage = "Out of memory compressing the page";
    return false;
  }
  uint8_t* fit = (uint8_t*)realloc(g4, len);
  ScanPage& p = scanPages[scanPageCount++];
  p = {fit ? fit : g4, len, scanPageW, scanPageH, scanPagePtW, scanPagePtH};
  bool bmp = writeScanBmp(*storageFS, scanBaseName + "-p" + scanPageCount + ".bmp", scanPageBits, scanPageW, scanPageH);
  storageFault = !bmp;
  free(scanPageBits);
  scanPageBits = nullptr;
  scanMessage = String("Page ") + scanPageCount + " kept" + (bmp ? "" : " (BMP not saved)");
  return true;
}

// Writes all kept pages into one PDF.
bool scanFinish() {
  if (!scanPageCount) return false;
  scanShowBusy("Writing PDF...");
  String path = scanBaseName + ".pdf";
  bool ok = writeScanPdf(*storageFS, path, scanPages, scanPageCount, scanTimestamp(true));
  storageFault = !ok;
  int pages = scanPageCount;
  freeScanPages();
  int slash = path.lastIndexOf('/');
  scanMessage = ok ? "Saved " + path.substring(slash + 1) + " (" + pages + (pages == 1 ? " page)" : " pages)") : String("PDF not saved");
  return ok;
}

void leaveScanner() {
  if (scanPageCount) scanFinish();  // never lose kept pages
  free(scanPageBits);
  scanPageBits = nullptr;
  stopCamera();
  goTools(TOOL_SCAN);
}

// Live view: the frame on the left with the detected page outlined, status on the right.
void drawScanLive() {
  if (photoBWValid) ui.drawBitmap(0, 0, photoBW, SCAN_PREVIEW_W, SCAN_PREVIEW_H, GxEPD_BLACK);
  else {
    ui.setCursor(40, 112);
    ui.print("Starting camera...");
  }
  if (photoBWValid && scanQuad.found && scanQuadW) {
    float sx = (float)SCAN_PREVIEW_W / scanQuadW, sy = (float)SCAN_PREVIEW_H / scanQuadH;
    for (int i = 0; i < 4; i++) {
      int j = (i + 1) % 4;
      int x0 = scanQuad.x[i] * sx, y0 = scanQuad.y[i] * sy, x1 = scanQuad.x[j] * sx, y1 = scanQuad.y[j] * sy;
      // White line with black edges so it shows on any background.
      for (int o = -2; o <= 2; o++) {
        uint16_t c = (o == -2 || o == 2) ? GxEPD_BLACK : GxEPD_WHITE;
        ui.drawLine(x0 + o, y0, x1 + o, y1, c);
        ui.drawLine(x0, y0 + o, x1, y1 + o, c);
      }
      ui.fillCircle(x0, y0, 5, GxEPD_BLACK);
      ui.fillCircle(x0, y0, 3, GxEPD_WHITE);
    }
  }
  // Right panel.
  int px = SCAN_PREVIEW_W + 6;
  ui.fillRect(SCAN_PREVIEW_W, 0, UI_W - SCAN_PREVIEW_W, UI_H, GxEPD_WHITE);
  ui.drawFastVLine(SCAN_PREVIEW_W, 0, UI_H, GxEPD_BLACK);
  ui.setTextSize(2);
  ui.setCursor(px, 8);
  ui.print("SCAN");
  ui.setTextSize(1);
  ui.setCursor(px, 34);
  ui.print("Pages: ");
  ui.print(scanPageCount);
  ui.setCursor(px, 50);
  ui.print(scanQuad.found ? "Page found" : "No page yet");
  drawWrapped(scanMessage, px, 70, 14, 12, 5);
  const char* help[] = {"Press:", " capture", "Right:", " save PDF", "Left:", " save, exit"};
  for (int i = 0; i < 6; i++) {
    ui.setCursor(px, 150 + i * 13);
    ui.print(help[i]);
  }
}

// Review: the cleaned page shrunk to the panel height, with keep / retake / finish.
void drawScanReview() {
  drawHeader("SCANNED PAGE");
  int boxH = FOOTER_LINE_Y - HEADER_H - 6;
  int boxW = scanPageH ? scanPageW * boxH / scanPageH : 0;
  int x0 = ROW_X, y0 = HEADER_H + 3;
  if (scanPageBits && boxW > 0) {
    int rowBytes = scanPageW / 8;
    for (int y = 0; y < boxH; y++) {
      int sy0 = y * scanPageH / boxH, sy1 = max(sy0 + 1, (y + 1) * scanPageH / boxH);
      for (int x = 0; x < boxW; x++) {
        int sx0 = x * scanPageW / boxW, sx1 = max(sx0 + 1, (x + 1) * scanPageW / boxW);
        int black = 0, total = 0;
        for (int yy = sy0; yy < sy1; yy++)
          for (int xx = sx0; xx < sx1; xx++, total++) black += (scanPageBits[yy * rowBytes + (xx >> 3)] >> (7 - (xx & 7))) & 1;
        if (black * 3 >= total) ui.drawPixel(x0 + x, y0 + y, GxEPD_BLACK);  // keep thin text visible
      }
    }
    ui.drawRect(x0 - 1, y0 - 1, boxW + 2, boxH + 2, GxEPD_BLACK);
  }
  int tx = x0 + boxW + 14;
  ui.setCursor(tx, 56);
  ui.print("Page ");
  ui.print(scanPageCount + 1);
  ui.setCursor(tx, 72);
  ui.print(scanPageW);
  ui.print(" x ");
  ui.print(scanPageH);
  ui.print(" px");
  ui.setCursor(tx, 88);
  ui.print("Size: ");
  ui.print(scanSizeName);
  drawWrapped(scanMessage, tx, 108, (UI_W - tx - 8) / 6, 12, 3);
  const char* help[] = {"Press: keep, next page", "Right: keep, save PDF", "Left: retake"};
  for (int i = 0; i < 3; i++) {
    ui.setCursor(tx, 160 + i * 14);
    ui.print(help[i]);
  }
  drawFooter("Pages are saved as one PDF in /ink/scans");
}

void handleScanInput(InputEvent ev) {
  if (currentScreen == SCREEN_SCAN) {
    if (ev == INPUT_LEFT) {
      leaveScanner();
    } else if (ev == INPUT_SELECT) {
      if (scanCapture()) currentScreen = SCREEN_SCAN_REVIEW;
      lastScanPreviewAt = millis();
    } else if (ev == INPUT_RIGHT && scanPageCount) {
      scanFinish();
    }
  } else if (currentScreen == SCREEN_SCAN_REVIEW) {
    if (ev == INPUT_LEFT) {
      free(scanPageBits);
      scanPageBits = nullptr;
      scanMessage = "Retake: line up the page";
      currentScreen = SCREEN_SCAN;
    } else if (ev == INPUT_SELECT) {
      scanKeepPage();
      currentScreen = SCREEN_SCAN;
    } else if (ev == INPUT_RIGHT) {
      if (scanKeepPage()) scanFinish();
      currentScreen = SCREEN_SCAN;
    }
    lastScanPreviewAt = 0;
  }
}

// Called from loop() while the live scan screen is open.
void updateScanPreview() {
  if (currentScreen != SCREEN_SCAN || millis() - lastScanPreviewAt < SCAN_PREVIEW_INTERVAL_MS) return;
  if (!scanPreviewFrame()) photoBWValid = false;
  lastScanPreviewAt = millis();
  render(false);
}

// -----------------------------------------------------------------------------
// BLUETOOTH REMOTE: BLE HID KEYBOARD + CONSUMER CONTROL
// -----------------------------------------------------------------------------
// The handheld pairs as a Bluetooth LE HID device (the ESP32-S3 has no Classic
// Bluetooth) using the core's NimBLE-based BLE library. One report map holds a keyboard
// (report 1: slide keys) and consumer control (report 2: media keys). Bonding keys are
// kept by NimBLE, so a paired host reconnects on its own when the Remote screen opens.
// BLE runs only while a Remote screen is open.

// clang-format off
static const uint8_t REMOTE_REPORT_MAP[] = {
  // Keyboard, report ID 1: modifiers, reserved byte, six key slots.
  0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01,
  0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
  0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
  0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00,
  0xC0,
  // Consumer control, report ID 2: one bit per media key, two bits padding.
  0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x02,
  0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x06,
  0x09, 0xE9,  // volume up
  0x09, 0xEA,  // volume down
  0x09, 0xE2,  // mute
  0x09, 0xCD,  // play / pause
  0x09, 0xB5,  // next track
  0x09, 0xB6,  // previous track
  0x81, 0x02, 0x75, 0x02, 0x95, 0x01, 0x81, 0x01,
  0xC0,
};
// clang-format on
static const uint8_t CC_VOLUME_UP = 1 << 0, CC_VOLUME_DOWN = 1 << 1, CC_PLAY_PAUSE = 1 << 3, CC_NEXT = 1 << 4, CC_PREVIOUS = 1 << 5;
static const uint8_t KEY_B = 0x05, KEY_F5 = 0x3E, KEY_PAGE_UP = 0x4B, KEY_PAGE_DOWN = 0x4E, KEY_RIGHT = 0x4F, KEY_LEFT = 0x50;

BLECharacteristic remoteKeyboard;
BLECharacteristic remoteConsumer;
bool remoteStarted = false;
volatile bool remoteConnected = false;
volatile bool remoteChanged = false;       // set from BLE callbacks; loop() redraws
volatile uint16_t remoteConnHandle = 0;
volatile bool remoteNameReady = false;
char remoteNameBuf[40];
char remoteAddrBuf[24];
unsigned long remoteConnectedAt = 0;
bool remoteNameRequested = false;
String remoteHostName;                     // name (or address) of the connected host
int remoteSlide = 1;
bool remoteShowStarted = false;            // first press in Slides sends F5, then B
String remoteLastAction;
bool remotePlaying = false;

// GAP Device Name (0x2A00) of the connected host, read over the existing connection.
int remoteNameReadCallback(uint16_t, const struct ble_gatt_error* error, struct ble_gatt_attr* attr, void*) {
  if (error && error->status == 0 && attr && attr->om) {
    uint16_t len = min((int)OS_MBUF_PKTLEN(attr->om), (int)sizeof(remoteNameBuf) - 1);
    if (os_mbuf_copydata(attr->om, 0, len, remoteNameBuf) == 0) {
      remoteNameBuf[len] = 0;
      remoteNameReady = true;
      remoteChanged = true;
    }
  }
  return 0;
}

void remoteStart() {
  if (remoteStarted) return;
  if (!BLE.begin("Ink Handheld")) {
    remoteLastAction = "Bluetooth did not start";
    return;
  }
  BLESecurity security = BLE.getSecurity();
  security.setIOCapability(BLEIOCapability::NoInputNoOutput);  // "Just Works" pairing
  security.setAuthenticationMode(true, false, true);           // bond, no MITM, Secure Connections

  BLEServer server = BLE.createServer();
  server.onConnect([](BLEServer&, const BLEConnInfo& conn) {
    remoteConnHandle = conn.getHandle();
    snprintf(remoteAddrBuf, sizeof(remoteAddrBuf), "%s", conn.getAddress().toString().c_str());
    remoteConnected = true;
    remoteChanged = true;
  });
  server.onDisconnect([](BLEServer&, const BLEConnInfo&, uint8_t) {
    remoteConnected = false;
    remoteChanged = true;
  });
  server.advertiseOnDisconnect(true);

  BLEHIDDevice hid(server);
  hid.manufacturer("Ink Handheld");
  hid.pnp(0x02, 0x303A, 0x8001, 0x0100);  // USB-IF vendor source, Espressif's vendor ID
  hid.hidInfo(0x00, 0x01);
  hid.reportMap(REMOTE_REPORT_MAP, sizeof(REMOTE_REPORT_MAP));
  hid.setBatteryLevel(batteryPercent);
  remoteKeyboard = hid.inputReport(1);
  remoteConsumer = hid.inputReport(2);
  server.start();

  BLEAdvertising adv = BLE.getAdvertising();
  adv.setAppearance(BLE_APPEARANCE_HID_KEYBOARD);
  adv.setScanResponse(true);
  adv.start();
  remoteStarted = true;
  remoteConnected = false;
  remoteNameRequested = false;
  remoteLastAction = "";
  Serial.printf("Remote: BLE on, internal heap free %u bytes (largest block %u)\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

void remoteStop() {
  if (!remoteStarted) return;
  BLE.end(false);  // keeps controller memory so the Remote can start again later
  remoteStarted = false;
  remoteConnected = false;
}

// Called from loop(): notices connects, reads the host's name once, remembers it.
void updateRemote() {
  if (!remoteStarted) return;
  if (remoteConnected && !remoteConnectedAt) {
    remoteConnectedAt = millis();
    remoteHostName = remoteAddrBuf;
  }
  if (!remoteConnected) {
    remoteConnectedAt = 0;
    remoteNameRequested = false;
  }
  // Ask for the name once the link has settled (pairing and encryption come first).
  if (remoteConnected && !remoteNameRequested && millis() - remoteConnectedAt > 2000) {
    remoteNameRequested = true;
    static const ble_uuid16_t deviceName = BLE_UUID16_INIT(0x2A00);
    ble_gattc_read_by_uuid(remoteConnHandle, 1, 0xFFFF, &deviceName.u, remoteNameReadCallback, nullptr);
  }
  if (remoteNameReady) {
    remoteNameReady = false;
    remoteHostName = remoteNameBuf;
  }
  if (remoteConnected && remoteHostName.length() && remoteHostName != remoteLastHost) {
    remoteLastHost = remoteHostName;
    saveSettings();
  }
  if (remoteChanged) {
    remoteChanged = false;
    render(false);
  }
}

void remoteKey(uint8_t key) {
  if (!remoteConnected) return;
  uint8_t report[8] = {0, 0, key, 0, 0, 0, 0, 0};
  remoteKeyboard.setValue(report, sizeof(report));
  remoteKeyboard.notify();
  delay(12);
  memset(report, 0, sizeof(report));
  remoteKeyboard.setValue(report, sizeof(report));
  remoteKeyboard.notify();
}

void remoteMedia(uint8_t bits) {
  if (!remoteConnected) return;
  uint8_t report = bits;
  remoteConsumer.setValue(&report, 1);
  remoteConsumer.notify();
  delay(12);
  report = 0;
  remoteConsumer.setValue(&report, 1);
  remoteConsumer.notify();
}

String remoteStatusText() {
  if (!remoteStarted) return "Bluetooth off";
  if (remoteConnected) return "Connected: " + remoteHostName;
  return "Pairing / waiting for a host";
}

static const char* const REMOTE_MENU[] = {"Slide clicker", "Music controls", "Forget paired hosts"};
static const int REMOTE_MENU_COUNT = 3;

void drawRemoteMenu() {
  drawHeader("REMOTE");
  ui.setCursor(TEXT_MARGIN_X, 54);
  ui.print(fitText(remoteStatusText(), 63));
  ui.setCursor(TEXT_MARGIN_X, 68);
  if (remoteConnected) ui.print("Address " + String(remoteAddrBuf));
  else if (remoteLastHost.length()) ui.print(fitText("Last host: " + remoteLastHost + " (reconnects by itself)", 63));
  else ui.print("Pair from Bluetooth settings: \"Ink Handheld\"");
  drawMenu(REMOTE_MENU, REMOTE_MENU_COUNT, selectedIndex, 86);
  drawFooter("Press: choose   Left: back (Bluetooth off)");
}

// Status line shared by the Slides and Music screens.
void drawRemoteStatus() {
  ui.setCursor(TEXT_MARGIN_X, 52);
  ui.print(fitText(remoteStatusText(), 63));
}

void drawRemoteSlides() {
  drawHeader("SLIDES");
  drawRemoteStatus();
  ui.setCursor((UI_W - 5 * 6) / 2, 70);
  ui.print("SLIDE");
  String n = String(remoteSlide);
  int size = n.length() > 2 ? 6 : 8;
  ui.setTextSize(size);
  ui.setCursor((UI_W - (int)n.length() * 6 * size) / 2, 86);
  ui.print(n);
  ui.setTextSize(1);
  String hint = remoteConnected ? (remoteShowStarted ? "Press: black screen (B)" : "Press: start the show (F5)") : String("Waiting for the host to connect");
  ui.setCursor((UI_W - (int)hint.length() * 6) / 2, 166);
  ui.print(hint);
  if (remoteLastAction.length()) {
    ui.setCursor((UI_W - (int)remoteLastAction.length() * 6) / 2, 184);
    ui.print(remoteLastAction);
  }
  drawFooter("Right/Down: next   Left/Up: previous   Hold 1 s: exit");
}

void drawRemoteMusic() {
  drawHeader("MUSIC");
  drawRemoteStatus();
  // Play or pause symbol, as the host last heard it (a guess: the host may differ).
  int cx = UI_W / 2, cy = 112;
  if (remotePlaying) {
    ui.fillRect(cx - 20, cy - 26, 14, 52, GxEPD_BLACK);
    ui.fillRect(cx + 6, cy - 26, 14, 52, GxEPD_BLACK);
  } else {
    ui.fillTriangle(cx - 20, cy - 28, cx - 20, cy + 28, cx + 26, cy, GxEPD_BLACK);
  }
  ui.setCursor(cx - 120, cy - 4);
  ui.print("< PREV");
  ui.setCursor(cx + 84, cy - 4);
  ui.print("NEXT >");
  ui.setCursor(cx - 21, 64);
  ui.print("VOL +");
  ui.setCursor(cx - 21, 150);
  ui.print("VOL -");
  if (remoteLastAction.length()) {
    ui.setTextSize(2);
    ui.setCursor((UI_W - (int)remoteLastAction.length() * 12) / 2, 174);
    ui.print(remoteLastAction);
    ui.setTextSize(1);
  }
  drawFooter("Press: play/pause  L/R: track  U/D: volume  Hold 1 s: exit");
}

void handleRemoteInput(InputEvent ev) {
  if (currentScreen == SCREEN_REMOTE) {
    if (ev == INPUT_LEFT) {
      remoteStop();
      goTools(TOOL_REMOTE);
    } else if (ev == INPUT_UP) selectedIndex = (selectedIndex - 1 + REMOTE_MENU_COUNT) % REMOTE_MENU_COUNT;
    else if (ev == INPUT_DOWN) selectedIndex = (selectedIndex + 1) % REMOTE_MENU_COUNT;
    else if (ev == INPUT_SELECT || ev == INPUT_MEDIUM_PRESS) {
      if (selectedIndex == 0) {
        remoteSlide = 1;
        remoteShowStarted = false;
        remoteLastAction = "";
        currentScreen = SCREEN_REMOTE_SLIDES;
      } else if (selectedIndex == 1) {
        remoteLastAction = "";
        currentScreen = SCREEN_REMOTE_MUSIC;
      } else if (remoteStarted) {
        BLE.getSecurity().deleteAllBonds();
        remoteLastHost = "";
        saveSettings();
        remoteStop();
        remoteStart();
        remoteLastAction = "Paired hosts forgotten";
      }
    }
    return;
  }
  // Slides and Music: every direction and the press go to the host; a medium press
  // (held about a second, then released) leaves.
  if (ev == INPUT_MEDIUM_PRESS) {
    currentScreen = SCREEN_REMOTE;
    selectedIndex = 0;
    return;
  }
  if (!remoteConnected) {
    remoteLastAction = "Not connected";
    return;
  }
  if (currentScreen == SCREEN_REMOTE_SLIDES) {
    if (ev == INPUT_RIGHT || ev == INPUT_DOWN) {
      remoteKey(ev == INPUT_RIGHT ? KEY_RIGHT : KEY_PAGE_DOWN);
      remoteSlide++;
      remoteLastAction = "";
    } else if (ev == INPUT_LEFT || ev == INPUT_UP) {
      remoteKey(ev == INPUT_LEFT ? KEY_LEFT : KEY_PAGE_UP);
      remoteSlide = max(1, remoteSlide - 1);
      remoteLastAction = "";
    } else if (ev == INPUT_SELECT) {
      remoteKey(remoteShowStarted ? KEY_B : KEY_F5);
      remoteLastAction = remoteShowStarted ? "Sent B (black screen)" : "Sent F5 (start)";
      remoteShowStarted = true;
    }
  } else if (currentScreen == SCREEN_REMOTE_MUSIC) {
    if (ev == INPUT_SELECT) { remoteMedia(CC_PLAY_PAUSE); remotePlaying = !remotePlaying; remoteLastAction = remotePlaying ? "PLAY" : "PAUSE"; }
    else if (ev == INPUT_RIGHT) { remoteMedia(CC_NEXT); remoteLastAction = "NEXT TRACK"; }
    else if (ev == INPUT_LEFT) { remoteMedia(CC_PREVIOUS); remoteLastAction = "PREVIOUS TRACK"; }
    else if (ev == INPUT_UP) { remoteMedia(CC_VOLUME_UP); remoteLastAction = "VOLUME +"; }
    else if (ev == INPUT_DOWN) { remoteMedia(CC_VOLUME_DOWN); remoteLastAction = "VOLUME -"; }
  }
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
  syncServer.on("/", HTTP_GET, []() {
    syncServer.send_P(200, "text/html", SYNC_HTML);
  });

  syncServer.on("/api/status", HTTP_GET, []() {
    loadGoals();
    scanBooks();
    scanPhotos();
    updateBattery(true);
    String json = "{\"storage\":\"" + jsonEscape(storageSummary()) +
                  "\",\"battery\":" + String(batteryPercent) +
                  ",\"books\":" + String(bookCount) +
                  ",\"photos\":" + String(photoCount) +
                  ",\"goals\":" + String(goalCount) + "}";
    syncServer.send(200, "application/json", json);
  });

  syncServer.on("/api/time", HTTP_POST, []() {
    String body = syncServer.arg("plain");
    long long epoch = 0;
    int offset = 0;
    if (sscanf(body.c_str(), "%lld,%d", &epoch, &offset) == 2 && epoch > 1700000000LL) {
      struct timeval tv;
      tv.tv_sec = (time_t)epoch;
      tv.tv_usec = 0;
      int64_t before = clockUs();
      settimeofday(&tv, nullptr);
      timerClockShifted(clockUs() - before);
      if (offset != timezoneOffsetMinutes) {
        timezoneOffsetMinutes = offset;
        saveSettings();
      }
      statusRefreshRequested = true;
    }
    syncServer.send(200, "text/plain", "OK");
  });

  syncServer.on("/api/goals", HTTP_GET, []() {
    syncServer.send(200, "text/plain", readTextFile(PATH_TODAY, 6000));
  });

  syncServer.on("/api/goals", HTTP_POST, []() {
    String body = syncServer.arg("plain");
    if (body.length() > 6000) {
      syncServer.send(413, "text/plain", "List too large");
      return;
    }
    bool ok = writeTextFile(PATH_TODAY, body);
    loadGoals();
    syncServer.send(ok ? 200 : 500, "text/plain", ok ? "OK" : "Save failed");
  });

  syncServer.on("/api/notify", HTTP_POST, []() {
    String body = syncServer.arg("plain");
    body.trim();
    if (body.length() > 120) body = body.substring(0, 120);
    if (body.length()) appendNotification(body);
    syncServer.send(200, "text/plain", "OK");
  });

  syncServer.on("/api/books", HTTP_GET, []() {
    scanBooks();
    String json = "[";
    for (int i = 0; i < bookCount; i++) {
      if (i) json += ',';
      json += "\"";
      json += jsonEscape(bookNames[i]);
      json += "\"";
    }
    json += "]";
    syncServer.send(200, "application/json", json);
  });

  syncServer.on("/api/photos", HTTP_GET, []() {
    scanPhotos();
    String json = "[";
    for (int i = 0; i < photoCount; i++) {
      if (i) json += ',';
      json += "\"";
      json += jsonEscape(photoNames[i]);
      json += "\"";
    }
    json += "]";
    syncServer.send(200, "application/json", json);
  });

  syncServer.on("/photo", HTTP_GET, []() {
    String name = syncServer.arg("name");
    if (!name.length() || name.indexOf('/') >= 0 || name.indexOf('\\') >= 0 || name.indexOf("..") >= 0) {
      syncServer.send(400, "text/plain", "Invalid photo name");
      return;
    }
    String lower = name;
    lower.toLowerCase();
    if (!lower.endsWith(".jpg") && !lower.endsWith(".jpeg")) {
      syncServer.send(400, "text/plain", "JPEG photos only");
      return;
    }
    File f = storageFS->open(String(DIR_PHOTOS "/") + name, FILE_READ);
    if (!f) {
      syncServer.send(404, "text/plain", "Photo not found");
      return;
    }
    syncServer.sendHeader("Content-Disposition", String("inline; filename=\"") + name + "\"");
    syncServer.streamFile(f, "image/jpeg");
    f.close();
  });

  syncServer.on("/api/scans", HTTP_GET, []() {
    String json = "[";
    File dir = storageFS->open(DIR_SCANS);
    bool first = true;
    if (dir && dir.isDirectory()) {
      for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
        String name = f.name();
        int slash = name.lastIndexOf('/');
        if (slash >= 0) name = name.substring(slash + 1);
        if (!f.isDirectory() && !name.startsWith(".")) {
          json += (first ? "\"" : ",\"") + jsonEscape(name) + "\"";
          first = false;
        }
        f.close();
      }
    }
    json += "]";
    syncServer.send(200, "application/json", json);
  });

  syncServer.on("/scan", HTTP_GET, []() {
    String name = syncServer.arg("name");
    String lower = name;
    lower.toLowerCase();
    if (!name.length() || name.indexOf('/') >= 0 || name.indexOf('\\') >= 0 || name.indexOf("..") >= 0 ||
        !(lower.endsWith(".pdf") || lower.endsWith(".bmp"))) {
      syncServer.send(400, "text/plain", "Invalid scan name");
      return;
    }
    File f = storageFS->open(String(DIR_SCANS "/") + name, FILE_READ);
    if (!f) {
      syncServer.send(404, "text/plain", "Scan not found");
      return;
    }
    syncServer.sendHeader("Content-Disposition", String("attachment; filename=\"") + name + "\"");
    syncServer.streamFile(f, lower.endsWith(".pdf") ? "application/pdf" : "image/bmp");
    f.close();
  });

  syncServer.on("/api/exit", HTTP_POST, []() {
    syncServer.send(200, "text/plain", "OK");
    syncExitRequested = true;
  });

  syncServer.on(
    "/upload",
    HTTP_POST,
    []() {
      if (uploadFile) uploadFile.close();
      scanBooks();
      syncServer.sendHeader("Location", "/");
      syncServer.send(303);
    },
    []() {
      HTTPUpload& up = syncServer.upload();
      if (up.status == UPLOAD_FILE_START) {
        String filename = up.filename;
        filename.replace("/", "_");
        filename.replace("\\", "_");
        if (!filename.length()) filename = "book.txt";
        String path = DIR_BOOKS "/" + filename;
        uploadFile = storageFS->open(path, FILE_WRITE);
      } else if (up.status == UPLOAD_FILE_WRITE) {
        if (uploadFile && uploadFile.write(up.buf, up.currentSize) != up.currentSize) {
          // Storage full or card error: drop the partial book.
          String path = String(DIR_BOOKS "/") + uploadFile.name();
          uploadFile.close();
          storageFS->remove(path);
          storageFault = true;
        }
      } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
        if (uploadFile) uploadFile.close();
      }
    }
  );

  // Captive portal style redirect for unknown URLs while connected to the device AP.
  syncServer.onNotFound([]() {
    syncServer.sendHeader("Location", String("http://") + WiFi.softAPIP().toString(), true);
    syncServer.send(302, "text/plain", "");
  });
}

void startSyncMode() {
  if (syncModeActive) return;
  stopCamera();

  uint64_t chip = ESP.getEfuseMac();
  char id[7];
  snprintf(id, sizeof(id), "%06llX", (unsigned long long)(chip & 0xFFFFFF));
  syncSSID = "INK-" + String(id);

  WiFi.mode(WIFI_AP);
  WiFi.softAP(syncSSID.c_str(), SYNC_PASSWORD);
  delay(100);

  IPAddress ip = WiFi.softAPIP();
  dnsServer.start(53, "*", ip);
  syncServer.begin();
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
  syncServer.stop();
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
