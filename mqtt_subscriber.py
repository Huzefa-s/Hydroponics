import json
import os
import signal
import threading

from dotenv import load_dotenv
from awscrt import mqtt
from awsiot import mqtt_connection_builder

# =====================================
# AWS IOT CONFIGURATION
# =====================================

load_dotenv()

ENDPOINT = os.environ["AWS_IOT_ENDPOINT"]

CLIENT_ID = "ec2-iot-pipeline-01"
TOPIC = "esp32/pub"

CERT_PATH = "ec2-iot-certificates/device-certificate.pem.crt"
KEY_PATH = "ec2-iot-certificates/private.pem.key"
CA_PATH = "ec2-iot-certificates/AmazonRootCA1.pem"

stop_event = threading.Event()


# =====================================
# INCOMING MQTT MESSAGES
# =====================================

def on_message_received(topic, payload, **kwargs):

    print("\n========== MQTT MESSAGE RECEIVED ==========")
    print("Topic:", topic)

    try:
        sensor_data = json.loads(payload.decode("utf-8"))

        print(json.dumps(sensor_data, indent=4))

    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        print("Invalid JSON payload:", error)


# =====================================
# MQTT CONNECTION
# =====================================

mqtt_connection = mqtt_connection_builder.mtls_from_path(
    endpoint=ENDPOINT,
    cert_filepath=CERT_PATH,
    pri_key_filepath=KEY_PATH,
    ca_filepath=CA_PATH,
    client_id=CLIENT_ID,
    clean_session=False,
    keep_alive_secs=30
)


def handle_shutdown(signum, frame):
    print("\nShutdown requested.")
    stop_event.set()


signal.signal(signal.SIGINT, handle_shutdown)
signal.signal(signal.SIGTERM, handle_shutdown)


# =====================================
# MAIN
# =====================================

print("Connecting to AWS IoT Core...")

connect_future = mqtt_connection.connect()
connect_future.result(timeout=30)

print("Connected successfully!")

print(f"Subscribing to topic: {TOPIC}")

subscribe_future, packet_id = mqtt_connection.subscribe(
    topic=TOPIC,
    qos=mqtt.QoS.AT_LEAST_ONCE,
    callback=on_message_received
)

subscribe_future.result(timeout=30)

print("Subscribed successfully!")
print("Listening for sensor data. Press Ctrl+C to stop.")

try:
    stop_event.wait()
finally:
    print("Disconnecting...")
    mqtt_connection.disconnect().result(timeout=10)
    print("Disconnected.")
