#include <WiFi.h>
#include <WebServer.h>
#include <Wire.h>
#include <Preferences.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <driver/i2s.h>
#include <math.h>

Preferences prefs;

// --- WIFI AP ---
const char* ap_ssid = "Robot_Control";
const char* ap_pass = "12345678";
WebServer server(80);

// --- MOTORS (TB6612FNG) ---
const int PWMA = 14, AIN1 = 26, AIN2 = 13; // Left Motor
const int PWMB = 16, BIN1 = 17, BIN2 = 23; // Right Motor
int leftSpeed = 145;    // Saved Left Motor PWM (60 - 255)
int rightSpeed = 155;   // Saved Right Motor PWM (60 - 255)
int speakerVolume = 85; // Saved Music, Voice & Horn Volume (0 - 100)
bool isMoving = false;
bool isMovingForward = false;
bool followMode = false;
bool spinMode = false;
bool danceMode = false;
volatile bool hornActive = false;
char lastMoveDir = 'S';
int lastFollowDir = 0;

// --- BEAT DANCE STATE ---
unsigned long lastBeatTime = 0;
unsigned long danceMoveEnd = 0;
int danceStep = 0;
float avgBeatEnergy = 1800.0f;

// --- ULTRASONIC (HC-SR04) ---
const int TRIG_PIN = 18;
const int ECHO_PIN = 34; // Input-only pin
long currentDistCm = 100;
unsigned long lastDistCheck = 0;

// --- OLED (SSD1306 - FULL SCREEN EXPRESSIVE MOUTH, NO EYES) ---
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
String robotState = "idle"; // "idle", "listen", "talk", "move"
unsigned long lastAnimTime = 0;
uint32_t animTick = 0;

// --- AUDIO RING BUFFER (22,050 HZ 16-BIT MONO = ~1.5 SEC BUFFER) ---
#define AUDIO_SAMPLE_RATE 22050
#define MUSIC_RING_SIZE 32768
int16_t musicRing[MUSIC_RING_SIZE];
volatile uint32_t ringHead = 0;
volatile uint32_t ringTail = 0;
volatile bool clearRingReq = false;
volatile int musicPeak = 0;
volatile int rawMusicPeak = 0; // Pre-volume peak so beat detection works at any volume
uint8_t pcmDecodeBuf[8192];

uint32_t ringCount() {
  return ringHead - ringTail;
}

uint32_t ringFree() {
  return MUSIC_RING_SIZE - ringCount();
}

int decodeBase64(const String& in, uint8_t* out, int maxOut) {
  int val = 0, valb = -8, outLen = 0;
  for (size_t i = 0; i < in.length(); i++) {
    char c = in[i];
    int d = -1;
    if (c >= 'A' && c <= 'Z') d = c - 'A';
    else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
    else if (c >= '0' && c <= '9') d = c - '0' + 52;
    else if (c == '+') d = 62;
    else if (c == '/') d = 63;
    else if (c == '=') break;
    else continue;

    val = (val << 6) + d;
    valb += 6;
    if (valb >= 0) {
      if (outLen < maxOut) out[outLen++] = (uint8_t)((val >> valb) & 0xFF);
      valb -= 8;
    }
  }
  return outLen;
}

// --- I2S MICROPHONE (INMP441 - I2S_NUM_0) ---
#define MIC_SCK 32
#define MIC_WS  25
#define MIC_SD  33

// --- I2S SPEAKER (MAX98357A - I2S_NUM_1) ---
#define SPK_BCLK 27
#define SPK_LRC  4
#define SPK_DIN  19

