import unittest
from unittest.mock import patch

from autonomy.runtime.control import AutonomyControl
from implementations.vehicle.access import create_vehicle_access


class VehicleAccessTests(unittest.TestCase):
    def test_external_control_preserves_direction_and_vehicle_receipts(self):
        for provider, connection, boundary in (
            ("chase-sim", {"ws_url": "ws://example.test/ws"}, "chase_ws_input"),
            ("picar", {"base_url": "http://example.test"}, "donkey_http_input"),
        ):
            access = create_vehicle_access({"provider": provider, "connection": connection}, timeout_s=1)
            with (
                self.subTest(provider=provider),
                patch.object(access.car, "client") as client,
                patch.object(access.car, "prepare_for_external_control") as prepare,
            ):
                self.assertIs(access.control.acquire(), prepare.return_value)
                for throttle in (0.4, -0.4, 0.0):
                    receipt = access.control.write(AutonomyControl(steering=0.3, throttle=throttle))
                    self.assertEqual(receipt["boundary"], boundary)
                    self.assertEqual(receipt["action"], {
                        "forward": throttle > 0, "reverse": throttle < 0, "steering": 0.3,
                    })
                    self.assertEqual(receipt["throttle"], abs(throttle) if provider == "chase-sim" else throttle)
                client.reset_mock()
                access.control.release()
                self.assertEqual(client.mock_calls, [])
