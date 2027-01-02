# Room run 6 rendering limits

The original map retains its fitted camera and standard rendering by default.
[PiCar rendering](camera.md#picar-rendering) offers a second image model.
These notes distinguish what it changes from the remaining scene limitations.

## Wide-angle lens (frames 0, 9, 52)

The original radial resample and vignette understate the stretch at the
corners. Try `camera.fisheyeFovDegrees` with 119 for an approximate wide
lens in either rendering. This changes the projection used for registration.
Keep the original lens for the existing landmark fit.

## See-through chair mesh (frames 0, 12, 29)

The office chair back is a set of opaque slats. The real back is a mesh you can see the window through. An alpha or cutout material on a textured card would do that.

## Window bloom (frame 0)

Daylight comes from a directional light and ambient light. In Standard
the panes are flat white. PiCar adds highlight clipping and a small amount
of glare, but the spread around a bright window remains approximate.

## Leather highlight (frames 31, 42)

In Standard, `leather` adds a grazing sheen. The ottoman in those frames has a hot, blooming streak along the top edge. PiCar adds a soft highlight, folds and stitched seams, but the streak stays weaker than in the frames.

## One image per part (frame 58)

A box has one material, so a printed face is a second thin part rather than a per-face texture. The number, curve, and label sit on that front card. Per-face materials would let the flaps carry the number without a second part.

## Grazing carpet (frames 0, 9, 58)

In Standard the carpet shader samples mottling and cell noise once per
primary ray. Close views expose the cell pattern and distant oblique views
can undersample it. PiCar filters several scales of texture over an
estimated pixel footprint and keeps the contrast of standing pile at
grazing angles. Individual tufts still have no physical depth.

## Hinges (frames 52, 58)

A part rotates around its local base center. A static door or flap can meet its hinge by offsetting the part after rotation. Changing the angle requires recomputing that offset because the asset format has no hinge pivot.
