"""The ``automa workbench`` parser and its replay handler."""

from __future__ import annotations

import argparse
from collections.abc import Callable

from ..replay.source import WORKBENCH_DEFAULT_MAX_FRAMES
from ..shared.cli.selection_args import add_manifest_arg, add_selection_args
from .models import WorkbenchEvent
from .plugins import WORKBENCH_SELECTABLE_STEPS
from .render import render_workbench_event, render_workbench_result
from .replay import run_workbench_replay


def register_workbench(
    subcommands: argparse._SubParsersAction, *, view_server: Callable[..., object],
) -> None:
    workbench = subcommands.add_parser(
        "workbench",
        help="Replay an image directory or a recorded run through the decision cycle.",
        description=(
            "Replay the decision cycle offline without sending commands to a vehicle. "
            "Each step uses its recorded selection when available and its packaged default otherwise. "
            "Override perception, memory, proposal or plan with the flags below. "
            "Use --serve to pause, step through frames and change plugins. "
            "Changes clear history from the first changed plugin onward and apply on the next frame "
            "or refresh the latest frame while paused. Return to the latest frame before editing "
            "after a backward seek. Reset and Start replay from the beginning."
        ),
    )
    workbench.add_argument(
        "source_dir",
        help="Directory of images or a recording with manifest.json and relative image paths; report.json is output only.",
    )
    for step_name in WORKBENCH_SELECTABLE_STEPS:
        add_selection_args(workbench, step_name, verb="replay", flag_prefix=f"{step_name}-",
                           fallback="the recorded selection, else ")
    add_manifest_arg(workbench)
    workbench.add_argument(
        "--cadence-ms",
        type=int,
        default=250,
        help="Delay between frames in milliseconds (default: 250; zero means as fast as possible).",
    )
    workbench.add_argument(
        "--pace",
        choices=("fixed", "realtime"),
        default="fixed",
        help="Playback pacing mode (realtime honors recorded frame timestamps; default: fixed).",
    )
    workbench.add_argument(
        "--max-frames",
        type=int,
        default=WORKBENCH_DEFAULT_MAX_FRAMES,
        help=(
            "Maximum normalized frames accepted from the source "
            f"(default: {WORKBENCH_DEFAULT_MAX_FRAMES})."
        ),
    )
    workbench.add_argument(
        "--host",
        default="127.0.0.1",
        help="Loopback host for --serve (default: 127.0.0.1).",
    )
    workbench.add_argument(
        "--port",
        type=int,
        default=0,
        help="Loopback port for --serve (default: choose a free port).",
    )
    workbench.add_argument(
        "--serve",
        action="store_true",
        help="Keep serving the viewer, with this replay on its workbench page.",
    )
    workbench.add_argument(
        "--open",
        dest="open_browser",
        action="store_true",
        help="Open the viewer's workbench page in a browser and imply --serve.",
    )
    workbench.set_defaults(handler=_handle_workbench, view_server=view_server)


def _present(event: WorkbenchEvent) -> None:
    message = render_workbench_event(event)
    if message:
        print(message)

def _handle_workbench(args: argparse.Namespace) -> int:
    result = run_workbench_replay(
        args.source_dir,
        selections={
            step: (getattr(args, f"{step}_preset"), getattr(args, f"{step}_plugins"))
            for step in WORKBENCH_SELECTABLE_STEPS
        },
        manifest=args.manifest,
        cadence_ms=args.cadence_ms,
        pace=args.pace,
        max_frames=args.max_frames,
        host=args.host,
        port=args.port,
        serve=args.serve,
        open_browser=args.open_browser,
        emit=_present,
        view_server=args.view_server,
    )
    message = render_workbench_result(result)
    if message:
        print(message)
    return result.exit_code
