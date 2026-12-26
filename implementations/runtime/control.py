"""Send normalized control through a vehicle's external drive input."""
from __future__ import annotations

from autonomy.runtime.control import AutonomyControl
from autonomy.vehicle import CarInterface, VehicleAction


class VehicleControlTarget:
    def __init__(self, car: CarInterface) -> None:
        self.car = car

    def acquire(self) -> dict[str, object]:
        return self.car.prepare_for_external_control()

    def write(self, control: AutonomyControl) -> dict[str, object]:
        return self.car.execute_action(
            VehicleAction(
                forward=control.throttle > 0,
                reverse=control.throttle < 0,
                steering=control.steering,
            ),
            throttle=abs(control.throttle),
        )

    def release(self) -> None:
        # ControlExecution already sent idle. Leave that input selected so
        # Chase's built-in chaser cannot resume movement after a stop.
        pass
