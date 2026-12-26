# Perception shared library

Keep reusable operations in `shared/<topic>/<module>.py`. Plugins and tools
pass arrays or values to these functions. Sensor access belongs in
[feeds](../feeds/README.md).

| Topic | Use it for |
|---|---|
| [Features](features/) | Matching points across frames and fitting motion over a sequence |
| [Floor](floor/) | Scanning columns from the bottom for floor boundaries |
| [Image](image/) | Adjusting contrast, analyzing frames and storing image history |
| [Landmarks](landmarks/) | Estimating landmark distance |
| [Motion](motion/) | Estimating scene motion and visual yaw |
| [Obstructions](obstructions/) | Comparing boxes and associating tracks |
| [Regions](regions/) | Detecting connected color regions |
| [Serialization](serialization/) | Generating canonical JSON and reading history from the host map |
