# Hydroponics IoT Monitoring

An ESP32 based hydroponics monitoring project that collects sensor readings and sends them to AWS IoT Core. Python services consume MQTT messages, store readings in Amazon RDS and Amazon S3, and send Telegram alerts. Grafana was hosted on EC2 for visualization.

## Project files

| File | Purpose |
| --- | --- |
| `esp32/Hydroponic_AWS.ino` | ESP32 sensor collection and MQTT publishing |
| `iot_pipeline.py` | Processes incoming readings and writes to RDS and S3 |
| `mqtt_subscriber.py` | Displays incoming MQTT messages |
| `telegram_alerts.py` | Sends Telegram notifications for sensor alerts |
| `export_csv.py` | Exports database readings to CSV |
| `test_s3.py` | Uploads a sample reading to S3 |
| `requirements.txt` | Python dependencies |

## Data flow

The ESP32 publishes readings to AWS IoT Core over MQTT. The Python pipeline on EC2 receives messages and stores readings in RDS and S3. Grafana on EC2 provides the visualization layer. The alert subscriber sends notifications through Telegram.

## Python setup

1. Create a Python virtual environment and activate it.
2. Install dependencies with `pip install -r requirements.txt`.
3. Copy `.env.example` to `.env` and fill in the values for your deployment.
4. Supply the certificate files referenced by the configured paths and the RDS CA bundle. Set `RDS_CA_PATH` if the bundle is stored elsewhere.
5. Run the relevant script with Python, for example `python iot_pipeline.py`.

The Telegram subscriber also reads its settings from `.env`. The sample S3 script writes an object to the configured bucket when run.

## ESP32 setup

Open the sketch in Arduino IDE with ESP32 board support. The sketch uses WiFi, WiFiClientSecure, PubSubClient, DHT, OneWire and DallasTemperature. It expects a local `esp32/secrets.h` containing the WiFi and AWS IoT settings referenced by the sketch. Configure the sensor pins and calibration constants for your hardware.

## AWS components

The deployment used AWS IoT Core for messaging, EC2 for the Python services and Grafana, RDS for relational storage, and S3 for JSON objects. A Lambda function was also part of the AWS deployment. Its source and trigger configuration are not included in this repository. Grafana dashboards and provisioning files are not included either.

This repository contains application source. AWS resources and their configuration must be provisioned separately. The example configuration contains placeholders for deployment values. Runtime data exports and local configuration are excluded from Git.

## Project report

Read the [Hydroponics IoT milestone report](IOT_Hydroponics.pdf) for the architecture, implementation, and recorded results. Personal details were removed for public sharing.
