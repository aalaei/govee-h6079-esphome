import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import select
from esphome.const import CONF_NAME
from . import govee_h6079_ns, GOVEE_CHILD_SCHEMA, CONF_GOVEE_H6079_ID

DEPENDENCIES = ["govee_h6079"]

GoveeSelect = govee_h6079_ns.class_("GoveeSelect", select.Select, cg.Component)

CONF_MODE = "mode"
CONF_ITEMS = "items"
CONF_CODE = "code"
MODES = {"scene": 0, "white_noise_track": 1, "music_effect": 2}

ITEM_SCHEMA = cv.Schema(
    {
        cv.Required(CONF_NAME): cv.string,
        cv.Required(CONF_CODE): cv.int_range(min=0, max=0xFFFF),
    }
)

CONFIG_SCHEMA = (
    select.select_schema(GoveeSelect)
    .extend(
        {
            cv.Required(CONF_MODE): cv.one_of(*MODES.keys(), lower=True),
            cv.Required(CONF_ITEMS): cv.ensure_list(ITEM_SCHEMA),
        }
    )
    .extend(GOVEE_CHILD_SCHEMA)
    .extend(cv.COMPONENT_SCHEMA)
)


async def to_code(config):
    names = [it[CONF_NAME] for it in config[CONF_ITEMS]]
    codes = [it[CONF_CODE] for it in config[CONF_ITEMS]]
    var = await select.new_select(config, options=names)
    await cg.register_component(var, config)
    hub = await cg.get_variable(config[CONF_GOVEE_H6079_ID])
    cg.add(var.set_hub(hub))
    cg.add(hub.add_listener(var))
    cg.add(var.set_mode(MODES[config[CONF_MODE]]))
    cg.add(var.set_codes(codes))
