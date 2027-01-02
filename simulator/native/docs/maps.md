# Make and vary your own maps

A map is one JSON file with a room, its objects and light, the start, the car
and its camera. You can write it from nothing with a program, or edit it on a
plan in [Chase Lab](lab.md). Both use the same file, and so do
[checks](check.md), [lockstep drives](lockstep.md),
[comparisons](compare.md) and the live server. Every recording contains its
whole map, so a later edit never changes an old result.

## Write a map with a program

[Build](../README.md#build-and-run) the tools from the repository root. `new`
prints an empty room with four walls and a car. It needs no other map.

```sh
build=simulator/native/build
cmake -S simulator/native -B "$build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$build" --target native-sim-map native-sim-check native-sim-lockstep native-sim-replay
"$build/native-sim-map" new workshop --columns 6 --rows 5 > workshop.json
"$build/native-sim-map" objects --picture objects.jpg
```

`objects` lists what you can place, with sizes, and the names of all
materials. [All fields](#fields) have their limits, units and defaults below.
`native-sim-map fields` prints the same table.

```sh
python3 - <<'END'
import json
scene = json.load(open("workshop.json"))
scene["map"]["obstacles"].append({
    "id": "crate", "x": 0.5, "z": 0.2, "width": 0.5, "depth": 0.4, "height": 0.5,
    "rotationRadians": 0.3, "boundary": False})
scene["map"]["instances"] += [
    {"id": "sofa", "asset": "studio-sofa", "x": -1.5, "z": -1.8, "rotationRadians": 0},
    {"id": "cone", "asset": "slalom", "x": 1.4, "z": 0.9, "rotationRadians": 0,
     "motion": {"massKg": 2.8, "friction": 0.66}}]
scene["camera"]["height"] = 0.2
json.dump(scene, open("workshop.json", "w"), indent=2)
END
"$build/native-sim-check" workshop.json
"$build/native-sim-map" show workshop.json --picture plan.jpg
```

The check loads the map and tries the start. It reports field errors together,
including their locations and the expected values. The field table check stops
listing errors at 100. Fix JSON syntax and patch errors first, then run it again.

```text
error    workshop
  error    map.obstacles[4].width (crate) must be a number from 0.001 to 2000 U, not 0
  error    vehicle.maxSteeringAngleRadians must be a number from 0 to 1.22173 rad, not 35
  error    Unknown asset: sofa in map.instances[0]. Similar: studio-sofa
```

`show` measures the map: the size and turning radius of the car, the space
around its start, where every object begins and ends, and which ones overlap.
`plan.jpg` shows the same from above with names and a grid. Both are for you
and the evaluator. Keep them away from a policy, which gets only images and
time.

Lengths are in map units (U), roughly metres. X grows to the east and Z to
the south, with (0, 0) in the middle of the room. Objects turn
counterclockwise from above. A heading of 0 faces east and −π/2 north.

## Change one thing and keep the rest

A patch names the fields that differ. It reaches one object by its `id`, so
the crate can move or go away while everything else stays as it is.

```sh
cat > crate.json <<'END'
{"version": 1, "factors": {"crate": {
  "there": {},
  "closer": {"patch": {"map": {"obstacles": {"crate": {"x": 0.3, "z": 0.5}}}}},
  "gone": {"patch": {"map": {"obstacles": {"crate": {"remove": true}}}}}}}}
END
"$build/native-sim-check" workshop.json --plan crate.json --output crate
```

`crate/maps/` has a complete map for each condition. They differ only in the
crate. Drive one for a second with full throttle, and replay the tape to see
whether the car touched anything.

```sh
printf '%s\n' '{"type":"observe"}' \
  '{"type":"act","frameIndex":0,"steps":60,"motion":"forward","steering":0,"throttle":1}' |
  "$build/native-sim-lockstep" crate/maps/workshop,crate=closer.json --tape closer.json > images.bin
"$build/native-sim-replay" closer.json
```

A [program](lockstep.md) answers each image with the next command in the same
way. Hand the whole check to a [policy comparison](compare.md) to run several
of them on every condition.

The same patches work with `native-sim-lockstep`, such as
`--patch '{"map":{"instances":{"cone":{"x":1}}}}'`. An `id` that the map does
not have, or has twice, is an error that lists the known ones. A patch cannot
add objects. Put the object in the map, and remove it in the level without it.
Lists without IDs, such as lamps, are replaced as a whole.

To try the same car in other maps, print it as a patch. It contains the
vehicle, camera, drive model, motor lag and step rate, and nothing about the
room.

```sh
car=$("$build/native-sim-map" car workshop.json)
"$build/native-sim-check" simulator/native/maps/s*.json --patch "$car"
```

## Edit on the desktop

Start Chase Lab and choose **Edit a map**, or open a file directly. A name
that does not exist yet begins as an empty room.

```sh
"$build/chase-lab" --edit workshop.json
```

The plan shows the map from above, cut at 1 U, so that a ceiling does not
hide the room. Thin lines are the solids that the car runs into. Drag an
object or the car to move it, its yellow dot to turn it and the corners of a
box to resize it. Positions snap to 0.05 U and angles to 15°, unless you hold
Shift. The panels on the right change the room, the selected object, the car
and the camera. Lengths are in U, angles in degrees and speeds in U/s. The
file keeps its own units.

| Key | Action |
| --- | --- |
| A, B | Add an object from the catalog, or a box |
| N, [ and ], Ctrl/Cmd+D, Del | Select the next object, turn it, duplicate it, delete it |
| Tab, up/down, left/right | Change the panel, choose a value, change it by one step |
| Enter, or a digit | Type a value. Enter sets it, Esc keeps the old one |
| Ctrl/Cmd+Z, Ctrl/Cmd+Y | Undo and redo. A whole drag is one change |
| Wheel, drag on the floor, F | Zoom, move the view, show the whole room |
| G | Show the start camera in standard or [PiCar](camera.md#picar-rendering) rendering |
| R | Drive this map. Esc comes back to the editor |
| Ctrl/Cmd+S, Esc | Save, leave. Esc asks if there are unsaved changes |

The editor refuses a value outside its limits and says what it takes. The car
is green where it fits and red where it does not, together with the object in
the way. You can save such a map, but not drive it. Warnings below the plan
come from the same check as `native-sim-check`, and the camera picture is the
first one of a lockstep drive.

Saving writes only the scenario file. The bundled maps always open as a copy,
which goes to `maps/` in the runs directory, and the list under **Edit a map**
shows it from then on. Your own file is saved in place. The editor compares
the file with the bytes it opened or last saved and refuses to replace a
changed file. This check does not lock the file against concurrent writers.
Give the map a new name in the Room panel to keep both versions. Saving
preserves untouched values but can change field order and line breaks.

Use UTF-8 JSON with unique keys. The editor, map tool, check and lockstep
reader accept files up to 1 MiB and nesting up to 32 levels. A map can hold
1,000 boxes and catalog objects in total. New files use the scenario name
with a `.json` extension. Use up to 100 letters, digits or `_ . - +`, starting
with a letter, digit or underscore.

## Good to know

- `ok` from the check means that the map loads and the start works. It does not
  mean that a route is possible.
- Two objects can share a place. `show` lists such pairs under `overlaps`.
- A warning `names` or `outside` in the check points to two objects with one
  `id`, or an object that the car can never reach.
- The size of the car follows `vehicle.radius`. The wheelbase only changes how
  it turns. The camera mast adds to its height if the camera is above the body.
- The room is solid at its edge. Walls straddle it, like in the bundled maps.
  In the editor they move along with the size of the room.
- Assets come from the simulator. A map cannot bring its own. See
  [extension points](../README.md#native-layout-and-extension-points) for new
  ones.

## Fields

`[]` stands for each entry of a list. *Optional* fields without a default
change nothing when they are missing.

| Field | Value | Default | Meaning |
| --- | --- | --- | --- |
| `scenarioId` | text, not empty | required | Name of the scenario in recordings |
| `fps` | 1 to 1000 Hz | required | Simulation steps per second |
| `map` | object | required | Room, objects and light |
| `map.columns` | 1 to 1000 U | required | Width of the room, centered on x = 0 |
| `map.rows` | 1 to 1000 U | required | Depth of the room, centered on z = 0 |
| `map.obstacles[]` | list, 0 to 1000 entries | optional | Boxes and walls. Required without instances |
| `map.obstacles[].id` | text | required | Name in messages and patches. Use each name once |
| `map.obstacles[].x` | -1000 to 1000 U | required | Center, east is positive |
| `map.obstacles[].z` | -1000 to 1000 U | required | Center, south is positive |
| `map.obstacles[].width` | 0.001 to 2000 U | required | Extent along x before the rotation |
| `map.obstacles[].depth` | 0.001 to 2000 U | required | Extent along z before the rotation |
| `map.obstacles[].height` | 0.001 to 1000 U | required | From the floor up |
| `map.obstacles[].rotationRadians` | -6.28318 to 6.28318 rad | required | Counterclockwise from above |
| `map.obstacles[].boundary` | true or false | required | true for the wall material, false for the obstacle material |
| `map.instances[]` | list, 0 to 1000 entries | optional | Objects of the catalog |
| `map.instances[].id` | text | required | Name in messages and patches. Use each name once |
| `map.instances[].asset` | text | required | Object of the catalog. native-sim-map objects lists them |
| `map.instances[].x` | -1000 to 1000 U | required | Center, east is positive |
| `map.instances[].z` | -1000 to 1000 U | required | Center, south is positive |
| `map.instances[].rotationRadians` | -6.28318 to 6.28318 rad | required | Counterclockwise from above |
| `map.instances[].material` | text | optional | Material for every part |
| `map.instances[].color` | [R, G, B], 0 to 255 | optional | RGB color for every part, keeping the texture |
| `map.instances[].motion` | object | optional | Makes the object movable while fidelity.objectMotion is on |
| `map.instances[].motion.massKg` | 0.02 to 50 kg | required | Mass of a loose object |
| `map.instances[].motion.friction` | 0.05 to 1.5 | required | Friction coefficient |
| `map.light` | object | optional | Lamps and daylight |
| `map.light.lux` | 1 to 100000 lux | `300` | Illuminance on white. Only PiCar rendering exposes for it |
| `map.light.ambient` | 0 to 4 | optional | Light from everywhere |
| `map.light.directionals[]` | list, 1 to 8 entries | optional | Distant lights such as the sun |
| `map.light.directionals[].direction` | object | `{"x": -0.5, "y": 1, "z": 0.25}` | Points to the light |
| `map.light.directionals[].direction.x` | -1000 to 1000 U | required | East |
| `map.light.directionals[].direction.y` | 0.001 to 1000 U | required | Up, towards the light |
| `map.light.directionals[].direction.z` | -1000 to 1000 U | required | South |
| `map.light.directionals[].intensity` | 0 to 4 | `1` | Brightness |
| `map.light.directionals[].shadowStrength` | 0 to 1 | `0.7272727272727273` | 0 for no shadow |
| `map.light.directionals[].shadowSoftness` | 0 to 1 | `0.002` | Width of the edge of a shadow |
| `map.light.points[]` | list, 0 to 8 entries | optional | Lamps |
| `map.light.points[].position` | object | required | Place of the lamp |
| `map.light.points[].position.x` | -1000 to 1000 U | required | East is positive |
| `map.light.points[].position.y` | 0 to 1000 U | required | Height |
| `map.light.points[].position.z` | -1000 to 1000 U | required | South is positive |
| `map.light.points[].color` | [R, G, B], 0 to 255 | `[255, 255, 255]` | RGB color of the light |
| `map.light.points[].intensity` | 0 to 16 | `1` | Brightness |
| `map.light.points[].range` | 0.01 to 100 U | `4` | Distance at which the light has faded |
| `map.light.points[].shadowStrength` | 0 to 1 | `1` | 0 for no shadow |
| `map.light.points[].shadowSoftness` | 0 to 1 U | `0` | Half the width of the lamp |
| `map.light.contactStrength` | 0 to 1 | `0` | Darkening where surfaces meet |
| `map.light.direction` | object | optional | Short form for a single light without ambient, directionals, points or contactStrength |
| `map.light.direction.x` | -1000 to 1000 U | required | East |
| `map.light.direction.y` | 0.001 to 1000 U | required | Up, towards the light |
| `map.light.direction.z` | -1000 to 1000 U | required | South |
| `map.light.shadowStrength` | 0 to 1 | optional | Short form only |
| `map.light.shadowSoftness` | 0 to 1 | optional | Short form only |
| `map.floorMaterial` | text | `"floor"` | Material of the floor |
| `spawn` | object | required | Where the car starts |
| `spawn.x` | -1000 to 1000 U | required | Center of the car |
| `spawn.z` | -1000 to 1000 U | required | Center of the car |
| `spawn.headingRadians` | -6.28318 to 6.28318 rad | required | 0 faces east, -1.5708 north, 1.5708 south |
| `vehicle` | object | required | The car |
| `vehicle.speedUnitsPerFrame` | 0 to 10 U/step | required | Distance per step at full throttle with the ideal drive model |
| `vehicle.wheelbase` | 0.001 to 10 U | required | Distance between the axles. Longer turns wider |
| `vehicle.radius` | 0.001 to 10 U | required | Size of the car. The body is 1.31 x 1.81 times this |
| `vehicle.maxSteeringAngleRadians` | 0 to 1.22173 rad | required | Angle of the front wheels at full lock |
| `camera` | object | required | The front camera |
| `camera.height` | 0.001 to 10 U | required | Lens above the floor |
| `camera.pitchDownRadians` | -1.56079 to 1.56079 rad | required | 0 looks ahead, positive looks down |
| `camera.verticalFovDegrees` | 10 to 150 deg | required | Vertical field of view of the normal lens |
| `camera.near` | 0.001 to 10 U | required | Closest visible distance |
| `camera.far` | 0.002 to 2000 U | required | Farthest visible distance, beyond near |
| `camera.barrelDistortion` | 0 to 0.5 | required | Curvature of the normal lens |
| `camera.vignette` | 0 to 1 | required | Darker corners |
| `camera.fisheyeFovDegrees` | 0 to 170 deg | `0` | Horizontal field of a fisheye lens from 40, which replaces the normal lens. 0 for none |
| `materials` | object | required | Basic colors and grain |
| `materials.floor` | [R, G, B], 0 to 255 | required | RGB color of the plain floor |
| `materials.obstacle` | [R, G, B], 0 to 255 | required | RGB color of boxes |
| `materials.wall` | [R, G, B], 0 to 255 | required | RGB color of walls |
| `materials.seed` | whole number, 0 to 4294967295 | required | Selects the texture grain and PiCar sensor noise |
| `materials.textureScale` | 0.01 to 100 | required | Size of the grain |
| `fidelity` | object | optional | Floor, drive model and delays |
| `fidelity.floorTexture` | `map`, `plain`, `wood`, `carpet` | `"map"` | Look of the floor. map keeps map.floorMaterial |
| `fidelity.raisedFloor` | true or false | `false` | A low platform ahead of the spawn |
| `fidelity.startupLagMs` | 0 to 5000 ms | `0` | Delay before the motor engages |
| `fidelity.driveModel` | `ideal`, `rc` | `"ideal"` | ideal moves at once, rc adds motor, servo and grip |
| `fidelity.objectMotion` | true or false | `false` | Objects with a motion entry move when hit |
| `fidelity.rc` | object | optional | Tuning of the rc drive model |
| `fidelity.rc.fullSpeed` | 0 to 25 U/s | `2.22` | Forward speed at full throttle, 0 or from 0.01 |
| `fidelity.rc.reverseRatio` | 0.05 to 1 | `0.6` | Reverse speed as a share of forward speed |
| `fidelity.rc.acceleration` | 0.01 to 100 U/s2 | `5` | From rest at full throttle |
| `fidelity.rc.brakeDeceleration` | 0 to 100 U/s2 | `8` | Added by a full opposing command |
| `fidelity.rc.coastDeceleration` | 0.01 to 50 U/s2 | `0.65` | Rolling resistance |
| `fidelity.rc.drag` | 0 to 20 1/s | `1.4` | Speed loss in proportion to speed |
| `fidelity.rc.deadband` | 0 to 0.9 | `0.06` | Throttle below this does nothing |
| `fidelity.rc.reverseDelaySeconds` | 0 to 5 s | `0.12` | Rest before changing direction |
| `fidelity.rc.servoRate` | 0.01 to 100 1/s | `5` | Steering travel per second, 1 is from center to lock |
| `fidelity.rc.servoTimeSeconds` | 0 to 2 s | `0.055` | Settling time of the steering |
| `fidelity.rc.lateralAcceleration` | 0.01 to 100 U/s2 | `4.5` | Grip in turns. Less turns wider at speed |
| `tour` | object | optional | Another start for the camera tour |
| `tour.x` | -1000 to 1000 U | required | Center of the car |
| `tour.z` | -1000 to 1000 U | required | Center of the car |
| `tour.headingRadians` | -6.28318 to 6.28318 rad | required | As in spawn |
| `tour.steering` | -1 to 1 | required | Constant steering, left is positive |
