import csv
import io
import json
import unittest
from datetime import datetime, timezone

from app import create_app


class FakeTableClient:
    def __init__(self, entities):
        self.entities = entities
        self.query_filter = None

    def query_entities(self, query_filter, results_per_page):
        self.query_filter = query_filter
        return iter(self.entities)


def entity(session_id, seq, timestamp, payload, **columns):
    row = {
        "PartitionKey": "hab",
        "RowKey": f"{9_999_999_999_999 - seq:013d}_device_{seq}",
        "SessionId": float(session_id),
        "Seq": seq,
        "PacketKind": payload.get("pkt", "telemetry"),
        "EnqueuedTimeUtc": datetime.fromisoformat(timestamp.replace("Z", "+00:00")),
        "RawPayload": json.dumps(payload),
    }
    row.update(columns)
    return row


class DashboardTests(unittest.TestCase):
    def setUp(self):
        self.rows = [
            entity(
                3,
                10,
                "2026-11-30T18:00:00Z",
                {"pkt": "telemetry", "session_id": 3, "seq": 10, "alt_m": 1200},
                AltitudeM=1200.0,
            ),
            entity(
                4,
                20,
                "2026-11-30T18:10:00Z",
                {"pkt": "telemetry", "session_id": 4, "seq": 20, "alt_m": 2000},
                AltitudeM=2000.0,
            ),
            entity(
                4,
                21,
                "2026-11-30T18:11:00Z",
                {
                    "pkt": "position",
                    "session_id": 4,
                    "seq": 21,
                    "pos": "last_known",
                    "last_lat": 40.82,
                    "last_lon": -96.70,
                    "last_alt_m": 2010,
                },
            ),
        ]
        self.table = FakeTableClient(self.rows)
        self.client = create_app(self.table).test_client()

    def test_dashboard_page_renders(self):
        response = self.client.get("/")

        self.assertEqual(response.status_code, 200)
        self.assertIn(b"HAB Telemetry", response.data)

    def test_api_selects_latest_session_and_uses_last_known_gps(self):
        response = self.client.get("/api/telemetry?hours=24")

        self.assertEqual(response.status_code, 200)
        result = response.get_json()
        self.assertEqual(result["selected_session"], "4")
        self.assertEqual(len(result["records"]), 2)
        self.assertEqual(result["records"][-1]["latitude"], 40.82)
        self.assertEqual(result["records"][-1]["longitude"], -96.7)
        self.assertIn("PartitionKey eq 'hab'", self.table.query_filter)
        self.assertIn("RowKey le '", self.table.query_filter)

    def test_csv_exports_matching_storage_rows_in_chronological_order(self):
        response = self.client.get("/api/export.csv?session_id=4&hours=24")

        self.assertEqual(response.status_code, 200)
        exported = list(csv.DictReader(io.StringIO(response.get_data(as_text=True))))
        self.assertEqual(len(exported), 2)
        self.assertEqual([row["Seq"] for row in exported], ["20", "21"])
        self.assertEqual(json.loads(exported[1]["RawPayload"])["pos"], "last_known")
        self.assertEqual(exported[1]["PartitionKey"], "hab")

    def test_invalid_history_window_is_rejected_without_querying_storage(self):
        response = self.client.get("/api/telemetry?hours=999")

        self.assertEqual(response.status_code, 400)
        self.assertIsNone(self.table.query_filter)

    def test_invalid_raw_payload_is_reported_without_dropping_stored_fields(self):
        bad_row = dict(self.rows[1], RawPayload="{bad json")
        table = FakeTableClient([bad_row])
        client = create_app(table).test_client()

        response = client.get("/api/telemetry?hours=24")

        self.assertEqual(response.status_code, 200)
        result = response.get_json()
        self.assertEqual(result["malformed_records"], 1)
        self.assertEqual(result["records"][0]["altitude_m"], 2000.0)


if __name__ == "__main__":
    unittest.main()
