"""``automa plugins``: the commands.

- ``commands``: the ``plugins`` parser. It assembles ``catalog``, ``stream`` and ``inspect``.
- ``catalog``: ``plugins list``, ``upload``, ``arm``, ``disarm`` and ``save``.
  ``catalog.commands`` registers them, ``catalog.service`` performs them, and
  ``catalog.render`` prints them, through ``hosts.publications.plugin_catalog``.
- ``stream`` polls one step. ``stream.service`` shares each frame with the
  optional local view. ``stream.render`` formats the probe and view addresses.
- ``inspect``: ``plugins inspect``. ``inspect.service`` replays the source,
  ``inspect.replay`` restores selections and records a run, and ``inspect.render``
  prints the report.
- ``step_formatting``: text shared by a live step stream and an inspection report.
"""