// --- DARK MODE WEB DASHBOARD (STORED IN FLASH) ---
const char INDEX_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0, maximum-scale=1.0, user-scalable=no">
<title>Harry AI Robot</title>
<style>
  :root {
    --bg: #0b0f17;
    --card: #131926;
    --border: #1e293b;
    --text: #f1f5f9;
    --muted: #94a3b8;
    --accent: #38bdf8;
    --accent-glow: rgba(56, 189, 248, 0.25);
    --purple: #a855f7;
    --pink: #ec4899;
    --blue: #3b82f6;
    --danger: #ef4444;
    --warn: #f59e0b;
    --ok: #10b981;
  }
  * {
    box-sizing: border-box;
    margin: 0;
    padding: 0;
    user-select: none;
    -webkit-user-select: none;
    touch-action: manipulation;
  }
  body {
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif;
    background: var(--bg);
    color: var(--text);
    display: flex;
    justify-content: center;
    padding: 14px;
    min-height: 100vh;
  }
  .app {
    width: 100%;
    max-width: 420px;
    display: flex;
    flex-direction: column;
    gap: 12px;
  }
  header {
    display: flex;
    align-items: center;
    justify-content: space-between;
    background: var(--card);
    border: 1px solid var(--border);
    border-radius: 16px;
    padding: 12px 16px;
  }
  header h1 {
    font-size: 1.12rem;
    font-weight: 700;
    letter-spacing: 0.4px;
    color: var(--accent);
  }
  .status-pill {
    display: flex;
    align-items: center;
    gap: 6px;
    font-size: 0.74rem;
    font-weight: 600;
    color: var(--muted);
    background: #0b0f17;
    padding: 5px 10px;
    border-radius: 999px;
    border: 1px solid var(--border);
  }
  .dot {
    width: 8px;
    height: 8px;
    border-radius: 50%;
    background: var(--ok);
    box-shadow: 0 0 8px var(--ok);
  }
  .dot.offline {
    background: var(--danger);
    box-shadow: 0 0 8px var(--danger);
  }
  .card {
    background: var(--card);
    border: 1px solid var(--border);
    border-radius: 16px;
    padding: 14px 16px;
  }
  .dist-header {
    display: flex;
    justify-content: space-between;
    align-items: baseline;
    margin-bottom: 8px;
  }
  .label {
    font-size: 0.78rem;
    text-transform: uppercase;
    letter-spacing: 0.8px;
    color: var(--muted);
    font-weight: 600;
  }
  .dist-val {
    font-size: 1.55rem;
    font-weight: 800;
    font-variant-numeric: tabular-nums;
    color: var(--ok);
  }
  .bar-track {
    width: 100%;
    height: 9px;
    background: #0b0f17;
    border-radius: 999px;
    overflow: hidden;
    border: 1px solid var(--border);
  }
  .bar-fill {
    height: 100%;
    width: 100%;
    background: var(--ok);
    transition: width 0.2s ease, background 0.2s ease;
  }
  .dpad {
    display: grid;
    grid-template-columns: repeat(3, 1fr);
    gap: 10px;
  }
  .btn {
    background: #1b2436;
    color: var(--text);
    border: 1px solid #2b3954;
    border-radius: 14px;
    height: 60px;
    font-size: 1.3rem;
    font-weight: 700;
    cursor: pointer;
    display: flex;
    align-items: center;
    justify-content: center;
    transition: transform 0.06s ease, background 0.12s ease, border-color 0.12s ease;
  }
  .btn:active, .btn.active {
    transform: scale(0.95);
    background: var(--accent);
    color: #06101d;
    border-color: var(--accent);
    box-shadow: 0 0 16px var(--accent-glow);
  }
  .btn-stop {
    background: rgba(239, 68, 68, 0.15);
    border-color: rgba(239, 68, 68, 0.5);
    color: #fca5a5;
    font-size: 0.92rem;
    letter-spacing: 1px;
  }
  .btn-stop:active, .btn-stop.active {
    background: var(--danger);
    color: #fff;
    border-color: var(--danger);
  }
  .action-grid {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 10px;
    margin-top: 12px;
  }
  .btn-action {
    height: 48px;
    font-size: 0.82rem;
    letter-spacing: 0.4px;
    padding: 0 8px;
    gap: 6px;
    text-align: center;
  }
  .btn-follow {
    background: rgba(16, 185, 129, 0.12);
    border: 1px solid rgba(16, 185, 129, 0.45);
    color: #6ee7b7;
  }
  .btn-follow.on {
    background: var(--ok);
    border-color: var(--ok);
    color: #051b14;
    box-shadow: 0 0 14px rgba(16, 185, 129, 0.35);
  }
  .btn-spin {
    background: rgba(168, 85, 247, 0.14);
    border: 1px solid rgba(168, 85, 247, 0.45);
    color: #d8b4fe;
  }
  .btn-spin.on {
    background: var(--purple);
    border-color: var(--purple);
    color: #ffffff;
    box-shadow: 0 0 14px rgba(168, 85, 247, 0.4);
  }
  .btn-dance {
    background: rgba(236, 72, 153, 0.14);
    border: 1px solid rgba(236, 72, 153, 0.48);
    color: #f9a8d4;
  }
  .btn-dance.on {
    background: var(--pink);
    border-color: var(--pink);
    color: #ffffff;
    box-shadow: 0 0 16px rgba(236, 72, 153, 0.45);
  }
  .btn-horn {
    background: rgba(245, 158, 11, 0.14);
    border: 1px solid rgba(245, 158, 11, 0.45);
    color: #fcd34d;
  }
  .btn-horn:active {
    background: var(--warn);
    color: #0b0f17;
    border-color: var(--warn);
  }
  .music-header {
    display: flex;
    justify-content: space-between;
    align-items: center;
    margin-bottom: 10px;
  }
  .track-name {
    font-size: 0.84rem;
    font-weight: 600;
    color: var(--text);
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
    margin-bottom: 10px;
  }
  .music-controls {
    display: grid;
    grid-template-columns: 1.4fr 1fr 0.8fr;
    gap: 8px;
    margin-bottom: 10px;
  }
  .btn-music {
    height: 44px;
    font-size: 0.8rem;
    border-radius: 12px;
  }
  .btn-pick {
    background: rgba(59, 130, 246, 0.16);
    border: 1px solid rgba(59, 130, 246, 0.5);
    color: #93c5fd;
  }
  .btn-play {
    background: rgba(56, 189, 248, 0.16);
    border: 1px solid rgba(56, 189, 248, 0.5);
    color: var(--accent);
  }
  .btn-play.playing {
    background: var(--accent);
    color: #06101d;
    border-color: var(--accent);
  }
  .btn-mstop {
    background: rgba(239, 68, 68, 0.14);
    border: 1px solid rgba(239, 68, 68, 0.45);
    color: #fca5a5;
  }
  .prog-track {
    width: 100%;
    height: 6px;
    background: #0b0f17;
    border-radius: 999px;
    overflow: hidden;
    border: 1px solid var(--border);
  }
  .prog-fill {
    height: 100%;
    width: 0%;
    background: var(--blue);
    transition: width 0.2s linear;
  }
  .slider-group {
    display: flex;
    flex-direction: column;
    gap: 14px;
  }
  .slider-row {
    display: flex;
    flex-direction: column;
    gap: 6px;
  }
  .slider-top {
    display: flex;
    justify-content: space-between;
    align-items: center;
  }
  .slider-val {
    font-size: 0.9rem;
    font-weight: 700;
    color: var(--accent);
    font-variant-numeric: tabular-nums;
  }
  input[type="range"] {
    -webkit-appearance: none;
    width: 100%;
    height: 8px;
    background: #0b0f17;
    border-radius: 999px;
    border: 1px solid var(--border);
    outline: none;
  }
  input[type="range"]::-webkit-slider-thumb {
    -webkit-appearance: none;
    width: 22px;
    height: 22px;
    border-radius: 50%;
    background: var(--accent);
    cursor: pointer;
    box-shadow: 0 0 10px var(--accent-glow);
  }
  .hint {
    text-align: center;
    font-size: 0.72rem;
    color: var(--muted);
  }
</style>
</head>
<body>
  <div class="app">
    <header>
      <h1>HARRY AI ROBOT</h1>
      <div class="status-pill">
        <span id="connDot" class="dot"></span>
        <span id="connText">ONLINE</span>
      </div>
    </header>

    <div class="card">
      <div class="dist-header">
        <span class="label" id="distLabel">Obstacle Distance</span>
        <span id="distVal" class="dist-val">-- cm</span>
      </div>
      <div class="bar-track">
        <div id="distBar" class="bar-fill"></div>
      </div>
    </div>

    <div class="card">
      <div class="dpad">
        <div></div>
        <button class="btn" id="btnF" data-dir="F">&#9650;</button>
        <div></div>
        <button class="btn" id="btnL" data-dir="L">&#9664;</button>
        <button class="btn btn-stop" id="btnS" data-dir="S">STOP</button>
        <button class="btn" id="btnR" data-dir="R">&#9654;</button>
        <div></div>
        <button class="btn" id="btnB" data-dir="B">&#9660;</button>
        <div></div>
      </div>
      <div class="action-grid">
        <button class="btn btn-action btn-follow" id="btnFollow">FOLLOW ME</button>
        <button class="btn btn-action btn-spin" id="btnSpin">&#8635; SPIN</button>
        <button class="btn btn-action btn-dance" id="btnDance">&#128131; BEAT DANCE</button>
        <button class="btn btn-action btn-horn" id="btnHorn">&#128266; CAR HORN</button>
      </div>
    </div>

    <div class="card">
      <div class="music-header">
        <span class="label">&#127925; Wi-Fi Music Streamer</span>
        <span id="musicStatus" class="label" style="color:var(--accent);">IDLE</span>
      </div>
      <div id="trackName" class="track-name">No song selected</div>
      <input type="file" id="audioFile" accept="audio/*" style="display:none;">
      <div class="music-controls">
        <button class="btn btn-music btn-pick" id="btnPick">PICK SONG</button>
        <button class="btn btn-music btn-play" id="btnPlayPause" disabled>PLAY</button>
        <button class="btn btn-music btn-mstop" id="btnMusicStop" disabled>STOP</button>
      </div>
      <div class="prog-track">
        <div id="musicProg" class="prog-fill"></div>
      </div>
    </div>

    <div class="card slider-group">
      <div class="slider-row">
        <div class="slider-top">
          <span class="label">Left Motor Power</span>
          <span id="speedLText" class="slider-val">145 / 255</span>
        </div>
        <input type="range" id="speedLSlider" min="60" max="255" value="145">
      </div>

      <div class="slider-row">
        <div class="slider-top">
          <span class="label">Right Motor Power</span>
          <span id="speedRText" class="slider-val">155 / 255</span>
        </div>
        <input type="range" id="speedRSlider" min="60" max="255" value="155">
      </div>

      <div class="slider-row">
        <div class="slider-top">
          <span class="label">Speaker Volume</span>
          <span id="volText" class="slider-val">85%</span>
        </div>
        <input type="range" id="volSlider" min="0" max="100" value="85">
      </div>
    </div>

    <div class="hint">Pick a song and toggle Beat Dance so Harry grooves to the music</div>
  </div>

