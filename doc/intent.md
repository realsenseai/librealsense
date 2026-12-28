# Global Intent

An intent capable device builds its streams from shared hardware, so one stream or control can limit what the others can do. A Global Intent tells the device, before anything streams, which streams an application will use and with which values of the controls that affect them. The device checks the whole set at once, so a combination it cannot run fails there and not at a later `start()`.

## Table of Contents
* [Using an Intent](#using-an-intent)
* [The Intent JSON](#the-intent-json)
  * [Sensors](#sensors)
  * [Streams](#streams)
  * [Controls](#controls)
* [Reading the Intent back](#reading-the-intent-back)
* [JSON examples](#json-examples)
* [Errors](#errors)
* [Code examples](#code-examples)

## Using an Intent

A device takes an Intent when it is an `rs2::intent_device` (`RS2_EXTENSION_INTENT_DEVICE`; in Python `dev.is_intent_device()`). D585 and D535 devices are, with FW that supports the Intent; with older FW the calls fail with an error that says so.

| C++ (`rs2::intent_device`) | C | Description |
| --- | --- | --- |
| `set_intent( json )` | `rs2_set_intent` | Check the Intent and store it on the device, replacing one already set |
| `validate_intent( json )` | `rs2_validate_intent` | Run the same checks without storing it |
| `get_intent()` | `rs2_get_intent` | The stored Intent, in the same JSON form |
| `clear_intent()` | `rs2_clear_intent` | Return the device to its behavior without an Intent |
| `is_intent_set()` | `rs2_is_intent_set` | Whether an Intent is set, by any application |
| `is_streaming()` | `rs2_is_intent_device_streaming` | Whether any stream of the device runs, by any application |

Python has the same methods on `intent_device`.

* Set, validate and clear work only while no stream of the device runs.
* The Intent belongs to the device, so every application using it shares the same one.
* While an Intent is set, only the streams it declares can start, and the controls it binds cannot be changed while streaming.
* Without an Intent the device works as usual.

A pipeline can do all of this by itself: with `config::set_as_intent( true )`, `start()` sets an Intent of the streams it resolved, and `stop()` clears it.

## The Intent JSON

The JSON has one entry per sensor, each with its streams and controls:

```json
{
  "sensors": [
    {
      "sensor": "Stereo Module",
      "streams": [
        { "stream": "Depth", "output_format": "Z16", "width": 640, "height": 480, "fps": 30 },
        { "stream": "Infrared", "index": 1, "state": "disabled" }
      ],
      "controls": [
        { "option": "Emitter On Off", "value": false },
        { "composite_option": "Icr Control", "value": 0 }
      ]
    },
    {
      "sensor": "RGB Camera",
      "streams": [
        { "stream": "Color", "output_format": "RGB8", "wire_format": "NV12", "width": 1280, "height": 720, "fps": 30 }
      ]
    }
  ]
}
```

General rules:
* All names are the SDK's own, case-sensitive, as its `*_to_string` functions and `RS2_CAMERA_INFO_NAME` return them.
* A field the SDK does not know is an error, so a typo is never ignored. New fields are only ever added as optional, so a JSON that works today keeps working.
* What is not listed is still declared: a stream as disabled, a control with its current value. The Intent always covers the whole device.

### Sensors

`sensors` is the only field at the top level. It is a list with one entry per sensor; a sensor that is left out has all its streams disabled and all its controls at their current values. `{ "sensors": [] }` declares every stream disabled.

| Field | Required | Value |
| --- | --- | --- |
| `sensor` | Yes | The sensor's name, as `RS2_CAMERA_INFO_NAME` returns it. A sensor is listed once |
| `streams` | No | The sensor's [streams](#streams) to declare |
| `controls` | No | The sensor's [controls](#controls) to declare |

A stream or control belongs to the sensor that offers it. On a D585 and a D585 Dual RGB these are:

| Sensor | Streams | Controls |
| --- | --- | --- |
| `Stereo Module` | `Depth`, `Infrared` 1 and 2; on a D585 Dual RGB also `Color` 1 and 2 | See [Controls](#controls) |
| `RGB Camera` (not on a D585 Dual RGB) | `Color` | See [Controls](#controls) |
| `Motion Module` | `Gyro`, `Accel` | None |
| `Perception` | `Object Detection`, `Occupancy`, `Labeled Point Cloud`, `Point Cloud` | None |

### Streams

Each entry declares one stream of the sensor, with the values of one of its stream profiles. **A stream that is not listed is disabled.**

| Field | Required | Value |
| --- | --- | --- |
| `stream` | Yes | Stream type, as `rs2_stream_to_string` names it: `Depth`, `Infrared`, `Color`, ... |
| `index` | No | Stream index, 0 if left out |
| `state` | No | `enabled` (default) or `disabled` |
| `output_format` | Yes, when enabled | Format the application gets, as `rs2_format_to_string` names it |
| `wire_format` | **No** | Format the device sends, as `rs2_format_to_string` names it |
| `width`, `height` | Yes, when enabled | Resolution of the profile |
| `fps` | Yes, when enabled | Frame rate of the profile |

**`stream` and `index`** together name the stream, and a stream is listed once. `index` is 0 for a stream the sensor has once, and can be left out for it. It is 1 or 2 for the two `Infrared` streams (left and right) and for the two `Color` streams of a D585 Dual RGB. `stream_profile::stream_index()` returns it.

**`state`** switches a stream off without removing its entry: `disabled` is the same as not listing the stream. The other fields of a disabled entry can stay or be left out, and are not checked, so a disabled entry needs only `stream`, and `index` unless it is 0.

**`output_format`**, **`width`**, **`height`** and **`fps`** must be those of a stream profile the sensor offers, as `get_stream_profiles()` lists them (also shown by `rs-enumerate-devices`). The output format is the format of the frames the application gets, after any conversion by the SDK: `RGB8` and `BGR8` can come from the same camera data, and the Intent tells them apart. A profile without a resolution has `width` and `height` 0: `Gyro`, `Accel` and `Object Detection`.

**`wire_format`** is optional, and most applications leave it out. It is the format in which the device sends the stream, before SDK conversion, e.g. `NV12` for `RGB8`, or `Y8I` for `Infrared` `Y8`. Some output formats can be converted from more than one wire format, e.g. `Color` `RGB8` from `NV12` (the default), `H264` or `MJPEG`, decoded by the SDK (`H264` where the platform has a decoder). The sensor's `get_wire_formats( profile )` (`rs2_get_wire_formats`) lists them, the default first:
* Left out, the default is declared.
* Given, it must be one of those, or the Intent is rejected with the ones it can be. While the Intent is set, `open()` reads the stream in that format, in every application, as the device admits no other.

Without an Intent, an application chooses the wire format when it opens the stream: `sensor.open( profile, wire_format )` (`rs2_open_multiple_with_wire_formats`), or `config.set_wire_format( stream, wire_format, index )` (`rs2_config_set_wire_format`) for a pipeline. With an Intent set, that choice must be the declared one.

### Controls

Only a few controls change what the device can stream: the Intent binds those, and only those can be listed. **A control that is not listed is declared with its current value.**

| Field | Required | Value |
| --- | --- | --- |
| `option` | One of the two | Option name, as `rs2_option_to_string` names it |
| `composite_option` | One of the two | Composite option name, as `rs2_composite_option_id_to_string` names it |
| `value` | Yes | The value the control will have when streams start |

**`value`** of an `option` is a number in the option's range, a boolean for an on / off option, or the description of a value as `get_option_value_description()` returns it (e.g. `"Internal"`). The `value` of a `composite_option` is its first parameter, which selects its mode (0 is off).

The Intent does not change a control. A declared value is what the control must be when a stream starts: if it is different, the device refuses the start and names the control. Set the option first, then declare it.

On a D585 and a D585 Dual RGB the Intent binds:

| Sensor | Field | Name |
| --- | --- | --- |
| `Stereo Module` | `composite_option` | `Decimation Filter Dpp`, `Temporal Filter Dpp`, `Icr Control` |
| `Stereo Module` | `option` | `Emitter On Off`, `Inter Cam Sync Mode`; `Enable Aligned Depth` (not on a D585 Dual RGB); `Passive Depth Mode` and `Dual Rgb Rectification` (D585 Dual RGB only) |
| `RGB Camera` | `option` | `Auto Exposure Priority` |

`get_intent()` lists the ones a connected device has, with their values.

## Reading the Intent back

`get_intent()` returns the stored Intent in the same JSON form, which `set_intent()` accepts as is:

* Only enabled streams are listed, each with its `index` and `wire_format`, and no `state`.
* Every bound control is listed. With an Intent set, its value is the declared one; with none, its current one.
* With no Intent set, every sensor's `streams` is empty.
* If another tool set the Intent without an output format, `output_format` is the format the SDK converts that wire format into by default, e.g. `RGB8` for `NV12`.

Values are numbers, also for on / off options. A D585 returns, e.g.:

```json
{
    "sensors": [
        {
            "controls": [
                { "composite_option": "Decimation Filter Dpp", "value": 0 },
                { "composite_option": "Temporal Filter Dpp", "value": 0 },
                { "composite_option": "Icr Control", "value": 0 },
                { "option": "Enable Aligned Depth", "value": 0 },
                { "option": "Emitter On Off", "value": 0 },
                { "option": "Inter Cam Sync Mode", "value": 2 }
            ],
            "sensor": "Stereo Module",
            "streams": [
                { "fps": 30, "height": 480, "index": 0, "output_format": "Z16", "stream": "Depth", "width": 640, "wire_format": "Z16" }
            ]
        },
        {
            "controls": [ { "option": "Auto Exposure Priority", "value": 0 } ],
            "sensor": "RGB Camera",
            "streams": [
                { "fps": 30, "height": 720, "index": 0, "output_format": "RGB8", "stream": "Color", "width": 1280, "wire_format": "NV12" }
            ]
        }
    ]
}
```

To change only the `output_format` of an Intent read back, also remove its `wire_format`, as another output format may come from another wire format.

## JSON examples

Depth only; every other stream is disabled and every control keeps its current value:

```json
{ "sensors": [ { "sensor": "Stereo Module",
                 "streams": [ { "stream": "Depth", "output_format": "Z16", "width": 1280, "height": 720, "fps": 30 } ] } ] }
```

Depth, both infrared streams, and the emitter on:

```json
{ "sensors": [ { "sensor": "Stereo Module",
                 "streams": [ { "stream": "Depth", "output_format": "Z16", "width": 640, "height": 480, "fps": 30 },
                              { "stream": "Infrared", "index": 1, "output_format": "Y8", "width": 640, "height": 480, "fps": 30 },
                              { "stream": "Infrared", "index": 2, "output_format": "Y8", "width": 640, "height": 480, "fps": 30 } ],
                 "controls": [ { "option": "Emitter On Off", "value": true } ] } ] }
```

Color as BGR8 with its wire format stated, and the IMU:

```json
{ "sensors": [ { "sensor": "RGB Camera",
                 "streams": [ { "stream": "Color", "output_format": "BGR8", "wire_format": "NV12", "width": 1280, "height": 720, "fps": 30 } ] },
               { "sensor": "Motion Module",
                 "streams": [ { "stream": "Gyro", "output_format": "MOTION_XYZ32F", "width": 0, "height": 0, "fps": 200 },
                              { "stream": "Accel", "output_format": "MOTION_XYZ32F", "width": 0, "height": 0, "fps": 100 } ] } ] }
```

Object detection, with the depth and color it works on:

```json
{ "sensors": [ { "sensor": "Stereo Module",
                 "streams": [ { "stream": "Depth", "output_format": "Z16", "width": 1280, "height": 720, "fps": 30 } ],
                 "controls": [ { "option": "Enable Aligned Depth", "value": true } ] },
               { "sensor": "RGB Camera",
                 "streams": [ { "stream": "Color", "output_format": "RGB8", "width": 1280, "height": 720, "fps": 30 } ] },
               { "sensor": "Perception",
                 "streams": [ { "stream": "Object Detection", "output_format": "Y8", "width": 0, "height": 0, "fps": 30 } ] } ] }
```

A D585 Dual RGB, where both color streams belong to the `Stereo Module`:

```json
{ "sensors": [ { "sensor": "Stereo Module",
                 "streams": [ { "stream": "Depth", "output_format": "Z16", "width": 640, "height": 480, "fps": 30 },
                              { "stream": "Color", "index": 1, "output_format": "RGB8", "width": 640, "height": 480, "fps": 30 },
                              { "stream": "Color", "index": 2, "output_format": "RGB8", "width": 640, "height": 480, "fps": 30 } ] } ] }
```

A file that keeps the infrared stream's line but switches it off:

```json
{ "sensors": [ { "sensor": "Stereo Module",
                 "streams": [ { "stream": "Depth", "output_format": "Z16", "width": 640, "height": 480, "fps": 30 },
                              { "stream": "Infrared", "index": 1, "state": "disabled", "output_format": "Y8", "width": 640, "height": 480, "fps": 30 } ] } ] }
```

Whether a combination can run is the device's decision: a JSON the SDK accepts can still be rejected by the device (see [Errors](#errors)).

## Errors

A call fails with a message naming the entry at fault, as its place in the JSON:

| Message | Meaning |
| --- | --- |
| `Intent sensors[0].streams[1]: unknown key 'format'` | Found by the SDK; nothing was sent to the device |
| `Intent sensors[0].streams[0]: Color is not a stream of Stereo Module` | The stream is listed under another sensor than the one that offers it |
| `Intent sensors[0].streams[0].wire_format: Depth 1280x720 Z16 @ 30 Hz cannot be converted from YUYV, only from Z16` | The `wire_format` is not one of `get_wire_formats()` |
| `Set Intent rejected by the device: Intent sensors[1].streams[0] Color RGB8 1280x720 @ 30: Constraint, device rule 10` | The device cannot serve this set of streams and controls |
| `Set Intent requires all streams of the device to be stopped` | Stop streaming first |

While an Intent is set, a stream it does not allow fails at `open()` or `start()`, with an error naming the stream or the control. The device checks what it sends, so another output format of the same wire format still opens, e.g. `BGR8` where `RGB8` was declared.

## Code examples

* C++: [rs-intent](../examples/intent) declares the default Depth and Color streams, streams them, shows an undeclared stream being refused, and runs a pipeline under an Intent.
* Python: [d500-intent.py](../wrappers/python/examples/d500-intent.py) does the same.
