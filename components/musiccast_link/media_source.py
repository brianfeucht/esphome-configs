import hashlib
import logging
from pathlib import Path

import esphome.codegen as cg
from esphome.components import audio, esp32, media_source, psram
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_TASK_STACK_IN_PSRAM
from esphome.types import ConfigType

_LOGGER = logging.getLogger(__name__)

AUTO_LOAD = ["audio"]

CONF_SECRET = "secret"
CONF_PREBUFFER_BLOCKS = "prebuffer_blocks"
CONF_MAX_BUFFER_BLOCKS = "max_buffer_blocks"

# SHA-256 of the 128-byte MusicCast Link secret. The secret itself stays out of
# this public repository; it comes from the device's secrets.yaml.
LINK_SECRET_SHA256 = "54c69c0db9271e077d48456932db3857189bd38f64b26e03ad462207563ca365"

musiccast_link_ns = cg.esphome_ns.namespace("musiccast_link")
MusicCastLinkMediaSource = musiccast_link_ns.class_(
    "MusicCastLinkMediaSource", cg.Component, media_source.MediaSource
)


def _validate_secret(value):
    value = cv.string_strict(value)
    if len(value) != 128 or not value.isascii():
        raise cv.Invalid("The MusicCast Link secret is 128 ASCII characters")
    if hashlib.sha256(value.encode()).hexdigest() != LINK_SECRET_SHA256:
        _LOGGER.warning(
            "musiccast_link: the secret doesn't match the known Yamaha Link secret; "
            "audio will not decrypt"
        )
    return value


def _validate_buffers(config):
    if config[CONF_MAX_BUFFER_BLOCKS] <= config[CONF_PREBUFFER_BLOCKS]:
        raise cv.Invalid(
            f"{CONF_MAX_BUFFER_BLOCKS} must be larger than {CONF_PREBUFFER_BLOCKS}"
        )
    return config


CONFIG_SCHEMA = cv.All(
    media_source.media_source_schema(MusicCastLinkMediaSource)
    .extend(
        {
            cv.Required(CONF_SECRET): _validate_secret,
            cv.Optional(CONF_PREBUFFER_BLOCKS, default=6): cv.int_range(min=1, max=40),
            cv.Optional(CONF_MAX_BUFFER_BLOCKS, default=24): cv.int_range(min=2, max=48),
            cv.Optional(CONF_TASK_STACK_IN_PSRAM): psram.validate_task_stack_in_psram,
        }
    )
    .extend(cv.COMPONENT_SCHEMA),
    cv.only_on_esp32,
    _validate_buffers,
)


async def to_code(config: ConfigType) -> None:
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await media_source.register_media_source(var, config)

    cg.add(var.set_secret(config[CONF_SECRET]))
    cg.add(var.set_prebuffer_blocks(config[CONF_PREBUFFER_BLOCKS]))
    cg.add(var.set_max_buffer_blocks(config[CONF_MAX_BUFFER_BLOCKS]))
    if config.get(CONF_TASK_STACK_IN_PSRAM):
        cg.add(var.set_task_stack_in_psram(True))
        psram.request_external_task_stack()

    # Decode-only WavPack, as its own IDF component (the folder name is the component name) so its headers stay out of esphome.h.
    esp32.add_idf_component(
        name="musiccast_link_wavpack", path=str(Path(__file__).parent / "musiccast_link_wavpack")
    )
    esp32.request_http_client()
    # Audio arrives as ~94 datagrams/s (every packet twice); leave room in the
    # UDP receive queue for a busy moment on the network task.
    esp32.add_idf_sdkconfig_option("CONFIG_LWIP_UDP_RECVMBOX_SIZE", 16)
