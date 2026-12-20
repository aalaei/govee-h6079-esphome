import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import text_sensor
from . import govee_h6079_ns, GOVEE_CHILD_SCHEMA, CONF_GOVEE_H6079_ID

DEPENDENCIES = ["govee_h6079"]

GoveeStateText = govee_h6079_ns.class_(
    "GoveeStateText", text_sensor.TextSensor, cg.Component
)

CONF_KIND = "kind"
KINDS = {"mode": 0, "white_noise_code": 1, "bt_device_name": 2, "music_code": 3}

CONFIG_SCHEMA = (
    text_sensor.text_sensor_schema(GoveeStateText)
    .extend({cv.Optional(CONF_KIND, default="mode"): cv.one_of(*KINDS.keys(), lower=True)})
    .extend(GOVEE_CHILD_SCHEMA)
    .extend(cv.COMPONENT_SCHEMA)
)


async def to_code(config):
    var = await text_sensor.new_text_sensor(config)
    await cg.register_component(var, config)
    hub = await cg.get_variable(config[CONF_GOVEE_H6079_ID])
    cg.add(var.set_hub(hub))
    cg.add(hub.add_listener(var))
    cg.add(var.set_kind(KINDS[config[CONF_KIND]]))
