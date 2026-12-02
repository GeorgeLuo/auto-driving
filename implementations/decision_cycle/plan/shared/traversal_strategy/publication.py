"""Where the strategy's plan plugin publishes its verdict, a plan publication."""

from __future__ import annotations

from implementations.decision_cycle.plan.shared.traversal_strategy.values import FilterOutcome
from implementations.decision_cycle.shared.publication import Publication

FILTER = Publication("plan.filter", FilterOutcome)
