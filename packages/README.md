# ESPHome Packages

This directory contains modular ESPHome packages that can be imported individually or combined to create custom device configurations.

## 📦 Available Packages

### Core Package

#### `base.yaml`
Essential ESPHome functionality required by all devices
- ESP32/ESP8266 configuration
- WiFi, API, OTA setup
- Basic diagnostics (uptime, WiFi signal, version info)
- Status LED support
- Time synchronization

**Import with:**
```yaml
packages:
  esphome_base: github://brianfeucht/esphome-configs/packages/base.yaml
```

### Device-Specific Packages

#### `cn105.yaml`
Mitsubishi heat pump control via CN105 interface
- External component for CN105
- UART configuration
- Climate entity with full heat pump control
- Vane controls and diagnostic sensors

**Import with:**
```yaml
packages:
  cn105: github://brianfeucht/esphome-configs/packages/cn105.yaml
```

**Required substitutions:**
- `uart_tx_pin` - CN105 TX connection pin
- `uart_rx_pin` - CN105 RX connection pin
- `climate_update_interval` - Update frequency

#### `dual-setpoint.yaml`
Advanced dual setpoint thermostat functionality
- Meta thermostat platform
- Heating/cooling deadbands and overrun protection
- Multiple presets (Home, Away, Sleep)
- Temperature limits and timing controls

**Import with:**
```yaml
packages:
  dual_setpoint: github://brianfeucht/esphome-configs/packages/dual-setpoint.yaml
```

**Dependencies:** Requires `cn105.yaml` package

#### `remote-temperature.yaml`
Home Assistant remote temperature sensor integration
- Uses external HA sensor instead of heat pump's built-in sensor
- Temperature validation and filtering
- Automatic fallback to built-in sensor on timeout
- Unit conversion support (F to C)

**Import with:**
```yaml
packages:
  remote_temp: github://brianfeucht/esphome-configs/packages/hvac/remote-temperature.yaml
```

**Required substitutions:**
- `remote_temp_sensor` - Home Assistant sensor entity_id (e.g., `sensor.room_temperature`)

**Dependencies:** Requires `cn105.yaml` package

See [Remote Temperature Documentation](../docs/remote-temperature.md) for details.

#### `display/cyd-2432s028r.yaml`
ESP32-2432S028R "Cheap Yellow Display" USB-C version (2.8" ILI9342 + XPT2046) hardware
- Portrait 240x320 with the USB-C port at the bottom
- LVGL display/touch wiring and a dark button theme
- Backlight light entity; touch resumes a paused screen at 100% (brightness policy comes from the UI package)
- Uses the on-board RGB LED (red) as the status LED

**Import with:**
```yaml
packages:
  cyd: github://brianfeucht/esphome-configs/packages/display/cyd-2432s028r.yaml
```

**Dependencies:** Requires `base.yaml` (import it first). Provides ids `tft`, `touch`, `backlight` for UI packages.

#### `display/west-office-panel.yaml`
West Office wall panel UI for the CYD
- Light toggles (overhead, chandelier, keylight), both shades as one toggle, HVAC tile opens a full-screen HVAC view (target up/down, Off/Heat/Cool, auto-closes when idle); shades and HVAC buttons ignore touches shorter than 60 ms
- Room temperature, HVAC target, CO2 badge (5 air-quality colors), clock
- Status shown by color; backlight 100% while present (radar occupancy or still-energy), then 30% (bright room) or off (dark room) after 5 min empty

**Import with:**
```yaml
packages:
  west_office_panel: github://brianfeucht/esphome-configs/packages/display/west-office-panel.yaml
```

**Optional substitutions:** `downlight`, `chandelier`, `keylight`, `shade_left`, `shade_right`, `hvac`, `room_temp`, `co2`, `occupancy` (Home Assistant entity_ids; default to the West Office entities)

**Dependencies:** Requires `base.yaml` and `display/cyd-2432s028r.yaml`. In Home Assistant, enable "Allow the device to perform Home Assistant actions" for the device.

### Leavenworth Packages

These are complete devices: they set the board, logger and everything but the
device's identity and secrets, and don't use `base.yaml`. The device stub sets
the substitutions listed, plus `api` encryption, `ota` and `wifi`.

#### `garage/ratgdo-drycontact-enc.yaml`
Genie Odyssey 1000 on a ratgdo32 v3.2 board, dry contact + encoder, built on upstream's `base_drycontact_enc.yaml`.

**Required substitutions:** `id_prefix` (C identifier), `device_name`, `friendly_name`

#### `audio/hifi-esp32-s3.yaml`
Sonocotta HiFi-ESP32-S3 as a Sendspin player.

**Required substitutions:** `id_prefix`, `friendly_name` (must be a substitution; the sonocotta packages reference it)

#### `audio/musiccast-link.yaml`
Plays a Yamaha MusicCast receiver's Link stream (its HDMI or analog input) on the Sendspin player, through the same pipeline as Sendspin, so volume and announcement ducking apply. Adds the `musiccast_link` media source (`components/musiccast_link/`) and a Home Assistant action, `esphome.<device>_play_musiccast_link` with `master` (the Yamaha's IP) and `zone` (`main` or `zone2`). Stop with `media_player.media_stop`. Playing makes the Yamaha a Link group server with this speaker as its only client; stopping dissolves the group.

