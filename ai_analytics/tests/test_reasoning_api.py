"""Security tests for POST /v1/reasoning/infer (auth, validation, payload limits).

Run from the repo root:   python -m unittest ai_analytics.tests.test_reasoning_api -v
Requires: fastapi, pydantic, PyMySQL, python-dotenv and httpx (for TestClient).
Uses dummy environment values; it never connects to MySQL.
"""
import os
import unittest

SECRET = "x" * 40
os.environ.setdefault("AI_DB_NAME", "test_db")
os.environ.setdefault("AI_DB_USER", "ai_reader")
os.environ.setdefault("AI_DB_PASSWORD", "test_password")
os.environ["AI_INTERNAL_SERVICE_SECRET"] = SECRET

try:
    from fastapi.testclient import TestClient
    from ai_analytics.app import app
    AVAILABLE = True
except Exception as exc:  # pragma: no cover
    AVAILABLE = False
    SKIP_REASON = str(exc)

URL = "/v1/reasoning/infer"
GOOD = {"facts": [{"id": "transfer_failed", "origin": "user_statement"},
                  {"id": "transfer_to_self", "origin": "user_statement"}]}
H = {"X-Internal-Secret": SECRET}


@unittest.skipUnless(AVAILABLE, "FastAPI test dependencies are not installed")
class TestReasoningEndpoint(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.client = TestClient(app)  # no lifespan: MySQL is never touched

    def test_missing_secret_rejected(self):
        self.assertEqual(self.client.post(URL, json=GOOD).status_code, 401)

    def test_wrong_secret_rejected(self):
        self.assertEqual(self.client.post(URL, json=GOOD, headers={"X-Internal-Secret": "y" * 40}).status_code, 401)

    def test_auth_checked_before_validation(self):
        self.assertEqual(self.client.post(URL, json={"junk": 1}).status_code, 401)

    def test_valid_request(self):
        r = self.client.post(URL, json=GOOD, headers=H)
        self.assertEqual(r.status_code, 200)
        body = r.json()
        self.assertTrue(body["success"])
        self.assertEqual(body["inferred_facts"], ["self_transfer_not_supported"])
        self.assertEqual(body["applied_rules"], ["R3"])

    def test_unknown_fact_rejected(self):
        bad = {"facts": [{"id": "not_a_fact", "origin": "user_statement"}]}
        self.assertEqual(self.client.post(URL, json=bad, headers=H).status_code, 422)

    def test_sql_like_identifier_rejected(self):
        bad = {"facts": [{"id": "x'; DROP TABLE users;--", "origin": "user_statement"}]}
        self.assertEqual(self.client.post(URL, json=bad, headers=H).status_code, 422)

    def test_wrong_origin_rejected(self):
        bad = {"facts": [{"id": "stop_loss_missing", "origin": "user_statement"}]}
        self.assertEqual(self.client.post(URL, json=bad, headers=H).status_code, 422)

    def test_user_id_and_extra_fields_forbidden(self):
        self.assertEqual(self.client.post(URL, json={**GOOD, "user_id": "USR-1"}, headers=H).status_code, 422)
        extra = {"facts": [{"id": "transfer_failed", "origin": "user_statement", "sql": "SELECT 1"}]}
        self.assertEqual(self.client.post(URL, json=extra, headers=H).status_code, 422)

    def test_too_many_facts_rejected(self):
        many = {"facts": [{"id": "transfer_failed", "origin": "user_statement"}] * 21}
        self.assertEqual(self.client.post(URL, json=many, headers=H).status_code, 422)

    def test_oversized_payload_rejected(self):
        big = {"facts": [{"id": "transfer_failed", "origin": "user_statement"}], "pad": "a" * 10000}
        self.assertEqual(self.client.post(URL, json=big, headers=H).status_code, 413)

    def test_empty_fact_list_rejected(self):
        self.assertEqual(self.client.post(URL, json={"facts": []}, headers=H).status_code, 422)


    def test_knowledge_agent_tell_ask_tell_cycle(self):
        body = {"facts": [
            {"id": "limit_buy_order", "origin": "user_statement"},
            {"id": "market_price_above_limit", "origin": "user_statement"},
        ]}
        response = self.client.post("/v1/agent/step", json=body, headers=H)
        self.assertEqual(response.status_code, 200)
        result = response.json()
        self.assertIn("limit_buy_waiting_for_price", result["inferred_facts"])
        self.assertEqual(
            [step["operation"] for step in result["agent_cycle"]["steps"]],
            ["TELL", "ASK", "TELL"],
        )
        self.assertFalse(result["agent_cycle"]["action_executed"])

    def test_knowledge_agent_rejects_asserted_conclusion(self):
        body = {"facts": [{"id": "limit_buy_waiting_for_price", "origin": "user_statement"}]}
        self.assertEqual(self.client.post("/v1/agent/step", json=body, headers=H).status_code, 422)

    def test_logic_entailment_endpoint(self):
        body = {"knowledge": ["P", "P => Q"], "query": "Q"}
        response = self.client.post("/v1/logic/entails", json=body, headers=H)
        self.assertEqual(response.status_code, 200)
        result = response.json()
        self.assertTrue(result["model_checking"]["entailed"])
        self.assertTrue(result["proof_by_contradiction"]["entailed"])
        self.assertTrue(result["theorem_proof"]["proven"])

    def test_logic_endpoint_rejects_malformed_sentence(self):
        body = {"knowledge": ["P AND"], "query": "Q"}
        self.assertEqual(self.client.post("/v1/logic/entails", json=body, headers=H).status_code, 422)


if __name__ == "__main__":
    unittest.main()