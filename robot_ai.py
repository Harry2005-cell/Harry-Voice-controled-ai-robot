import base64
import collections
import json
import os
import re
import time
import wave
import numpy as np
import sounddevice as sd
import requests
from requests.adapters import HTTPAdapter
from urllib3.util.retry import Retry
import pyttsx3
from faster_whisper import WhisperModel

# --- CONFIGURATION ---
ESP32_IP = "http://192.168.4.1"
OLLAMA_URL = "http://localhost:11434/api/chat"
MODEL_NAME = "qwen2.5:1.5b"
MIC_SAMPLE_RATE = 16000
SPK_SAMPLE_RATE = 22050
WAKE_WORD = "harry"
SPEAK_ON_ROBOT = True

SYSTEM_PROMPT = """You are Harry, a witty 2WD desk robot built by Harshal.
You MUST convert movement and action requests into JSON with "reply" and "steps".
Keep replies short, friendly, and natural (for example: "Yes, moving forward!").
Directions: "F" (forward), "B" (backward), "L" (left), "R" (right), "S" (stop), "FOLLOW" (follow user at 15cm), "SPIN" (rotate in place), "HORN" (honk car horn).

Examples:
User: move forward
Assistant: {"reply": "Yes, moving forward!", "steps": [{"dir": "F", "sec": 1.5}]}

User: go back for 2 seconds
Assistant: {"reply": "Yes, backing up!", "steps": [{"dir": "B", "sec": 2.0}]}

User: turn left
Assistant: {"reply": "Turning left!", "steps": [{"dir": "L", "sec": 0.6}]}

User: spin around
Assistant: {"reply": "Spinning around!", "steps": [{"dir": "SPIN", "sec": 2.2}]}

User: follow me
Assistant: {"reply": "Follow mode active! Keeping 15 centimeters distance.", "steps": [{"dir": "FOLLOW", "sec": 0}]}

User: honk the horn
Assistant: {"reply": "Honk honk!", "steps": [{"dir": "HORN", "sec": 0}]}

User: stop
Assistant: {"reply": "Stopping right here.", "steps": [{"dir": "S", "sec": 0}]}

User: hello
Assistant: {"reply": "Hey Harshal! Harry is online and ready.", "steps": []}

Always respond ONLY with valid JSON.
"""

session = requests.Session()
retries = Retry(total=2, backoff_factor=0.15, status_forcelist=[500, 502, 503, 504])
session.mount("http://", HTTPAdapter(max_retries=retries))

print("Loading offline Whisper tiny model...")
whisper_model = WhisperModel("tiny", device="cpu", compute_type="int8")
tts = pyttsx3.init()
tts.setProperty("rate", 165)
chat_history = [{"role": "system", "content": SYSTEM_PROMPT}]

def esp_get(path, params=None, timeout=3):
    try:
        return session.get(f"{ESP32_IP}{path}", params=params, timeout=timeout)
    except requests.RequestException as e:
        print(f"[ESP32 Reconnecting...] {e}")
        return None

def text_to_robot_pcm(text):
    wav_path = "harry_reply.wav"
    if os.path.exists(wav_path):
        try:
            os.remove(wav_path)
        except OSError:
            pass

    tts.save_to_file(text, wav_path)
    tts.runAndWait()

    if not os.path.exists(wav_path):
        return np.array([], dtype=np.int16)

    with wave.open(wav_path, "rb") as wf:
        channels = wf.getnchannels()
        framerate = wf.getframerate()
        raw = wf.readframes(wf.getnframes())

    samples = np.frombuffer(raw, dtype=np.int16)
    if channels == 2 and len(samples) >= 2:
        samples = samples.reshape(-1, 2).mean(axis=1).astype(np.int16)

    if framerate != SPK_SAMPLE_RATE and len(samples) > 0:
        new_len = int(round(len(samples) * SPK_SAMPLE_RATE / framerate))
        x_old = np.linspace(0.0, 1.0, len(samples), endpoint=False)
        x_new = np.linspace(0.0, 1.0, new_len, endpoint=False)
        samples = np.interp(x_new, x_old, samples.astype(np.float32)).astype(np.int16)

    peak = int(np.max(np.abs(samples))) if len(samples) > 0 else 0
    if peak > 100:
        scale = min(2.2, 26000.0 / peak)
        samples = np.clip(samples.astype(np.float32) * scale, -32768, 32767).astype(np.int16)

    return samples

