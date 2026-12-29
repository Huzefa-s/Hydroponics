import json
import os
from dotenv import load_dotenv
import boto3
from datetime import datetime, timezone

load_dotenv()

BUCKET_NAME = os.environ["S3_BUCKET"]
AWS_REGION = os.environ["AWS_REGION"]

# Simulated sensor readings
sensor_data = {
    "node_id": "ESP32_TEST",
    "scenario": "simulation",
    "air_temperature_c": 28.5,
    "humidity_percent": 65.2,
    "reservoir_distance_cm": 12.8,
    "water_temperature_c": 26.4,
    "ph_value": 7.2,
    "ph_voltage_v": 2.414,
    "tds_ppm": 325.5,
    "received_at": datetime.now(timezone.utc).isoformat()
}

s3 = boto3.client("s3", region_name=AWS_REGION)

object_key = "raw/test_sensor_data.json"

try:
    s3.put_object(
        Bucket=BUCKET_NAME,
        Key=object_key,
        Body=json.dumps(sensor_data, indent=2).encode("utf-8"),
        ContentType="application/json"
    )

    print("Successfully uploaded sensor data to S3!")
    print(f"S3 location: s3://{BUCKET_NAME}/{object_key}")

except Exception as e:
    print(f"S3 upload failed: {e}")