**Dependencies:** Import after `audio/hifi-esp32-s3.yaml` (it extends `external_media_player`).

**Optional substitutions:** `musiccast_link_components` (where to load the component; defaults to this repo's `main`)

#### `audio/louder-plus-s3.yaml`
Sonocotta Louder-ESP32-S3-Plus (TAS5825M) driving a passive 2-way speaker, as a Music Assistant media player. Set `tas58xx_analog_gain` to match the power supply.

**Required substitutions:** `name`, `friendly_name`

#### `display/crowpanel-p4-101.yaml` and `display/main-panel/`
The main room wall panel: a CrowPanel Advanced 10.1" (ESP32-P4) with an overview home screen and a page per area. Import the board package and every file in `display/main-panel/`; `core.yaml` describes each one and how to add an area. The LVGL pages all live in `ui.yaml` with the YAML anchors they share, since anchors don't cross files.

**Required substitutions:** `name`, `friendly_name`

**Dependencies:** In Home Assistant, enable "Allow the device to perform Home Assistant actions" for the device.

#### `propane/propane-monitor.yaml`
Propane level, sensor status and RSSI from the tank sensor's BLE advertisements. Scans actively and has no `bluetooth_proxy`, since the level only arrives in an active scan's response.

**Required substitutions:** `name`, `friendly_name`, `propane_mac`

**Import with:**
```yaml
packages:
  esphome-configs:
    url: https://github.com/brianfeucht/esphome-configs
    ref: main
    files: [packages/propane/propane-monitor.yaml]
```

#### Coming Soon
- `dht-sensor.yaml` - DHT22 temperature and humidity sensor
- `relay-switch.yaml` - Basic relay control with optional physical button

## 🔧 Using Packages

### Single Package
```yaml
substitutions:
  devicename: "my-hvac"
  friendly_name: "My HVAC"
  # ... hardware-specific substitutions

packages:
  esphome_base: github://brianfeucht/esphome-configs/packages/base.yaml
  cn105: github://brianfeucht/esphome-configs/packages/cn105.yaml
```

### Multiple Packages
```yaml
substitutions:
  devicename: "my-hvac"
  friendly_name: "My HVAC"
  # ... hardware-specific substitutions

packages:
  esphome_base: github://brianfeucht/esphome-configs/packages/base.yaml
  cn105: github://brianfeucht/esphome-configs/packages/cn105.yaml
  dual_setpoint: github://brianfeucht/esphome-configs/packages/dual-setpoint.yaml
```

### With Custom Additions
```yaml
substitutions:
  # ... your substitutions

packages:
  esphome_base: github://brianfeucht/esphome-configs/packages/base.yaml
  # Add additional packages when available

# Add your custom components
sensor:
  - platform: adc
    pin: A0
    name: "${friendly_name} Light Level"
    
switch:
  - platform: gpio
    pin: 12
    name: "${friendly_name} Custom Output"
```

## 📋 Common Substitutions

Most packages expect these common substitutions:

```yaml
substitutions:
  # Device identity
  devicename: "unique-device-name"      # Must be unique
  friendly_name: "Display Name"        # Shown in Home Assistant
  
  # Hardware
  board_type: "esp32dev"               # ESP32/ESP8266 board type
  status_led_pin: "2"                  # Status LED pin (optional)
```

## 🔄 Package Dependencies

Some packages depend on others:
- **`dual-setpoint.yaml`** requires **`cn105.yaml`**
- **`display/west-office-panel.yaml`** requires **`display/cyd-2432s028r.yaml`**
- Most configurations should include **`base.yaml`**

Dependencies are not automatically resolved - you must import all required packages.

## 🛠️ Creating Custom Packages

To create your own packages:

1. **Create a new YAML file** in this directory
2. **Add package documentation** at the top as comments
3. **Use substitutions** for configurable values
4. **Test with a device configuration**
5. **Document any dependencies**

Example template:
```yaml
# My Custom Package
# Import with: packages:
#   my_package: github://brianfeucht/esphome-configs/packages/my-package.yaml

# Package components here
sensor:
  - platform: template
    name: "${friendly_name} Custom Sensor"
    # ... configuration
```