def stream_pcm_to_robot(samples):
    if len(samples) == 0:
        return False

    chunk_samples = 3072
    for start in range(0, len(samples), chunk_samples):
        chunk = samples[start : start + chunk_samples]
        b64 = base64.b64encode(chunk.tobytes()).decode("ascii")
        try:
            res = session.post(
                f"{ESP32_IP}/pcm",
                data=b64,
                headers={"Content-Type": "text/plain"},
                timeout=3
            )
            queued = int(res.text)
            if queued > 22050:
                time.sleep(0.11)
        except Exception as e:
            print(f"[Speaker Stream Error] {e}")
            return False
    return True

def speak_reply(text):
    print(f"Harry: {text}")
    esp_get("/state", {"s": "talk"})

    if SPEAK_ON_ROBOT:
        pcm = text_to_robot_pcm(text)
        ok = stream_pcm_to_robot(pcm)
        if ok:
            # Let buffered speech finish playing while mouth animates
            time.sleep(min(0.9, len(pcm) / SPK_SAMPLE_RATE))
        else:
            tts.say(text)
            tts.runAndWait()
    else:
        tts.say(text)
        tts.runAndWait()

    esp_get("/state", {"s": "idle"})

def transcribe_audio_array(audio_1d):
    peak = float(np.max(np.abs(audio_1d))) if len(audio_1d) else 0.0
    if peak < 0.005:
        return ""
    normalized = (audio_1d / peak * 0.85).astype(np.float32)
    segments, _ = whisper_model.transcribe(normalized, language="en", vad_filter=False)
    return " ".join(seg.text for seg in segments).strip()

def listen_laptop_once(duration=3.5):
    print(f"\n[Listening on Laptop Mic for {duration}s... Speak now!]")
    esp_get("/state", {"s": "listen"})
    recording = sd.rec(int(duration * MIC_SAMPLE_RATE), samplerate=MIC_SAMPLE_RATE, channels=1, dtype="float32")
    sd.wait()
    esp_get("/state", {"s": "idle"})

    text = transcribe_audio_array(recording.flatten())
    print(f"Heard: {text}")
    return text

def extract_after_wake_word(text, wake_word=WAKE_WORD):
    pattern = rf"\b{re.escape(wake_word)}\b[\s,.:;!?-]*(.*)"
    match = re.search(pattern, text, flags=re.IGNORECASE)
    if not match:
        return False, ""
    return True, match.group(1).strip()

def execute_steps(steps):
    for step in steps:
        d = step.get("dir", "S").upper()
        sec = float(step.get("sec", 0))
        if d == "FOLLOW":
            print(" -> Engaging Follow Me mode (15 cm target)")
            esp_get("/follow", {"en": "1"})
            continue
        if d == "SPIN":
            spin_sec = sec if sec > 0 else 2.2
            print(f" -> Spinning in place for {spin_sec}s")
            esp_get("/spin", {"en": "1"})
            time.sleep(spin_sec)
            esp_get("/spin", {"en": "0"})
            continue
        if d == "HORN":
            print(" -> Honking car horn")
            esp_get("/horn")
            continue
        if d not in ["F", "B", "L", "R", "S"]:
            continue
        print(f" -> Executing: {d} for {sec}s")
        res = esp_get("/move", {"dir": d})
        if res and res.text == "OBSTACLE":
            speak_reply("Obstacle detected! Stopping.")
            break
        if d != "S" and sec > 0:
            time.sleep(sec)
            esp_get("/move", {"dir": "S"})
            time.sleep(0.2)

def ask_ollama(user_text):
    chat_history.append({"role": "user", "content": user_text})
    if len(chat_history) > 7:
        chat_history[:] = [chat_history[0]] + chat_history[-6:]

    payload = {
        "model": MODEL_NAME,
        "messages": chat_history,
        "format": "json",
        "stream": False,
        "keep_alive": "15m",
        "options": {"num_predict": 80, "temperature": 0.2}
    }
    resp = requests.post(OLLAMA_URL, json=payload, timeout=120)
    resp.raise_for_status()
    content = resp.json()["message"]["content"]
    chat_history.append({"role": "assistant", "content": content})
    return json.loads(content)

