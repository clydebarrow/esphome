"""A clubhouse receiver's key and Worker URL, kept in flash apart from the firmware.

One build serves every deployment: the key and URL are written over the USB serial port by the Worker's receiver
set-up page, and an update leaves them alone. The port answers these lines:

- ``ID``: ``ID {"project": ..., "build": ..., "set": ..., "url": ..., "mac": ..., "networks": ...}``, never the key.
- ``KEY <secret> <worker_url>``: ``KEY OK`` or ``KEY ERR <reason>``; used at once.
- ``WIFI CLEAR`` and ``WIFI ADD <priority> <ssid hex> <password hex or ->``: ``WIFI OK`` or ``WIFI ERR <reason>``.
  The deployment's Wi-Fi networks, which any list from the Worker replaces.
- ``CLEAR``: ``CLEAR OK``; forgets the key, URL and networks.

``seed_key``, ``seed_url`` and ``seed_networks`` are used only while flash holds no key, and are then saved: for a
receiver installed before the key was kept in flash.
"""

import re

import esphome.codegen as cg
from esphome.components.logger import request_console
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_PASSWORD, CONF_PRIORITY, CONF_SSID
from esphome.types import ConfigType

# A whole command line, as receiver_identity.cpp reads it (MAX_LINE)
CONSOLE_RX_BUFFER_SIZE = 256

CODEOWNERS = ["@clydebarrow"]
DEPENDENCIES = ["logger", "wifi_networks"]
AUTO_LOAD = ["json"]
DOMAIN = "receiver_identity"

CONF_WIFI_NETWORKS_ID = "wifi_networks_id"
CONF_SEED_KEY = "seed_key"
CONF_SEED_URL = "seed_url"
CONF_SEED_NETWORKS = "seed_networks"

receiver_identity_ns = cg.esphome_ns.namespace("receiver_identity")
ReceiverIdentity = receiver_identity_ns.class_("ReceiverIdentity", cg.Component)
WifiNetworks = cg.esphome_ns.namespace("wifi_networks").class_(
    "WifiNetworks", cg.Component
)

# As receiver_command.h and wifi_networks/deployment.h
_KEY_PATTERN = r"^[A-Za-z0-9_-]{43}$"
_MAX_URL_LENGTH = 120
_DEPLOYMENT_MAX = 8


def _key(value):
    value = cv.string_strict(value)
    if not re.match(_KEY_PATTERN, value):
        raise cv.Invalid("The key must be 43 characters of A-Z, a-z, 0-9, _ and -")
    return value


def _url(value):
    value = cv.string_strict(value)
    if (
        not value.startswith(("https://", "http://"))
        or len(value) > _MAX_URL_LENGTH
        or value.endswith("/")
        or any(c <= " " or c > "~" or c in '"\\' for c in value)
    ):
        raise cv.Invalid(
            "The URL must start with https:// or http://, be at most 120 characters, and not end with /"
        )
    return value


def _ssid(value):
    value = cv.string_strict(value)
    encoded = value.encode()
    if not 1 <= len(encoded) <= 32 or any(b < 0x20 or b == 0x7F for b in encoded):
        raise cv.Invalid("The SSID must be 1 to 32 bytes")
    return value


def _password(value):
    value = cv.string_strict(value)
    if value and (not 8 <= len(value) <= 63 or any(not " " <= c <= "~" for c in value)):
        raise cv.Invalid("The password must be empty or 8 to 63 printable characters")
    return value


SEED_NETWORK_SCHEMA = cv.Schema(
    {
        cv.Required(CONF_SSID): _ssid,
        cv.Optional(CONF_PASSWORD, default=""): _password,
        cv.Optional(CONF_PRIORITY, default=10): cv.int_range(min=-127, max=127),
    }
)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(ReceiverIdentity),
            cv.GenerateID(CONF_WIFI_NETWORKS_ID): cv.use_id(WifiNetworks),
            cv.Inclusive(CONF_SEED_KEY, "seed"): _key,
            cv.Inclusive(CONF_SEED_URL, "seed"): _url,
            cv.Optional(CONF_SEED_NETWORKS): cv.All(
                cv.ensure_list(SEED_NETWORK_SCHEMA), cv.Length(max=_DEPLOYMENT_MAX)
            ),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    cv.only_on_esp32,
)


async def to_code(config: ConfigType) -> None:
    # The commands are read from the logger's port; on USB Serial/JTAG the driver's receive buffer is otherwise 65
    # bytes, which a WIFI ADD line overruns
    request_console(CONSOLE_RX_BUFFER_SIZE)
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_wifi_networks(await cg.get_variable(config[CONF_WIFI_NETWORKS_ID])))
    if CONF_SEED_KEY in config:
        cg.add(var.set_seed(config[CONF_SEED_KEY], config[CONF_SEED_URL]))
    for network in config.get(CONF_SEED_NETWORKS, []):
        cg.add(
            var.add_seed_network(
                network[CONF_SSID], network[CONF_PASSWORD], network[CONF_PRIORITY]
            )
        )
