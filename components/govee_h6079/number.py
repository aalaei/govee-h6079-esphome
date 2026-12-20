import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import number
from . import govee_h6079_ns, GOVEE_CHILD_SCHEMA, CONF_GOVEE_H6079_ID

DEPENDENCIES = ["govee_h6079"]

GoveeNumber = govee_h6079_ns.class_("GoveeNumber", number.Number, cg.Component)

CONF_KIND = "kind"
KINDS = {"white_noise_volume": 0, "sleep_timer": 1, "music_sensitivity": 2}
# per-kind (min, max, step)
RANGES = {0: (0, 100, 1), 1: (0, 1440, 5), 2: (0, 99, 1)}

CONFIG_SCHEMA = (
    number.number_schema(GoveeNumber)
    .extend({cv.Optional(CONF_KIND, default="white_noise_volume"): cv.one_of(*KINDS.keys(), lower=True)})
    .extend(GOVEE_CHILD_SCHEMA)
    .extend(cv.COMPONENT_SCHEMA)
)


async def to_code(config):
    kind = KINDS[config[CONF_KIND]]
    lo, hi, step = RANGES[kind]
    var = await number.new_number(config, min_value=lo, max_value=hi, step=step)
    await cg.register_component(var, config)
    hub = await cg.get_variable(config[CONF_GOVEE_H6079_ID])
    cg.add(var.set_hub(hub))
    cg.add(var.set_kind(kind))
    cg.add(hub.add_listener(var))