<script>
  let activeDir = "S";
  let isFollowing = false;
  let isSpinning = false;
  let isDancing = false;

  function sendCmd(url) {
    return fetch(url, { cache: "no-store" }).catch(() => {});
  }

  function updateFollowUI(state) {
    isFollowing = state;
    const btn = document.getElementById("btnFollow");
    const lbl = document.getElementById("distLabel");
    if (isFollowing) {
      updateSpinUI(false);
      updateDanceUI(false);
      btn.classList.add("on");
      btn.textContent = "FOLLOWING";
      lbl.textContent = "Follow Target (15 cm)";
    } else {
      btn.classList.remove("on");
      btn.textContent = "FOLLOW ME";
      lbl.textContent = "Obstacle Distance";
    }
  }

  function updateSpinUI(state) {
    isSpinning = state;
    const btn = document.getElementById("btnSpin");
    if (isSpinning) {
      updateDanceUI(false);
      btn.classList.add("on");
      btn.innerHTML = "&#8635; SPINNING";
    } else {
      btn.classList.remove("on");
      btn.innerHTML = "&#8635; SPIN";
    }
  }

  function updateDanceUI(state) {
    isDancing = state;
    const btn = document.getElementById("btnDance");
    if (isDancing) {
      btn.classList.add("on");
      btn.innerHTML = "&#128131; DANCING";
    } else {
      btn.classList.remove("on");
      btn.innerHTML = "&#128131; BEAT DANCE";
    }
  }

  function setDrive(dir) {
    if (isFollowing) updateFollowUI(false);
    if (isSpinning) updateSpinUI(false);
    if (isDancing) updateDanceUI(false);
    if (activeDir === dir && dir !== "S") return;
    activeDir = dir;
    document.querySelectorAll(".dpad .btn").forEach(b => b.classList.remove("active"));
    const el = document.getElementById("btn" + dir);
    if (el && dir !== "S") el.classList.add("active");
    sendCmd("/move?dir=" + dir);
  }

  document.querySelectorAll(".dpad .btn").forEach(btn => {
    const dir = btn.dataset.dir;
    btn.addEventListener("pointerdown", e => {
      e.preventDefault();
      setDrive(dir);
    });
    if (dir !== "S") {
      ["pointerup", "pointerleave", "pointercancel"].forEach(evt => {
        btn.addEventListener(evt, e => {
          e.preventDefault();
          if (activeDir === dir) setDrive("S");
        });
      });
    }
  });

  document.getElementById("btnFollow").addEventListener("pointerdown", e => {
    e.preventDefault();
    const nextState = !isFollowing;
    updateFollowUI(nextState);
    sendCmd("/follow?en=" + (nextState ? "1" : "0"));
  });

  document.getElementById("btnSpin").addEventListener("pointerdown", e => {
    e.preventDefault();
    const nextState = !isSpinning;
    if (nextState) {
      updateFollowUI(false);
      updateDanceUI(false);
      activeDir = "S";
      document.querySelectorAll(".dpad .btn").forEach(b => b.classList.remove("active"));
    }
    updateSpinUI(nextState);
    sendCmd("/spin?en=" + (nextState ? "1" : "0"));
  });

  document.getElementById("btnDance").addEventListener("pointerdown", e => {
    e.preventDefault();
    const nextState = !isDancing;
    if (nextState) {
      updateFollowUI(false);
      updateSpinUI(false);
      activeDir = "S";
      document.querySelectorAll(".dpad .btn").forEach(b => b.classList.remove("active"));
    }
    updateDanceUI(nextState);
    sendCmd("/dance?en=" + (nextState ? "1" : "0"));
  });

  document.getElementById("btnHorn").addEventListener("pointerdown", e => {
    e.preventDefault();
    sendCmd("/horn");
  });

  // --- BROWSER-TO-ESP32 BASE64 PCM MUSIC STREAMER (22,050 HZ) ---
  let songPcm16 = null;
  let songCursor = 0;
  let isStreaming = false;
  let streamToken = 0;

  const audioFileInput = document.getElementById("audioFile");
  const btnPick = document.getElementById("btnPick");
  const btnPlayPause = document.getElementById("btnPlayPause");
  const btnMusicStop = document.getElementById("btnMusicStop");
  const trackNameEl = document.getElementById("trackName");
  const musicStatusEl = document.getElementById("musicStatus");
  const musicProgEl = document.getElementById("musicProg");

  function int16ToBase64(int16Arr) {
    const bytes = new Uint8Array(int16Arr.buffer, int16Arr.byteOffset, int16Arr.byteLength);
    let binary = "";
    for (let i = 0; i < bytes.length; i++) {
      binary += String.fromCharCode(bytes[i]);
    }
    return btoa(binary);
  }

  btnPick.addEventListener("click", () => audioFileInput.click());

  audioFileInput.addEventListener("change", async e => {
    const file = e.target.files[0];
    if (!file) return;

    stopMusicStream(false);
    trackNameEl.textContent = "Decoding: " + file.name + "...";
    musicStatusEl.textContent = "LOADING";
    btnPlayPause.disabled = true;
    btnMusicStop.disabled = true;

    try {
      const arrayBuf = await file.arrayBuffer();
      const AudioCtx = window.AudioContext || window.webkitAudioContext;
      const tempCtx = new AudioCtx();
      const decoded = await tempCtx.decodeAudioData(arrayBuf);
      await tempCtx.close();

      // Resample to 22,050 Hz Mono
      const targetRate = 22050;
      const targetLen = Math.ceil(decoded.duration * targetRate);
      const offline = new OfflineAudioContext(1, targetLen, targetRate);
      const src = offline.createBufferSource();
      src.buffer = decoded;
      src.connect(offline.destination);
      src.start(0);
      const rendered = await offline.startRendering();
      const floatData = rendered.getChannelData(0);

      songPcm16 = new Int16Array(floatData.length);
      for (let i = 0; i < floatData.length; i++) {
        let s = Math.max(-1, Math.min(1, floatData[i]));
        songPcm16[i] = Math.round(s * 32767);
      }

      songCursor = 0;
      musicProgEl.style.width = "0%";
      trackNameEl.textContent = file.name;
      btnPlayPause.disabled = false;
      btnMusicStop.disabled = false;
      startMusicStream();
    } catch (err) {
      trackNameEl.textContent = "Unsupported audio file";
      musicStatusEl.textContent = "ERROR";
    }
  });

  function startMusicStream() {
    if (!songPcm16) return;
    if (songCursor >= songPcm16.length) songCursor = 0;
    isStreaming = true;
    streamToken++;
    btnPlayPause.textContent = "PAUSE";
    btnPlayPause.classList.add("playing");
    musicStatusEl.textContent = "STREAMING";
    runStreamLoop(streamToken);
  }

  function pauseMusicStream() {
    isStreaming = false;
    streamToken++;
    btnPlayPause.textContent = "PLAY";
    btnPlayPause.classList.remove("playing");
    musicStatusEl.textContent = "PAUSED";
    sendCmd("/music/stop");
  }

  function stopMusicStream(resetUi = true) {
    isStreaming = false;
    streamToken++;
    songCursor = 0;
    musicProgEl.style.width = "0%";
    if (resetUi) {
      btnPlayPause.textContent = "PLAY";
      btnPlayPause.classList.remove("playing");
      musicStatusEl.textContent = "STOPPED";
    }
    sendCmd("/music/stop");
  }

  btnPlayPause.addEventListener("click", () => {
    if (isStreaming) pauseMusicStream();
    else startMusicStream();
  });

  btnMusicStop.addEventListener("click", () => stopMusicStream(true));

  async function runStreamLoop(token) {
    const CHUNK_SAMPLES = 3072; // 6,144 bytes -> 8,192 Base64 chars (~139 ms audio)
    while (isStreaming && token === streamToken && songPcm16) {
      if (songCursor >= songPcm16.length) {
        isStreaming = false;
        songCursor = 0;
        btnPlayPause.textContent = "PLAY";
        btnPlayPause.classList.remove("playing");
        musicStatusEl.textContent = "FINISHED";
        musicProgEl.style.width = "100%";
        break;
      }

      const end = Math.min(songCursor + CHUNK_SAMPLES, songPcm16.length);
      const slice = songPcm16.slice(songCursor, end);
      const b64 = int16ToBase64(slice);

      try {
        const res = await fetch("/pcm", {
          method: "POST",
          headers: { "Content-Type": "text/plain" },
          body: b64,
          cache: "no-store"
        });
        const queued = parseInt(await res.text(), 10);
        songCursor = end;
        const pct = ((songCursor / songPcm16.length) * 100).toFixed(1);
        musicProgEl.style.width = pct + "%";

        if (!isNaN(queued) && queued > 22050) {
          await new Promise(r => setTimeout(r, 110));
        } else {
          await new Promise(r => setTimeout(r, 15));
        }
      } catch (_) {
        await new Promise(r => setTimeout(r, 150));
      }
    }
  }

  // Sliders
  const speedLSlider = document.getElementById("speedLSlider");
  const speedLText = document.getElementById("speedLText");
  speedLSlider.addEventListener("input", () => {
    speedLText.textContent = speedLSlider.value + " / 255";
  });
  speedLSlider.addEventListener("change", () => {
    sendCmd("/speedL?v=" + speedLSlider.value);
  });

  const speedRSlider = document.getElementById("speedRSlider");
  const speedRText = document.getElementById("speedRText");
  speedRSlider.addEventListener("input", () => {
    speedRText.textContent = speedRSlider.value + " / 255";
  });
  speedRSlider.addEventListener("change", () => {
    sendCmd("/speedR?v=" + speedRSlider.value);
  });

  const volSlider = document.getElementById("volSlider");
  const volText = document.getElementById("volText");
  volSlider.addEventListener("input", () => {
    volText.textContent = volSlider.value + "%";
  });
  volSlider.addEventListener("change", () => {
    sendCmd("/volume?v=" + volSlider.value);
  });

  const keyMap = {
    ArrowUp: "F", w: "F", W: "F",
    ArrowDown: "B", s: "B", S: "B",
    ArrowLeft: "L", a: "L", A: "L",
    ArrowRight: "R", d: "R", D: "R",
    " ": "S"
  };
  window.addEventListener("keydown", e => {
    if (e.repeat) return;
    if (keyMap[e.key]) setDrive(keyMap[e.key]);
  });
  window.addEventListener("keyup", e => {
    if (keyMap[e.key] && keyMap[e.key] !== "S") setDrive("S");
  });

  fetch("/status", { cache: "no-store" }).then(r => r.json()).then(d => {
    speedLSlider.value = d.speedL;
    speedLText.textContent = d.speedL + " / 255";
    speedRSlider.value = d.speedR;
    speedRText.textContent = d.speedR + " / 255";
    volSlider.value = d.volume;
    volText.textContent = d.volume + "%";
    updateFollowUI(Boolean(d.follow));
    updateSpinUI(Boolean(d.spin));
    updateDanceUI(Boolean(d.dance));
  }).catch(() => {});

  async function pollDistance() {
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), 900);
    try {
      const r = await fetch("/distance", { cache: "no-store", signal: controller.signal });
      const txt = await r.text();
      clearTimeout(timer);

      document.getElementById("connDot").classList.remove("offline");
      document.getElementById("connText").textContent = "ONLINE";

      const cm = parseInt(txt, 10);
      const valEl = document.getElementById("distVal");
      const barEl = document.getElementById("distBar");

      if (isNaN(cm) || cm >= 900) {
        valEl.textContent = isFollowing ? "WAITING" : "CLEAR";
        valEl.style.color = "var(--ok)";
        barEl.style.width = "100%";
        barEl.style.background = "var(--ok)";
      } else {
        valEl.textContent = cm + " cm";
        const pct = Math.max(5, Math.min(100, (cm / 100) * 100));
        barEl.style.width = pct + "%";

        if (isFollowing) {
          if (cm >= 14 && cm <= 16) {
            valEl.style.color = "var(--ok)";
            barEl.style.background = "var(--ok)";
          } else {
            valEl.style.color = "var(--accent)";
            barEl.style.background = "var(--accent)";
          }
        } else if (cm < 18) {
          valEl.style.color = "var(--danger)";
          barEl.style.background = "var(--danger)";
        } else if (cm < 35) {
          valEl.style.color = "var(--warn)";
          barEl.style.background = "var(--warn)";
        } else {
          valEl.style.color = "var(--ok)";
          barEl.style.background = "var(--ok)";
        }
      }
    } catch (_) {
      clearTimeout(timer);
      document.getElementById("connDot").classList.add("offline");
      document.getElementById("connText").textContent = "RECONNECTING";
    }
    setTimeout(pollDistance, 350);
  }
  pollDistance();
