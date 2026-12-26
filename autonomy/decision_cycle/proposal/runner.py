"""Proposal step runner.

``ProposalRunner`` calls each selected proposal plugin's ``propose`` with the
cycle context and admits one candidate per plugin. A plugin
that raises, returns a different type, or returns another identity is replaced
by a synthetic error candidate under its selected ID. A candidate that fails
lifecycle or size validation ends the step with status ``error`` and no
candidates. There is no plugin-count limit; with no plugins selected the step
returns no candidates and the plan is idle. A plugin reset error propagates.
"""

from __future__ import annotations

from typing import ClassVar

from autonomy.decision_cycle.action_identifiers import (
    ActionInputError,
    ActionProposalMatrixError,
    proposal_id_for,
)
from autonomy.fields import require_ascii_id, require_safe_int
from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.proposal.plugin import ProposalPlugin
from autonomy.decision_cycle.proposal.result import ProposalResult
from autonomy.decision_cycle.proposal.values import (
    ActionProposal,
    synthetic_error_proposal,
)
from autonomy.decision_cycle.runner import (
    StepRunner,
    describe_exception,
)
from autonomy.decision_cycle.timing import clock, elapsed_ms
from autonomy.plugins import PluginDefinition


def _admit_candidate(returned: object, plugin_id: str, frame_id: str) -> ActionProposal:
    expected_id = proposal_id_for(plugin_id, frame_id)
    if not isinstance(returned, ActionProposal) or (
        returned.plugin_id, returned.proposal_id
    ) != (plugin_id, expected_id):
        return synthetic_error_proposal(
            plugin_id=plugin_id, frame_id=frame_id, reason="plugin_invalid_return",
        )
    # Nested storage is immutable; validate the plugin's typed return directly.
    try:
        ActionProposal.validate(returned)
    except ActionProposalMatrixError:
        raise
    except Exception as exc:
        raise ActionProposalMatrixError(
            f"candidate fails lifecycle/bounds matrix: {exc}"
        ) from exc
    identity = (returned.plugin_id, returned.proposal_id, returned.frame_id)
    if identity != (plugin_id, expected_id, frame_id):
        return synthetic_error_proposal(
            plugin_id=plugin_id, frame_id=frame_id, reason="plugin_invalid_return",
        )
    return returned


class ProposalRunner(StepRunner[ProposalPlugin]):
    """Run every selected proposal plugin once per cycle."""

    step: ClassVar[str] = "proposal"
    plugin_id: ClassVar[str] = "autonomy.proposal.plugin-runner-v0"

    def validate_plugin(self, plugin: ProposalPlugin, definition: PluginDefinition) -> None:
        require_ascii_id(definition.plugin_id, field_name="plugin_id")
        if not callable(getattr(plugin, "propose", None)):
            raise TypeError(f"proposal plugin {definition.entrypoint} must implement propose()")

    def __call__(self, context: DecisionFrameContext) -> ProposalResult:
        # Entry precondition: invalid identity never yields a record.
        try:
            frame_id = require_ascii_id(context.frame_id, field_name="frame_id")
            require_safe_int(context.frame_index, field_name="frame_index")
            require_safe_int(context.timestamp_ms, field_name="timestamp_ms")
        except ValueError as exc:
            raise ActionInputError(str(exc)) from exc

        def fail(reason: str) -> ProposalResult:
            self.failure_count += 1
            self.last_error = reason
            return ProposalResult(frame_id=frame_id, status="error", reason=reason)

        with self._runtime_lock:
            self.run_count += 1
            self._clear_plugin_records()
            try:
                candidates = tuple(
                    self._execute_plugin(definition.plugin_id, plugin, context)
                    for definition, plugin in self.applied
                )
            except ActionProposalMatrixError:
                return fail("action_proposal_matrix_violated")
            except Exception:
                return fail("synthetic_error_proposal_failed")
            try:
                result = ProposalResult(frame_id=frame_id, status="ok", candidates=candidates)
            except Exception:
                return fail("step_internal_error")
            self.last_error = None
            return result

    def _execute_plugin(
        self,
        plugin_id: str,
        plugin: ProposalPlugin,
        context: DecisionFrameContext,
    ) -> ActionProposal:
        started = clock()
        error: str | None = None
        try:
            try:
                with self._plugin_call(plugin, context.shared_memory):
                    returned = plugin.propose(context)
            except BaseException as exc:  # noqa: BLE001 - fail closed per proposal
                error = describe_exception(exc)
                return synthetic_error_proposal(
                    plugin_id=plugin_id, frame_id=context.frame_id, reason="plugin_exception",
                )
            candidate = _admit_candidate(returned, plugin_id, context.frame_id)
            if candidate.lifecycle == "error":
                error = candidate.reason
            return candidate
        except Exception as exc:
            error = describe_exception(exc)
            raise
        finally:
            # An isolated candidate error belongs to the plugin record; step
            # failures stay on ``status``.
            self._record_plugin(plugin_id, elapsed_ms(started), error)
