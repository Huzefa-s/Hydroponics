import json
import os
import signal
import threading
import time
from pathlib import Path

import requests
from dotenv import load_dotenv
from dotenv import load_dotenv
from awscrt import mqtt
from awsiot import mqtt_connection_builder


# AWS IoT configuration
load_dotenv()

load_dotenv()

ENDPOINT = os.environ["AWS_IOT_ENDPOINT"]
CLIENT_ID = "ec2-telegram-alerts-01"
TOPIC = "esp32/commands/test"

PROJECT_DIR = Path(__file__).resolve().parent

CERT_PATH = str(PROJECT_DIR / "ec2-iot-certificates/device-certificate.pem.crt")
KEY_PATH = str(PROJECT_DIR / "ec2-iot-certificates/private.pem.key")
CA_PATH = str(PROJECT_DIR / "ec2-iot-certificates/AmazonRootCA1.pem")

# Telegram configuration
BOT_TOKEN = os.environ["TELEGRAM_BOT_TOKEN"]
CHAT_ID = os.environ["TELEGRAM_CHAT_ID"]

COOLDOWN_SECONDS = 300  # 5 minutes
STATE_FILE = PROJECT_DIR / ".telegram_alert_state.json"

SENSORS = {
    "temperature": {
        "alert": "temperature_alert",
        "status": "temperature_status",
        "name": "Water Temperature",
        "unit": "°C",
        "low": 20,
        "high": 28,
    },
    "ph": {
        "alert": "ph_alert",
        "status": "ph_status",
        "name": "pH Level",
        "low": 4.5,
        "high": 7.5,
    },
    "tds": {
        "alert": "tds_alert",
        "status": "tds_status",
        "name": "TDS Level",
        "unit": "ppm",
        "low": 50,
        "high": 350,
    },
}

stop_event = threading.Event()


def load_state():
    if STATE_FILE.exists():
        try:
            return json.loads(STATE_FILE.read_text())
        except (OSError, ValueError):
            print("Warning: Unable to load previous alert state.", flush=True)
    return {}


state = load_state()


def save_state():
    temporary = STATE_FILE.with_suffix(".tmp")
    temporary.write_text(json.dumps(state, indent=2))
    temporary.chmod(0o600)
    temporary.replace(STATE_FILE)


def send_telegram(message):
    url = f"https://api.telegram.org/bot{BOT_TOKEN}/sendMessage"

    try:
        response = requests.post(
            url,
            json={
                "chat_id": CHAT_ID,
                "text": message,
            },
            timeout=10,
        )
        response.raise_for_status()

        if not response.json().get("ok"):
            raise ValueError("Telegram API rejected the message")

        print("Telegram notification sent.", flush=True)
        return True

    except (requests.RequestException, ValueError) as error:
        print(f"Telegram notification failed: {error}", flush=True)
        return False


def on_message_received(topic, payload, **kwargs):
    try:
        command = json.loads(payload.decode("utf-8"))
    except (ValueError, UnicodeDecodeError):
        print("Ignoring invalid MQTT message.", flush=True)
        return

    if not isinstance(command, dict):
        return

    device = command.get("node_id", "Unknown")
    if device != "ESP32_01":
        return

    now = time.time()
    changed = False

    for sensor_key, config in SENSORS.items():
        alert = command.get(config["alert"])
        status = command.get(config["status"])

        # Ignore missing measurements and preserve previous state.
        if alert is None or status == "NO_READING":
            continue

        if not isinstance(alert, bool):
            continue

        if status not in ("HIGH", "LOW", "NORMAL"):
            continue

        if alert is True and status == "NORMAL":
            continue
        if alert is False and status != "NORMAL":
            continue

        key = f"{device}:{sensor_key}"
        previous = state.get(key, {})
        old_status = previous.get("status", "NORMAL")
        last_sent = previous.get("last_sent", 0)

        if not alert:
            if old_status != "NORMAL":
                print(f"{config['name']} returned to NORMAL.", flush=True)

            state[key] = {"status": "NORMAL", "last_sent": 0}
            changed = True
            continue

        is_new_alert = old_status != status
        cooldown_finished = (now - last_sent) >= COOLDOWN_SECONDS

        if is_new_alert or cooldown_finished:
            boundary = config["high"] if status == "HIGH" else config["low"]
            unit = config.get("unit", "")

            direction = "above" if status == "HIGH" else "below"

            message = (
                "🚨 HYDROPONICS ALERT\n\n"
                f"Sensor: {config['name']}\n"
                f"Status: {status}\n"
                f"Threshold: {direction} {boundary}{unit}\n"
                f"Device: {device}"
            )

            if not is_new_alert:
                message = "🔔 REMINDER\n\n" + message

            if send_telegram(message):
                last_sent = now

        state[key] = {"status": status, "last_sent": last_sent}
        changed = True

    if changed:
        save_state()


def handle_shutdown(signum, frame):
    stop_event.set()


signal.signal(signal.SIGINT, handle_shutdown)
signal.signal(signal.SIGTERM, handle_shutdown)


connection = mqtt_connection_builder.mtls_from_path(
    endpoint=ENDPOINT,
    cert_filepath=CERT_PATH,
    pri_key_filepath=KEY_PATH,
    ca_filepath=CA_PATH,
    client_id=CLIENT_ID,
    clean_session=False,
    keep_alive_secs=30,
)

print("Connecting Telegram subscriber to AWS IoT...", flush=True)
connection.connect().result(timeout=30)

connection.subscribe(
    topic=TOPIC,
    qos=mqtt.QoS.AT_LEAST_ONCE,
    callback=on_message_received,
)[0].result(timeout=30)

print(f"Subscribed to {TOPIC}", flush=True)
print("Listening for Lambda alert commands...", flush=True)

try:
    stop_event.wait()
finally:
    connection.disconnect().result(timeout=10)
