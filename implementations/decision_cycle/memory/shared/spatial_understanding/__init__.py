"""The estimators behind the spatial contract, as providers memory plugins call.

``values`` holds what each provider publishes, ``inputs`` what every provider
reads on a tick, ``providers`` the estimator interfaces, ``publication`` where
their values live, and ``seam`` how the last memory plugin folds them into the
contract. Strategy never imports this topic.
"""
