import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import light
from esphome.const import CONF_OUTPUT_ID
from . import govee_h6079_ns, GOVEE_CHILD_SCHEMA, CONF_GOVEE_H6079_ID

DEPENDENCIES = ["govee_h6079"]

GoveeLight = govee_h6079_ns.class_("GoveeLight", light.LightOutput)

CONFIG_SCHEMA = light.RGB_LIGHT_SCHEMA.extend(
    {cv.GenerateID(CONF_OUTPUT_ID): cv.declare_id(GoveeLight)}
).extend(GOVEE_CHILD_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_OUTPUT_ID])
    await light.register_light(var, config)
    hub = await cg.get_variable(config[CONF_GOVEE_H6079_ID])
    cg.add(var.set_hub(hub))
    cg.add(hub.add_listener(var))