</script>
</body>
</html>
)rawliteral";

// --- MOTOR HELPERS (INDEPENDENT LEFT & RIGHT PWM BALANCE) ---
void setMotorsSplit(bool a1, bool a2, bool b1, bool b2, int pwmL, int pwmR) {
  digitalWrite(AIN1, a1); digitalWrite(AIN2, a2);
  digitalWrite(BIN1, b1); digitalWrite(BIN2, b2);
  analogWrite(PWMA, pwmL);
  analogWrite(PWMB, pwmR);
  isMoving = (pwmL > 0 || pwmR > 0);
}

void driveBalanced(bool a1, bool a2, bool b1, bool b2) {
  digitalWrite(AIN1, a1); digitalWrite(AIN2, a2);
  digitalWrite(BIN1, b1); digitalWrite(BIN2, b2);

  for (int step = 4; step <= 10; step += 2) {
    analogWrite(PWMA, (leftSpeed * step) / 10);
    analogWrite(PWMB, (rightSpeed * step) / 10);
    delay(12);
  }
  analogWrite(PWMA, leftSpeed);
  analogWrite(PWMB, rightSpeed);
  isMoving = true;
}

void startSpin() {
  followMode = false;
  danceMode = false;
  lastFollowDir = 0;
  isMovingForward = false;
  spinMode = true;
  lastMoveDir = 'R';
  robotState = "move";
  driveBalanced(LOW, HIGH, HIGH, LOW);
}

