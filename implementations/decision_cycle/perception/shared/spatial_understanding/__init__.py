"""The perception models behind the spatial contract, as providers a plugin calls.

``values`` holds what the models produce in camera terms, ``providers`` the
model interfaces, and ``publication`` how a perception plugin hands their output
to memory. These values stay on the camera side; memory turns them into the
spatial contract.
"""
