import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "experiments"))
from sherman.run_sherman import Trial, trials


class TestShermanRunner(unittest.TestCase):
    def test_sweep_rotates_backends_and_workloads(self):
        plan = list(trials(["mu", "handoff"], ["hot", "zipf"], 2, 28800, 1000))
        self.assertEqual([trial.name for trial in plan], [
            "mu-28800", "handoff-28801", "zipf-mu-28802", "zipf-handoff-28803",
            "zipf-handoff-28804", "zipf-mu-28805", "handoff-28806", "mu-28807",
        ])

    def test_rejects_ports_that_leave_no_room_for_bootstrap(self):
        with self.assertRaisesRegex(ValueError, "trial ports"):
            list(trials(["mu", "handoff"], ["zipf"], 1, 65435, 1000))

    def test_launcher_is_beside_the_python_runner(self):
        command = Trial("handoff", "zipf", 28800, 1000).command()
        self.assertEqual(pathlib.Path(command[1]).parent, ROOT / "experiments" / "sherman")
        self.assertEqual(command[2:], ["handoff", "28800", "1000", "zipf"])