void pauseMotorsOnly() {
  isMoving = false;
  isMovingForward = false;
  lastMoveDir = 'S';
  digitalWrite(AIN1, LOW); digitalWrite(AIN2, LOW); analogWrite(PWMA, 0);
  digitalWrite(BIN1, LOW); digitalWrite(BIN2, LOW); analogWrite(PWMB, 0);
}

void stopMotors() {
  spinMode = false;
  danceMode = false;
  pauseMotorsOnly();
}

// --- ULTRASONIC DISTANCE WITH 3-PING MEDIAN FILTER ---
long readSinglePingCm() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);
  long dur = pulseIn(ECHO_PIN, HIGH, 7000);
  if (dur == 0) return 999;
  long cm = dur * 0.034 / 2;
  if (cm < 2) return 2;
  return cm;
}

long readDistanceCm() {
  long a = readSinglePingCm();
  delayMicroseconds(400);
  long b = readSinglePingCm();
  delayMicroseconds(400);
  long c = readSinglePingCm();

  if ((a <= b && b <= c) || (c <= b && b <= a)) return b;
  if ((b <= a && a <= c) || (c <= a && a <= b)) return a;
  return c;
}

// --- TUNED FOLLOW ME CONTROLLER ---
void updateFollowMe(long dist) {
  if (dist >= 900 || dist > 60) {
    pauseMotorsOnly();
    lastFollowDir = 0;
    robotState = "listen";
    return;
  }

  if (dist < 14) {
    if (lastFollowDir == 1) {
      pauseMotorsOnly();
      delay(35);
    }
    lastFollowDir = -1;
    isMovingForward = false;
    robotState = "move";

    int err = 14 - dist;
    float scale = constrain(0.55f + err * 0.06f, 0.55f, 1.0f);
    int pwmL = constrain((int)(leftSpeed * scale), 60, 255);
    int pwmR = constrain((int)(rightSpeed * scale), 60, 255);
    setMotorsSplit(HIGH, LOW, HIGH, LOW, pwmL, pwmR);
  } else if (dist > 16) {
    if (lastFollowDir == -1) {
      pauseMotorsOnly();
      delay(35);
    }
    lastFollowDir = 1;
    isMovingForward = true;
    robotState = "move";

    int err = dist - 16;
    float scale = constrain(0.55f + err * 0.025f, 0.55f, 1.0f);
    int pwmL = constrain((int)(leftSpeed * scale), 60, 255);
    int pwmR = constrain((int)(rightSpeed * scale), 60, 255);
    setMotorsSplit(LOW, HIGH, LOW, HIGH, pwmL, pwmR);
  } else {
    pauseMotorsOnly();
    lastFollowDir = 0;
    robotState = "idle";
  }
}

// --- BEAT-SYNCED WIGGLE & SPIN DANCE CONTROLLER ---
void updateBeatDance() {
  unsigned long now = millis();

  // Finish the current dance step once its burst duration ends
  if (isMoving && now >= danceMoveEnd) {
    pauseMotorsOnly();
  }

  // Wait quietly if no Wi-Fi music stream is active
  if (ringCount() == 0 || rawMusicPeak < 350) {
    if (isMoving) pauseMotorsOnly();
    robotState = "idle";
    return;
  }

  // Track rolling music loudness for adaptive beat detection
  int energy = rawMusicPeak;
  avgBeatEnergy = avgBeatEnergy * 0.88f + energy * 0.12f;

  bool isBeatHit = (energy > (int)(avgBeatEnergy * 1.22f)) && (now - lastBeatTime > 260);
  bool isGrooveFallback = (now - lastBeatTime > 620);

  if (isBeatHit || isGrooveFallback) {
    lastBeatTime = now;
    danceStep = (danceStep + 1) % 6;
    robotState = "move";

    int wiggleL = constrain((int)(leftSpeed * 0.88f), 75, 255);
    int wiggleR = constrain((int)(rightSpeed * 0.88f), 75, 255);

    switch (danceStep) {
      case 0: // Beat 1: Quick wiggle left
        lastMoveDir = 'L';
        isMovingForward = false;
        setMotorsSplit(HIGH, LOW, LOW, HIGH, wiggleL, wiggleR);
        danceMoveEnd = now + 150;
        break;

      case 1: // Beat 2: Quick wiggle right
        lastMoveDir = 'R';
        isMovingForward = false;
        setMotorsSplit(LOW, HIGH, HIGH, LOW, wiggleL, wiggleR);
        danceMoveEnd = now + 150;
        break;

      case 2: // Beat 3: Forward hop (only if path is clear) or wiggle left
        if (currentDistCm >= 22) {
          lastMoveDir = 'F';
          isMovingForward = true;
          setMotorsSplit(LOW, HIGH, LOW, HIGH, wiggleL, wiggleR);
          danceMoveEnd = now + 140;
        } else {
          lastMoveDir = 'L';
          isMovingForward = false;
          setMotorsSplit(HIGH, LOW, LOW, HIGH, wiggleL, wiggleR);
          danceMoveEnd = now + 150;
        }
        break;

      case 3: // Beat 4: Reverse hop back to starting spot
        lastMoveDir = 'B';
        isMovingForward = false;
        setMotorsSplit(HIGH, LOW, HIGH, LOW, wiggleL, wiggleR);
        danceMoveEnd = now + 140;
        break;

      case 4: // Beat 5: Clockwise spin
        lastMoveDir = 'R';
        isMovingForward = false;
        setMotorsSplit(LOW, HIGH, HIGH, LOW, leftSpeed, rightSpeed);
        danceMoveEnd = now + 380;
        break;

      case 5: // Beat 6: Counter-clockwise spin
        lastMoveDir = 'L';
        isMovingForward = false;
        setMotorsSplit(HIGH, LOW, LOW, HIGH, leftSpeed, rightSpeed);
        danceMoveEnd = now + 380;
        break;
    }
  }
}

// --- I2S SPEAKER SETUP & DEDICATED FREERTOS AUDIO TASK (22,050 HZ) ---
void setupSpeaker() {
  i2s_config_t spk_cfg = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX),
    .sample_rate = AUDIO_SAMPLE_RATE,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
    .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 8,
    .dma_buf_len = 512,
    .use_apll = false,
    .tx_desc_auto_clear = true
  };
  i2s_pin_config_t spk_pins = {
    .bck_io_num = SPK_BCLK,
    .ws_io_num = SPK_LRC,
    .data_out_num = SPK_DIN,
    .data_in_num = I2S_PIN_NO_CHANGE
  };
  i2s_driver_install(I2S_NUM_1, &spk_cfg, 0, NULL);
  i2s_set_pin(I2S_NUM_1, &spk_pins);
  i2s_zero_dma_buffer(I2S_NUM_1); // Silent on boot
}

