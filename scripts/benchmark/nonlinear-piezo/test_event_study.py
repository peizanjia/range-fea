import unittest

from event_study import events, matches


class EventScoringTest(unittest.TestCase):
    def test_event_ordinal_is_right_boundary(self):
        self.assertEqual(events([True, True, False, False, True]), [(2, -1), (4, 1)])

    def test_match_tolerance_is_inclusive_and_directional(self):
        counts = matches([(10, -1), (12, 1)], [(8, -1), (12, -1), (14, 1)], 2)
        self.assertEqual(counts.tolist(), [2, 1, 0])
        self.assertEqual(matches([(10, -1)], [(10, 1)], 2).tolist(), [0, 1, 1])

    def test_one_prediction_cannot_match_several_events(self):
        counts = matches([(10, -1), (11, 1), (12, -1)], [(11, -1)], 2)
        self.assertEqual(counts.tolist(), [1, 0, 2])


if __name__ == "__main__":
    unittest.main()
