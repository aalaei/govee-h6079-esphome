import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import switch
from . import govee_h6079_ns, GOVEE_CHILD_SCHEMA, CONF_GOVEE_H6079_ID

DEPENDENCIES = ["govee_h6079"]

GoveeSwitch = govee_h6079_ns.class_("GoveeSwitch", switch.Switch, cg.Component)

CONF_FEATURE = "feature"
FEATURES = {
    "master": 0,
    "white_noise": 1,
    "bt_speaker": 2,
    "do_not_disturb": 3,
    "pairing": 4,
    "pairing_blink": 5,
    "base_light": 6,
    "main_light": 7,
}

CONFIG_SCHEMA = (
    switch.switch_schema(GoveeSwitch)
    .extend({cv.Required(CONF_FEATURE): cv.one_of(*FEATURES.keys(), lower=True)})
    .extend(GOVEE_CHILD_SCHEMA)
    .extend(cv.COMPONENT_SCHEMA)
)


async def to_code(config):
    var = await switch.new_switch(config)
    await cg.register_component(var, config)
    hub = await cg.get_variable(config[CONF_GOVEE_H6079_ID])
    cg.add(var.set_hub(hub))
    cg.add(hub.add_listener(var))
    cg.add(var.set_feature(FEATURES[config[CONF_FEATURE]]))