def process_command(command_text):
    try:
        print("Thinking...")
        data = ask_ollama(command_text)
        speak_reply(data.get("reply", "Yes, doing that now!"))
        execute_steps(data.get("steps", []))
    except Exception as e:
        print(f"[Error] {e}")
        esp_get("/move", {"dir": "S"})

def continuous_wake_word_mode():
    chunk_samples = int(MIC_SAMPLE_RATE * 0.1)
    pre_roll = collections.deque(maxlen=4)
    print("\n[Continuous Mode] Calibrating room noise for 0.6s...")

    with sd.InputStream(samplerate=MIC_SAMPLE_RATE, channels=1, dtype="float32", blocksize=chunk_samples) as stream:
        noise_levels = []
        for _ in range(6):
            data, _ = stream.read(chunk_samples)
            noise_levels.append(float(np.sqrt(np.mean(data ** 2))))
        threshold = max(0.015, float(np.mean(noise_levels)) * 2.6)

        print("[Continuous Mode Active] Say 'Harry <command>' anytime (Press Ctrl+C to exit).\n")

        try:
            while True:
                chunk, _ = stream.read(chunk_samples)
                flat = chunk.flatten()
                rms = float(np.sqrt(np.mean(flat ** 2)))
                pre_roll.append(flat)

                if rms > threshold:
                    esp_get("/state", {"s": "listen"})
                    voiced_chunks = list(pre_roll)
                    silent_count = 0

                    for _ in range(50):
                        nxt, _ = stream.read(chunk_samples)
                        nxt_flat = nxt.flatten()
                        voiced_chunks.append(nxt_flat)
                        if float(np.sqrt(np.mean(nxt_flat ** 2))) < threshold * 0.85:
                            silent_count += 1
                            if silent_count >= 8:
                                break
                        else:
                            silent_count = 0

                    esp_get("/state", {"s": "idle"})
                    utterance = np.concatenate(voiced_chunks)
                    heard = transcribe_audio_array(utterance)
                    if not heard:
                        continue

                    print(f"[Heard]: {heard}")
                    triggered, cmd = extract_after_wake_word(heard)
                    if not triggered:
                        print("   (Ignored - wake word 'Harry' not detected)")
                        continue

                    stream.stop()
                    if cmd:
                        print(f"   -> Wake command: '{cmd}'")
                        process_command(cmd)
                        time.sleep(0.8)
                    else:
                        speak_reply("Yes Harshal? Say Harry followed by your command.")
                        time.sleep(1.0)
                    pre_roll.clear()
                    stream.start()
        except KeyboardInterrupt:
            esp_get("/state", {"s": "idle"})
            print("\n[Exited Continuous Mode]\n")

def main():
    print(f"\nChecking connection to {ESP32_IP}...")
    status = esp_get("/status", timeout=4)
    if status and status.status_code == 200:
        print("Connected to Harry AI Robot! Voice output routed to robot speaker.")
    else:
        print("Warning: Could not reach 192.168.4.1 yet. Make sure you are on Robot_Control Wi-Fi.")

    print("\nControls:")
    print("  [ENTER]  -> Speak a command into your laptop mic")
    print("  auto     -> Start continuous wake-word mode ('Harry move forward', etc.)")
    print("  <text>   -> Type a command directly")
    print("  quit     -> Exit\n")

    while True:
        user_input = input("Command ([Enter]=Laptop Mic | 'auto'=Wake Word): ").strip()
        if user_input.lower() in ["quit", "exit"]:
            esp_get("/move", {"dir": "S"})
            break

        if user_input.lower() == "auto":
            continuous_wake_word_mode()
            continue

        if user_input == "":
            user_input = listen_laptop_once(duration=3.5)
            if not user_input:
                print("Didn't catch anything, try again.")
                continue

        process_command(user_input)

if __name__ == "__main__":
    main()