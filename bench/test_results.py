"""计时和集合核验的反例，独立于服务端和实验数据库。"""
import unittest

from results import distribution, reconcile


class Results(unittest.TestCase):
    def setUp(self):
        self.sends = [
            dict(sender="7", cid="a", uid="2", sent_ns=100, stored_ns=170, mid="42"),
            dict(sender="8", cid="a", uid="2", sent_ns=110, stored_ns=140, mid="41"),
        ]
        self.sql = dict(messages=[("7", "a", "2", "42"), ("8", "a", "2", "41")],
                        inbox=[("2", 1, "42"), ("2", 2, "41")], heads={"2": 2})
        self.local = dict(inbox=list(self.sql["inbox"]), heads={"2": 2})
        self.times = {("2", "42"): 150, ("2", "41"): 200}

    def check(self):
        return reconcile(self.sends, self.sql, self.local, self.times)

    def test_reverse_mid_and_early_landing(self):
        self.assertEqual(self.check()["issues"], {})
        self.assertEqual([s["landed_ns"] for s in self.sends], [150, 200])

    def test_equal_totals_hide_duplicate_and_loss(self):
        self.local["inbox"][1] = ("2", 2, "42")
        issues = self.check()["issues"]
        self.assertEqual(issues["local_duplicate"], 1)
        self.assertEqual(issues["local_missing"], 1)

    def test_unexpected_recipient(self):
        self.sql["inbox"].append(("3", 1, "42"))
        self.assertEqual(self.check()["issues"]["sql_extra"], 1)

    def test_false_ack_and_wrong_mapping(self):
        self.sends[0]["mid"] = "41"
        self.sql["messages"].pop()
        self.assertEqual(self.check()["issues"]["ack_mismatch"], 2)

    def test_gap_and_stale_cursor(self):
        self.sql["inbox"][1] = ("2", 3, "41")
        self.local["heads"]["2"] = 1
        issues = self.check()["issues"]
        self.assertTrue(issues["sql_gap"])
        self.assertTrue(issues["local_gap"])

    def test_swapped_sequence(self):
        self.local["inbox"] = [("2", 1, "41"), ("2", 2, "42")]
        self.assertTrue(self.check()["issues"]["seq_mismatch"])

    def test_unknown_committed(self):
        self.sends[0].update(stored_ns=None, mid=None)
        report = self.check()
        self.assertEqual(report["unknown_committed"], 1)
        self.assertIsNone(self.sends[0]["stored_ns"])
        self.assertEqual(self.sends[0]["landed_ns"], 150)

    def test_no_tail_for_small_samples(self):
        self.assertIsNone(distribution([])["p50_ms"])
        self.assertIsNone(distribution([1] * 19)["p95_ms"])
        self.assertIsNone(distribution([1] * 99)["p99_ms"])
        self.assertEqual(distribution([i * 10**6 for i in range(100)])["p99_ms"], 98)


if __name__ == "__main__":
    unittest.main()