void audioStreamTask(void* param) {
  int16_t outBuf[512];
  bool dmaMuted = true;

  while (true) {
    if (clearRingReq) {
      ringTail = ringHead;
      musicPeak = 0;
      rawMusicPeak = 0;
      clearRingReq = false;
      if (!dmaMuted) {
        i2s_zero_dma_buffer(I2S_NUM_1);
        dmaMuted = true;
      }
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }

    if (hornActive) {
      dmaMuted = true;
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }

    uint32_t avail = ringCount();
    if (avail == 0) {
      musicPeak = 0;
      rawMusicPeak = 0;
      if (!dmaMuted) {
        i2s_zero_dma_buffer(I2S_NUM_1);
        dmaMuted = true;
      }
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }

    uint32_t count = min((uint32_t)512, avail);
    int peak = 0;
    int rawPeak = 0;

    for (uint32_t i = 0; i < count; i++) {
      int32_t raw = musicRing[(ringTail + i) & (MUSIC_RING_SIZE - 1)];
      int rawAbs = abs((int)raw);
      if (rawAbs > rawPeak) rawPeak = rawAbs;

      int32_t scaled = (raw * speakerVolume) / 100;
      int16_t clamped = (int16_t)constrain(scaled, -32768, 32767);
      outBuf[i] = clamped;
      int a = abs(clamped);
      if (a > peak) peak = a;
    }

    size_t bytesWritten = 0;
    i2s_write(I2S_NUM_1, outBuf, count * 2, &bytesWritten, portMAX_DELAY);
    ringTail += (bytesWritten / 2);
    musicPeak = peak;
    rawMusicPeak = rawPeak;
    dmaMuted = false;
  }
}

void playCarHornBlast(int durationMs) {
  if (speakerVolume <= 0) return;
  int amplitude = map(speakerVolume, 0, 100, 0, 28000);

  int totalSamples = (AUDIO_SAMPLE_RATE * durationMs) / 1000;
  int16_t buf[256];
  size_t written;

  for (int i = 0; i < totalSamples; i += 256) {
    int count = min(256, totalSamples - i);
    for (int j = 0; j < count; j++) {
      float t = (float)(i + j) / AUDIO_SAMPLE_RATE;
      float wave = 0.52f * sin(2.0f * PI * 405.0f * t)
                 + 0.40f * sin(2.0f * PI * 510.0f * t)
                 + 0.08f * sin(2.0f * PI * 1020.0f * t);
      buf[j] = (int16_t)(wave * amplitude);
    }
    i2s_write(I2S_NUM_1, buf, count * 2, &written, portMAX_DELAY);
  }
  i2s_zero_dma_buffer(I2S_NUM_1);
}

// --- I2S MICROPHONE SETUP & STEREO WAV STREAMING ---
void setupMic() {
  i2s_config_t mic_cfg = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
    .sample_rate = 16000,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,
    .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 4,
    .dma_buf_len = 256,
    .use_apll = false
  };
  i2s_pin_config_t mic_pins = {
    .bck_io_num = MIC_SCK,
    .ws_io_num = MIC_WS,
    .data_out_num = I2S_PIN_NO_CHANGE,
    .data_in_num = MIC_SD
  };
  i2s_driver_install(I2S_NUM_0, &mic_cfg, 0, NULL);
  i2s_set_pin(I2S_NUM_0, &mic_pins);
}

void handleRecordWav() {
  followMode = false;
  lastFollowDir = 0;
  stopMotors();
  robotState = "listen";

  int32_t rawBuf[256];
  int16_t outBuf[256];
  size_t bytesRead;

  for (int k = 0; k < 2; k++) {
    i2s_read(I2S_NUM_0, rawBuf, sizeof(rawBuf), &bytesRead, portMAX_DELAY);
  }

  const uint32_t sampleRate = 16000;
  const uint32_t numChannels = 2;
  const uint32_t recordSec = 3;
  const uint32_t byteRate = sampleRate * numChannels * 2;
  const uint32_t dataSize = byteRate * recordSec;
  const uint32_t fileSize = dataSize + 36;

  uint8_t header[44] = {
    'R','I','F','F',
    (uint8_t)(fileSize), (uint8_t)(fileSize >> 8), (uint8_t)(fileSize >> 16), (uint8_t)(fileSize >> 24),
    'W','A','V','E','f','m','t',' ', 16,0,0,0, 1,0, (uint8_t)numChannels, 0,
    (uint8_t)(sampleRate), (uint8_t)(sampleRate >> 8), (uint8_t)(sampleRate >> 16), (uint8_t)(sampleRate >> 24),
    (uint8_t)(byteRate), (uint8_t)(byteRate >> 8), (uint8_t)(byteRate >> 16), (uint8_t)(byteRate >> 24),
    (uint8_t)(numChannels * 2), 0, 16, 0, 'd','a','t','a',
    (uint8_t)(dataSize), (uint8_t)(dataSize >> 8), (uint8_t)(dataSize >> 16), (uint8_t)(dataSize >> 24)
  };

  WiFiClient client = server.client();
  client.println("HTTP/1.1 200 OK");
  client.println("Content-Type: audio/wav");
  client.print("Content-Length: "); client.println(dataSize + 44);
  client.println("Connection: close");
  client.println();
  client.write(header, 44);

  uint32_t bytesSent = 0;

  while (bytesSent < dataSize && client.connected()) {
    i2s_read(I2S_NUM_0, rawBuf, sizeof(rawBuf), &bytesRead, portMAX_DELAY);
    int frames = bytesRead / 8;
    if (frames <= 0) continue;

    int64_t sumL = 0, sumR = 0;
    for (int i = 0; i < frames; i++) {
      sumL += rawBuf[i * 2];
      sumR += rawBuf[i * 2 + 1];
    }
    int32_t meanL = (int32_t)(sumL / frames);
    int32_t meanR = (int32_t)(sumR / frames);

    for (int i = 0; i < frames; i++) {
      int32_t cleanL = (rawBuf[i * 2] - meanL) >> 10;
      int32_t cleanR = (rawBuf[i * 2 + 1] - meanR) >> 10;
      outBuf[i * 2]     = (int16_t)constrain(cleanL, -32768, 32767);
      outBuf[i * 2 + 1] = (int16_t)constrain(cleanR, -32768, 32767);
    }

    uint32_t chunkBytes = frames * 4;
    uint32_t toWrite = min(chunkBytes, dataSize - bytesSent);
    client.write((uint8_t*)outBuf, toWrite);
    bytesSent += toWrite;
  }

  robotState = "idle";
}

