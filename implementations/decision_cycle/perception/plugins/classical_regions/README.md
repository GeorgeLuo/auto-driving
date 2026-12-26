# Classical color regions

[`classical_regions`](plugin.py) proposes connected regions of similar color
in a single camera frame. The [detector](../../shared/regions/detection.py)
uses OpenCV and NumPy to smooth the image, group pixels into Lab color bins
and extract contours.

Each `region_proposal` includes a bounding box, contour and color coherence
score. Lighting can split one surface or merge adjacent surfaces. A region
alone establishes neither object identity nor depth.
