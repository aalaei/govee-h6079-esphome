import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import ble_client
from esphome.const import CONF_ID

CODEOWNERS = ["@aalaei"]
DEPENDENCIES = ["ble_client"]
MULTI_CONF = True

govee_h6079_ns = cg.esphome_ns.namespace("govee_h6079")
GoveeH6079 = govee_h6079_ns.class_(
    "GoveeH6079", ble_client.BLEClientNode, cg.Component
)

CONF_GOVEE_H6079_ID = "govee_h6079_id"

CONFIG_SCHEMA = (
    cv.Schema({cv.GenerateID(): cv.declare_id(GoveeH6079)})
    .extend(ble_client.BLE_CLIENT_SCHEMA)
    .extend(cv.COMPONENT_SCHEMA)
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await ble_client.register_ble_node(var, config)


# Shared schema snippet for platform components that attach to a hub.
GOVEE_CHILD_SCHEMA = cv.Schema(
    {cv.GenerateID(CONF_GOVEE_H6079_ID): cv.use_id(GoveeH6079)}
)