// --- CONTINUOUS FULL-SCREEN EXPRESSIVE MOUTH ANIMATION (NO EYES) ---
void drawMouthWave(int cx, int cy, int numBars, int spacing, int barW, float baseH, float ampH, float curveAmt, float speed, float freq) {
  int totalW = (numBars - 1) * spacing + barW;
  int startX = cx - totalW / 2;
  float mid = (numBars - 1) / 2.0f;

  for (int i = 0; i < numBars; i++) {
    float norm = (i - mid) / mid;
    float edgeTaper = 1.0f - 0.45f * (norm * norm);
    float ripple = sin(animTick * speed + i * freq);
    int h = constrain((int)((baseH + ripple * ampH) * edgeTaper), 4, 54);
    int yCurve = (int)(curveAmt * (norm * norm));
    int x = startX + i * spacing;
    int y = (cy - yCurve) - (h / 2);
    display.fillRoundRect(x, y, barW, h, barW / 2, SSD1306_WHITE);
  }
}

void updateOledAnimation() {
  if (millis() - lastAnimTime < 65) return;
  lastAnimTime = millis();
  animTick++;

  display.clearDisplay();

  // 1. CAR HORN BLAST: Wide-open shouting/honking mouth
  if (hornActive) {
    int jitter = (animTick % 2 == 0) ? 4 : -4;
    int w = 88 + jitter;
    int h = 44 - jitter;
    display.fillRoundRect(64 - w / 2, 32 - h / 2, w, h, 14, SSD1306_WHITE);
    display.fillRoundRect(64 - (w - 16) / 2, 32 - (h - 16) / 2, w - 16, h - 16, 9, SSD1306_BLACK);
    int tongueH = 8 + (animTick % 3) * 3;
    display.fillRoundRect(46, 46 - tongueH, 36, tongueH, 4, SSD1306_WHITE);
    display.display();
    return;
  }

  // 2. BEAT DANCE ACTIVE: Side-swaying party mouth synced to music beats
  if (danceMode) {
    int shiftX = 64;
    if (lastMoveDir == 'L') shiftX = 48;
    else if (lastMoveDir == 'R') shiftX = 80;

    if (ringCount() > 0 && rawMusicPeak > 350) {
      int level = map(rawMusicPeak, 350, 26000, 12, 52);
      drawMouthWave(shiftX, 34, 11, 10, 6, level * 0.65f, level * 0.45f, 12.0f, 0.68f, 0.95f);
    } else {
      // Waiting for song to play: bouncy grin
      drawMouthWave(64, 35, 9, 11, 6, 11.0f, 6.0f, 11.0f, 0.38f, 0.7f);
    }
    display.display();
    return;
  }

  // 3. AUDIO PLAYING (MUSIC OR VOICE REPLY): Beat-reactive 11-bar mouth
  if (ringCount() > 0 && rawMusicPeak > 200) {
    int shiftX = 64;
    if (robotState == "move") {
      if (lastMoveDir == 'L') shiftX = 48;
      else if (lastMoveDir == 'R') shiftX = 80;
    }
    int level = map(rawMusicPeak, 200, 26000, 8, 50);
    drawMouthWave(shiftX, 33, 11, 10, 6, level * 0.65f, level * 0.45f, 6.0f, 0.58f, 0.9f);
    display.display();
    return;
  }

  // 4. SPIN BUTTON ACTIVE: Rolling sinusoidal wave mouth
  if (spinMode) {
    for (int i = 0; i < 13; i++) {
      int x = 10 + i * 9;
      int yOff = (int)(sin(animTick * 0.5f + i * 0.55f) * 15.0f);
      int h = 14 + (int)(cos(animTick * 0.5f + i * 0.55f) * 5.0f);
      display.fillRoundRect(x, 32 + yOff - h / 2, 6, h, 3, SSD1306_WHITE);
    }
    display.display();
    return;
  }

  // 5. FOLLOW ME BUTTON ACTIVE: Distance-reactive mouth
  if (followMode) {
    if (currentDistCm >= 900 || currentDistCm > 60) {
      int scanX = 64 + (int)(sin(animTick * 0.25f) * 32.0f);
      display.fillRoundRect(scanX - 22, 27, 44, 10, 5, SSD1306_WHITE);
    } else if (currentDistCm >= 14 && currentDistCm <= 16) {
      drawMouthWave(64, 34, 9, 11, 7, 10.0f, 3.0f, 10.0f, 0.28f, 0.65f);
    } else {
      int openH = constrain(abs((int)currentDistCm - 15) + 14, 14, 38);
      int openW = 56 + (int)(sin(animTick * 0.4f) * 6.0f);
      display.fillRoundRect(64 - openW / 2, 32 - openH / 2, openW, openH, 10, SSD1306_WHITE);
      display.fillRoundRect(64 - (openW - 14) / 2, 32 - (openH - 14) / 2, openW - 14, openH - 14, 6, SSD1306_BLACK);
    }
    display.display();
    return;
  }

  // 6. MANUAL DRIVING (DIRECTION PAD BUTTONS)
  if (robotState == "move") {
    int shiftX = 64;
    if (lastMoveDir == 'L') shiftX = 46;
    else if (lastMoveDir == 'R') shiftX = 82;

    if (lastMoveDir == 'B') {
      drawMouthWave(shiftX, 32, 7, 12, 7, 12.0f, 8.0f, 0.0f, 0.65f, 1.1f);
    } else {
      drawMouthWave(shiftX, 35, 9, 10, 6, 13.0f, 5.0f, 12.0f, 0.45f, 0.75f);
    }
    display.display();
    return;
  }

  // 7. TALKING (AI REPLY) OR LISTENING (MIC)
  if (robotState == "talk") {
    drawMouthWave(64, 32, 9, 11, 7, 22.0f, 16.0f, 3.0f, 0.65f, 0.95f);
    display.display();
    return;
  }

  if (robotState == "listen") {
    int r = 16 + (int)(sin(animTick * 0.4f) * 5.0f);
    display.drawCircle(64, 32, r, SSD1306_WHITE);
    display.drawCircle(64, 32, r - 1, SSD1306_WHITE);
    display.fillCircle(64, 32, max(4, r - 8), SSD1306_WHITE);
    display.display();
    return;
  }

  // 8. IDLE: Continuously expressive breathing smile wave
  drawMouthWave(64, 35, 9, 11, 6, 9.0f, 4.5f, 9.0f, 0.22f, 0.58f);
  display.display();
}

