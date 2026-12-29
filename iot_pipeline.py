import os
import json
import math
import uuid
import signal
import threading
import logging

from datetime import datetime, timezone

import boto3
import pymysql

from dotenv import load_dotenv
from awscrt import mqtt
from awsiot import mqtt_connection_builder


# ==========================================
# CONFIGURATION
# ==========================================

load_dotenv()

AWS_IOT_ENDPOINT = os.environ["AWS_IOT_ENDPOINT"]
CLIENT_ID = os.environ["AWS_IOT_CLIENT_ID"]
TOPIC = os.environ["AWS_IOT_TOPIC"]

AWS_REGION = os.environ["AWS_REGION"]
S3_BUCKET = os.environ["S3_BUCKET"]

DB_HOST = os.environ["DB_HOST"]
DB_PORT = int(os.getenv("DB_PORT", "3306"))
DB_NAME = os.environ["DB_NAME"]
DB_USER = os.environ["DB_USER"]
DB_PASSWORD = os.environ["DB_PASSWORD"]

CERT_PATH = os.environ["CERT_PATH"]
KEY_PATH = os.environ["KEY_PATH"]
CA_PATH = os.environ["CA_PATH"]

RDS_CA_PATH = os.getenv("RDS_CA_PATH", "rds-global-bundle.pem")

stop_event = threading.Event()

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s | %(levelname)s | %(message)s"
)

logger = logging.getLogger("iot_pipeline")


# ==========================================
# AWS S3 CLIENT
# ==========================================

s3 = boto3.client(
    "s3",
    region_name=AWS_REGION
)


# ==========================================
# MYSQL CONNECTION
# ==========================================

def get_db_connection():

    return pymysql.connect(
        host=DB_HOST,
        port=DB_PORT,
        user=DB_USER,
        password=DB_PASSWORD,
        database=DB_NAME,
        charset="utf8mb4",
        connect_timeout=10,
        read_timeout=10,
        write_timeout=10,
        ssl_ca=RDS_CA_PATH,
        ssl_verify_cert=True,
        ssl_verify_identity=True,
        init_command="SET time_zone = '+00:00'",
        autocommit=False
    )


# ==========================================
# SENSOR DATA VALIDATION
# ==========================================

SENSOR_FIELDS = [
    "air_temperature_c",
    "humidity_percent",
    "reservoir_distance_cm",
    "water_temperature_c",
    "ph_value",
    "ph_voltage_v",
    "tds_ppm"
]


def validate_payload(data):

    if not isinstance(data, dict):
        raise ValueError("Payload must be a JSON object")

    node_id = data.get("node_id")

    if not isinstance(node_id, str) or not node_id.strip():
        raise ValueError("Invalid or missing node_id")

    if len(node_id) > 100:
        raise ValueError("node_id is too long")

    scenario = data.get("scenario", "baseline")

    if not isinstance(scenario, str) or len(scenario) > 100:
        raise ValueError("Invalid scenario")

    # Check that numerical readings are valid.
    # Missing sensor values are allowed.

    for field in SENSOR_FIELDS:

        value = data.get(field)

        if value is None:
            continue

        if isinstance(value, bool) or not isinstance(
            value, (int, float)
        ):
            raise ValueError(f"Invalid value for {field}")

        if not math.isfinite(value):
            raise ValueError(f"Non-finite value for {field}")

    return data


# ==========================================
# S3 STORAGE
# ==========================================

def save_to_s3(data, received_at):

    event_id = str(uuid.uuid4())

    date_path = received_at.strftime("%Y/%m/%d")

    object_key = (
        f"raw/{date_path}/{event_id}.json"
    )

    archive = {
        "event_id": event_id,
        "received_at_utc": received_at.isoformat(),
        "payload": data
    }

    s3.put_object(
        Bucket=S3_BUCKET,
        Key=object_key,
        Body=json.dumps(
            archive,
            indent=2
        ).encode("utf-8"),
        ContentType="application/json"
    )

    logger.info("Saved to S3: %s", object_key)

    return object_key


# ==========================================
# MYSQL STORAGE
# ==========================================

def save_to_mysql(data, received_at):

    sql = """
        INSERT INTO sensor_readings (
            node_id,
            scenario,
            air_temperature_c,
            humidity_percent,
            reservoir_distance_cm,
            water_temperature_c,
            ph_value,
            ph_voltage_v,
            tds_ppm,
            received_at
        )
        VALUES (
            %s, %s, %s, %s, %s,
            %s, %s, %s, %s, %s
        )
    """

    values = (
        data["node_id"],
        data.get("scenario", "baseline"),
        data.get("air_temperature_c"),
        data.get("humidity_percent"),
        data.get("reservoir_distance_cm"),
        data.get("water_temperature_c"),
        data.get("ph_value"),
        data.get("ph_voltage_v"),
        data.get("tds_ppm"),
        received_at.replace(tzinfo=None)
    )

    connection = get_db_connection()

    try:
        with connection.cursor() as cursor:
            cursor.execute(sql, values)

        connection.commit()

        logger.info("Saved to MySQL successfully")

    except Exception:
        connection.rollback()
        raise

    finally:
        connection.close()


# ==========================================
# PROCESS INCOMING MQTT DATA
# ==========================================

def process_sensor_data(data):

    received_at = datetime.now(timezone.utc)

    validate_payload(data)

    logger.info(
        "Processing reading from %s",
        data["node_id"]
    )

    # Archive original sensor message.
    save_to_s3(data, received_at)

    # Store structured sensor measurements.
    save_to_mysql(data, received_at)

    logger.info("Sensor message processed successfully")


# ==========================================
# MQTT MESSAGE CALLBACK
# ==========================================

def on_message_received(topic, payload, **kwargs):

    logger.info("MQTT message received on %s", topic)

    try:
        data = json.loads(payload.decode("utf-8"))

        process_sensor_data(data)

    except (
        ValueError,
        UnicodeDecodeError,
        json.JSONDecodeError
    ) as error:

        logger.error("Invalid sensor payload: %s", error)

    except Exception:
        logger.exception("Cloud storage operation failed")


# ==========================================
# SHUTDOWN HANDLER
# ==========================================

def shutdown_handler(signum, frame):

    logger.info("Shutdown requested")
    stop_event.set()


signal.signal(signal.SIGINT, shutdown_handler)
signal.signal(signal.SIGTERM, shutdown_handler)


# ==========================================
# MQTT CONNECTION
# ==========================================

mqtt_connection = mqtt_connection_builder.mtls_from_path(
    endpoint=AWS_IOT_ENDPOINT,
    cert_filepath=CERT_PATH,
    pri_key_filepath=KEY_PATH,
    ca_filepath=CA_PATH,
    client_id=CLIENT_ID,
    clean_session=False,
    keep_alive_secs=30
)


# ==========================================
# MAIN APPLICATION
# ==========================================

def main():

    logger.info("Starting IoT Cloud Pipeline")

    logger.info("Connecting to AWS IoT Core...")

    mqtt_connection.connect().result(timeout=30)

    logger.info("Connected to AWS IoT Core")

    try:

        subscribe_future, packet_id = (
            mqtt_connection.subscribe(
                topic=TOPIC,
                qos=mqtt.QoS.AT_LEAST_ONCE,
                callback=on_message_received
            )
        )

        subscribe_future.result(timeout=30)

        logger.info("Subscribed to %s", TOPIC)

        logger.info("Listening for sensor data...")

        stop_event.wait()

    finally:

        logger.info("Disconnecting MQTT client")

        mqtt_connection.disconnect().result(timeout=10)

        logger.info("Pipeline stopped")


if __name__ == "__main__":
    main()
