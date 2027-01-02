# Check maps under chosen conditions

`native-sim-check` shows which maps work with this simulator, under which
conditions, and what the front camera sees first. It loads each map, tests
whether the car fits and can move, and captures the same images that a
[lockstep drive](lockstep.md) would get. It checks starts. It never says that
a route can be driven.

## Try it

From the repository root, [build](../README.md#build-and-run) the tool and
pass it some maps.

```sh
cmake -S simulator/native -B simulator/native/build -DCMAKE_BUILD_TYPE=Release
cmake --build simulator/native/build --target native-sim-check native-sim-lockstep
check=simulator/native/build/native-sim-check
"$check" simulator/native/maps/*.json
```

Every map gets a line with `ok`, `warning` or `error` and the reasons. A bad
map never stops the others. Nothing is saved without `--output`. The
[example plan](../tools/example-plan.json) tries two maps with five factors
in 64 combinations.

```sh
"$check" --plan simulator/native/tools/example-plan.json --output checks
```

Open `checks/overview-1.jpg` first. It shows each different picture once,
with the conditions that lead to it. With the [packaged
app](lab.md#research-without-a-source-checkout), use
`"$app" native-sim-check` as the command.

## Write a plan

A plan names factors and the levels of each one. This one can go with any maps.

```sh
cat > light.json <<'END'
{
  "version": 1,
  "common": {"image": {"rendering": "picar"}},
  "factors": {
    "light": {
      "supplied": {},
      "dim": {"patch": {"map": {"light": {"lux": 12}}}}
    },
    "mount": {
      "level": {"patch": {"camera": {"pitchDownRadians": 0.0}}},
      "down": {"patch": {"camera": {"pitchDownRadians": 0.3}}}
    }
  }
}
END
"$check" simulator/native/maps/s*.json --plan light.json --output light
```

- `patch` changes the map, with the same rules and [fields](lockstep.md#vary-a-map)
  as `--patch` in a lockstep drive. That covers texture seed, light, mounting,
  lens, spawn, motor lag, drivetrain and [single objects by
  ID](maps.md#change-one-thing-and-keep-the-rest). `{}` keeps the map as
  supplied.
- `image` sets `width` (80–640 whole pixels), `height` (60–480 whole pixels),
  `quality` (0.4–0.9) or `rendering` (`standard`, `picar`, `picar-v1`). The
  defaults match lockstep at 320 × 240, quality 0.8 and standard rendering.
- `common` applies to every case. So do `--patch`, `--width`, `--height`,
  `--quality` and `--camera-rendering` on the command line. Repeated
  `--patch` arguments merge in order, as in lockstep.
- `maps` can name the maps in the plan, as in the example plan. Paths are
  relative to the plan. Use it when two files have the same name.

Two factors can never set the same field, and neither can a factor and
`common`. One cannot change an object that the other removes, either. The
check refuses such a plan before it runs anything, and names the field. Names can use letters, digits and `_ . - +`. They must still differ
when case is ignored. Map names must start with a letter, digit or underscore.
A saved case can also have commas and equals signs in its map name.

## Choose the cases

The name of a case lists the map and its levels, sorted by factor, such as
`studio,light=dim,mount=down`. It stays the same when a plan gets more levels
or a new order. A factor that is left out keeps the map as supplied.

| Option | Cases |
| --- | --- |
| None | Every combination, in the order of the plan |
| `--one-at-a-time` | Each map as supplied, then with one level at a time |
| `--case NAME` | Only this one. Repeat for more |
| `--list` | Print the names and stop |
| `--max-cases N` | Set a limit of 1–2,000 cases including named selections. The default is 200 |

```sh
"$check" simulator/native/maps/s*.json --plan light.json --one-at-a-time --list
"$check" simulator/native/maps/s*.json --plan light.json --case studio,light=dim,mount=down --output rerun
```

## Read the results

An **error** means that the case cannot be used: the map or patch does not
load, or the car does not fit at spawn. A **warning** means that it runs, but
that the start probably needs attention. With several cases per map, a summary
names the levels that lead to each problem.

```text
workshop  40 ok, 8 with warnings
  warning  camera=picar, light=dim, mount=level/down: The first image has hardly any contrast. Check the light and what the camera faces

blocked  48 with errors
  error    all cases: The car does not fit at spawn. In the way: pallet
```

| Warning | Meaning |
| --- | --- |
| `forward` | Something stops the car within one length straight ahead. The message names it and the free distance in map units |
| `boxed-in` | Something stops the car within one length both ahead and in reverse |
| `slow` | Three seconds of full throttle, after any motor lag, cover less than one car length without contact |
| `tour` | The car fits at spawn but not at the start of the tour. Lockstep and dataset drives work, but the server and `native-sim-tour` refuse the map |
| `dark`, `bright` | At least half of the first image is nearly black or white |
| `flat` | Neighbouring parts of the first image hardly differ, as in front of a plain wall |
| `names` | Two objects have the same `id`, so a patch cannot tell them apart |
| `outside` | An object lies beyond the edge of the room, where the car cannot go |

The exit status is 0 if every case can be used, 1 if some cannot and 2 if the
check did not run. `--output` must name a new directory. It appears only when
the check is complete, so an interrupted check leaves no partial results. A
killed process can leave a hidden `.recording-*` directory beside it.

| In the output | Content |
| --- | --- |
| `overview-1.jpg` | Different first images of each map, and its problems with their conditions |
| `report.json` | Plan, settings, problems and measurements of each case |
| `images/` | The first front camera image of each usable case, as the live server sends it |
| `maps/` | Patched map files, including cases where the car does not fit. Unreadable maps have no file |

`identicalFirstImages` in the report lists cases that the first image cannot
tell apart. Motor lag and the drivetrain never change it, and `lux` changes
only PiCar images. Look at `probe` for the effect of lag.
`firstMotionSeconds` is the end time of the first step with movement, or
`null` if the car never moved. Each direction starts from rest at spawn and
stops at the first complete tick covering one car length or three seconds
plus lag, whichever comes first.

Reports belong to the evaluator. They contain the map, its changes and
contacts, so keep them away from a policy.

## What a check covers

| Checked with the real simulator | Not checked |
| --- | --- |
| Map, patch and bundled assets load. Field errors include a `field` path. The [field table](maps.md#fields) check lists up to 100 errors | Whether any route or task is possible |
| The car fits at spawn and, separately, at the start of a tour | Any other pose, or driving the tour |
| Full throttle, straight ahead and back, for up to one car length | Steering, and everything after the first car length |
| The first image, taken twice, and one after the forward probe with its time stamp | Whether a policy can use what it sees |

The image warnings are simple thresholds. They were set with the bundled maps
and deliberately bad starts, and are only a hint to look at the picture.

## Drive the checked cases

To see how policies get on from these starts, [compare them](compare.md). The
[Python example](../tools/lockstep.py) also drives every usable case with its
own camera settings, and `checked_cases` in that file returns the arguments
for `launch`.

```sh
python3 simulator/native/tools/lockstep.py simulator/native/build/native-sim-lockstep \
  --checked light/report.json --decisions 10
```

`lockstep` in each case holds the same arguments for other programs. Its map
file is relative to the report. A policy still gets nothing but images and time.

## Repeatability and cost

The same build, assets, maps and plan give the same files, byte for byte. Use
`diff` on two reports to see what a change did. `settingsFnv32` covers the
saved map bytes followed by the compact JSON array of lockstep camera
arguments (all strings, without the map path). `jpegFnv32` covers one JPEG.
Both are FNV-1a checks for accidental changes. The Python example checks
the map files and settings before the first drive. If you edit a map, run
the check again into a new directory. Reports omit input map directories.

A case takes three images and little else. In a Linux test on x86-64 with one
render thread, the 64 cases of the example plan took 15 s, and 2,000 cases at
80×60 took 12 s.