void setup() {
  Serial.begin(115200);

  pinMode(PWMA, OUTPUT); pinMode(AIN1, OUTPUT); pinMode(AIN2, OUTPUT);
  pinMode(PWMB, OUTPUT); pinMode(BIN1, OUTPUT); pinMode(BIN2, OUTPUT);
  stopMotors();

  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);

  Wire.begin(21, 22);
  Wire.setClock(400000);
  display.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  display.clearDisplay();
  display.display();

  prefs.begin("harry", false);
  leftSpeed = prefs.getInt("speedL", 145);
  rightSpeed = prefs.getInt("speedR", 155);
  speakerVolume = prefs.getInt("vol", 85);

  setupSpeaker();
  setupMic();

  xTaskCreatePinnedToCore(audioStreamTask, "AudioTask", 4096, NULL, 2, NULL, 1);

  WiFi.mode(WIFI_AP);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  WiFi.softAP(ap_ssid, ap_pass, 6, 0, 4);

  server.on("/", []() {
    server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
    server.send_P(200, "text/html", INDEX_HTML);
  });

  server.on("/status", []() {
    server.sendHeader("Cache-Control", "no-store");
    String json = "{\"speedL\":" + String(leftSpeed) +
                  ",\"speedR\":" + String(rightSpeed) +
                  ",\"volume\":" + String(speakerVolume) +
                  ",\"dist\":" + String(currentDistCm) +
                  ",\"follow\":" + String(followMode ? "true" : "false") +
                  ",\"spin\":" + String(spinMode ? "true" : "false") +
                  ",\"dance\":" + String(danceMode ? "true" : "false") + "}";
    server.send(200, "application/json", json);
  });

  server.on("/pcm", HTTP_POST, []() {
    if (server.hasArg("plain")) {
      String b64 = server.arg("plain");
      int byteLen = decodeBase64(b64, pcmDecodeBuf, sizeof(pcmDecodeBuf));
      uint32_t numSamples = byteLen / 2;
      uint32_t toPush = min(numSamples, ringFree());

      for (uint32_t i = 0; i < toPush; i++) {
        uint8_t lo = pcmDecodeBuf[i * 2];
        uint8_t hi = pcmDecodeBuf[i * 2 + 1];
        musicRing[(ringHead + i) & (MUSIC_RING_SIZE - 1)] = (int16_t)(lo | ((uint16_t)hi << 8));
      }
      ringHead += toPush;
    }
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", String(ringCount()));
  });

  server.on("/music/stop", []() {
    clearRingReq = true;
    server.send(200, "text/plain", "OK");
  });

  server.on("/follow", []() {
    if (server.hasArg("en")) {
      followMode = (server.arg("en") == "1");
    } else {
      followMode = !followMode;
    }

    lastFollowDir = 0;
    if (followMode) {
      spinMode = false;
      danceMode = false;
    } else {
      stopMotors();
      robotState = "idle";
    }
    server.send(200, "text/plain", followMode ? "FOLLOW_ON" : "FOLLOW_OFF");
  });

  server.on("/spin", []() {
    bool enableSpin = server.hasArg("en") ? (server.arg("en") == "1") : !spinMode;
    if (enableSpin) {
      startSpin();
    } else {
      stopMotors();
      robotState = "idle";
    }
    server.send(200, "text/plain", spinMode ? "SPIN_ON" : "SPIN_OFF");
  });

  // Beat Dance toggle endpoint
  server.on("/dance", []() {
    bool enableDance = server.hasArg("en") ? (server.arg("en") == "1") : !danceMode;
    if (enableDance) {
      followMode = false;
      spinMode = false;
      lastFollowDir = 0;
      pauseMotorsOnly();
      danceMode = true;
      danceStep = 0;
      lastBeatTime = 0;
      avgBeatEnergy = 1800.0f;
    } else {
      stopMotors();
      robotState = "idle";
    }
    server.send(200, "text/plain", danceMode ? "DANCE_ON" : "DANCE_OFF");
  });

  server.on("/move", []() {
    followMode = false;
    spinMode = false;
    danceMode = false;
    lastFollowDir = 0;
    String d = server.arg("dir");
    if (d == "F") {
      if (readDistanceCm() < 18) {
        stopMotors();
        server.send(200, "text/plain", "OBSTACLE");
        return;
      }
      isMovingForward = true;
      lastMoveDir = 'F';
      robotState = "move";
      driveBalanced(LOW, HIGH, LOW, HIGH);
    } else if (d == "B") {
      isMovingForward = false;
      lastMoveDir = 'B';
      robotState = "move";
      driveBalanced(HIGH, LOW, HIGH, LOW);
    } else if (d == "L") {
      isMovingForward = false;
      lastMoveDir = 'L';
      robotState = "move";
      driveBalanced(HIGH, LOW, LOW, HIGH);
    } else if (d == "R") {
      isMovingForward = false;
      lastMoveDir = 'R';
      robotState = "move";
      driveBalanced(LOW, HIGH, HIGH, LOW);
    } else {
      stopMotors();
      robotState = "idle";
    }
    server.send(200, "text/plain", "OK");
  });

  server.on("/speedL", []() {
    if (server.hasArg("v")) {
      leftSpeed = constrain(server.arg("v").toInt(), 60, 255);
      prefs.putInt("speedL", leftSpeed);
      if (isMoving && !followMode && !danceMode) analogWrite(PWMA, leftSpeed);
    }
    server.send(200, "text/plain", "OK");
  });

  server.on("/speedR", []() {
    if (server.hasArg("v")) {
      rightSpeed = constrain(server.arg("v").toInt(), 60, 255);
      prefs.putInt("speedR", rightSpeed);
      if (isMoving && !followMode && !danceMode) analogWrite(PWMB, rightSpeed);
    }
    server.send(200, "text/plain", "OK");
  });

  server.on("/speed", []() {
    if (server.hasArg("v")) {
      int v = constrain(server.arg("v").toInt(), 60, 255);
      leftSpeed = v;
      rightSpeed = v;
      prefs.putInt("speedL", leftSpeed);
      prefs.putInt("speedR", rightSpeed);
      if (isMoving && !followMode && !danceMode) {
        analogWrite(PWMA, leftSpeed);
        analogWrite(PWMB, rightSpeed);
      }
    }
    server.send(200, "text/plain", "OK");
  });

  server.on("/volume", []() {
    if (server.hasArg("v")) {
      speakerVolume = constrain(server.arg("v").toInt(), 0, 100);
      prefs.putInt("vol", speakerVolume);
    }
    server.send(200, "text/plain", "OK");
  });

  server.on("/horn", []() {
    hornActive = true;
    delay(10);
    lastAnimTime = 0;
    updateOledAnimation();
    playCarHornBlast(130);
    lastAnimTime = 0;
    updateOledAnimation();
    delay(65);
    lastAnimTime = 0;
    updateOledAnimation();
    playCarHornBlast(320);
    hornActive = false;
    server.send(200, "text/plain", "OK");
  });

  server.on("/state", []() {
    if (server.hasArg("s")) robotState = server.arg("s");
    server.send(200, "text/plain", "OK");
  });

  server.on("/beep", []() {
    server.send(200, "text/plain", "OK");
  });

  server.on("/distance", []() {
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", String(currentDistCm));
  });

  server.on("/record", handleRecordWav);

  server.begin();
}

void loop() {
  server.handleClient();
  updateOledAnimation();

  if (danceMode) {
    updateBeatDance();
  }

  if (millis() - lastDistCheck > 65) {
    lastDistCheck = millis();
    currentDistCm = readDistanceCm();

    if (followMode) {
      updateFollowMe(currentDistCm);
    } else if (isMovingForward && currentDistCm < 18) {
      pauseMotorsOnly();
      if (!danceMode) {
        stopMotors();
        robotState = "idle";
      }
    }
  }
}