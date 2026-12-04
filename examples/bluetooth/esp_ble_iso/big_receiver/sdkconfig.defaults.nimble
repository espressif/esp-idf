# NimBLE host overlay for this example.
# Build it as described in README.md, with its own build directory and sdkconfig.

CONFIG_BT_BLUEDROID_ENABLED=n
CONFIG_BT_NIMBLE_ENABLED=y
CONFIG_BT_NIMBLE_EXT_ADV=y
CONFIG_BT_NIMBLE_ISO=y
# Only enable the ISO roles used by this example; the Controller roles follow them.
CONFIG_BT_NIMBLE_ISO_CENTRAL=n
CONFIG_BT_NIMBLE_ISO_PERIPHERAL=n
CONFIG_BT_NIMBLE_ISO_BROADCASTER=n
CONFIG_BT_NIMBLE_ISO_SYNC_RECEIVER=y
CONFIG_BT_NIMBLE_LOG_LEVEL_WARNING=y
