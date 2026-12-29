import csv
from pathlib import Path

import pymysql
from dotenv import load_dotenv
import os

# Load existing database credentials
load_dotenv()

DB_HOST = os.getenv("DB_HOST")
DB_PORT = int(os.getenv("DB_PORT", "3306"))
DB_USER = os.getenv("DB_USER")
DB_PASSWORD = os.getenv("DB_PASSWORD")
DB_NAME = os.getenv("DB_NAME")

OUTPUT_FILE = Path("sensor_readings_export.csv")

# Connect securely to AWS RDS
connection = pymysql.connect(
    host=DB_HOST,
    port=DB_PORT,
    user=DB_USER,
    password=DB_PASSWORD,
    database=DB_NAME,
    ssl_ca=os.getenv("RDS_CA_PATH", "rds-global-bundle.pem"),
    ssl_verify_cert=True,
    ssl_verify_identity=True,
    cursorclass=pymysql.cursors.SSCursor,
)

try:
    with connection.cursor() as cursor:
        cursor.execute(
            "SELECT * FROM sensor_readings ORDER BY id"
        )

        columns = [
            description[0]
            for description in cursor.description
        ]

        with OUTPUT_FILE.open(
            "w", newline="", encoding="utf-8"
        ) as file:

            writer = csv.writer(file)
            writer.writerow(columns)

            count = 0

            for row in cursor:
                writer.writerow(row)
                count += 1

    print("CSV export completed!")
    print(f"Total records exported: {count}")
    print(f"File: {OUTPUT_FILE.resolve()}")

finally:
    connection.close()
