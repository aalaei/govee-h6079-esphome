import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import binary_sensor
from . import govee_h6079_ns, GOVEE_CHILD_SCHEMA, CONF_GOVEE_H6079_ID

DEPENDENCIES = ["govee_h6079"]

GoveeBinarySensor = govee_h6079_ns.class_(
    "GoveeBinarySensor", binary_sensor.BinarySensor, cg.Component
)

CONF_KIND = "kind"
KINDS = {"bt_connected": 0, "bt_pair_status": 1}

CONFIG_SCHEMA = (
    binary_sensor.binary_sensor_schema(GoveeBinarySensor)
    .extend(
        {cv.Optional(CONF_KIND, default="bt_connected"): cv.one_of(*KINDS.keys(), lower=True)}
    )
    .extend(GOVEE_CHILD_SCHEMA)
    .extend(cv.COMPONENT_SCHEMA)
)


async def to_code(config):
    var = await binary_sensor.new_binary_sensor(config)
    await cg.register_component(var, config)
    hub = await cg.get_variable(config[CONF_GOVEE_H6079_ID])
    cg.add(var.set_hub(hub))
    cg.add(hub.add_listener(var))
    cg.add(var.set_kind(KINDS[config[CONF_KIND]]))
