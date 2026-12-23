# rs-segmentation Sample

## Overview

This sample streams color and the RGB segmentation mask of a D585, and draws the labels of the mask over the color image.
Each mask pixel holds 0 for no class, or its `rs2_segmentation_class` + 1: floor is green, person red and forklift blue; pixels without a class show the plain color image.

## Requirements

- A D585 over USB.
- FW that offers the mask (`RS2_STREAM_SEGMENTATION` profiles): 7.63.59102.19930 or later.
- The camera segments only the classes its FW supports; asking for another one stops the example with a message that names the supported ones.

## Usage

Choose the classes to segment on the command line; with neither flag, the floor is segmented:
```
rs-segmentation                     # floor only
rs-segmentation --person            # people only
rs-segmentation --floor --person    # floor and people
```

## Expected Output

A window shows the color stream with the segmented labels blended on top of it.

If no frames arrive for 10 seconds, the example stops with a message. This happens on a D585 in dual RGB configuration when its FW does not stream the mask and color together; use the dedicated color sensor configuration there (`RS2_OPTION_SENSORS_CONFIG_MODE` 0, then a hardware reset).

## Code Overview

The mask is a stream of the Perception sensor. Its stream index is an `rs2_segmentation_output`: `RS2_SEGMENTATION_OUTPUT_RGB_MASK` lines up with the color image of the RGB camera, at 640x360 Y8. The camera runs it next to color at 640x360 only:
```cpp
cfg.enable_stream( RS2_STREAM_COLOR, 640, 360, RS2_FORMAT_RGB8, 30 );
cfg.enable_stream( RS2_STREAM_SEGMENTATION, RS2_SEGMENTATION_OUTPUT_RGB_MASK, 640, 360, RS2_FORMAT_Y8, 30 );
```

`RS2_OPTION_SEGMENTATION_MODE` and `RS2_OPTION_SEGMENTATION_CLASS` cannot change while the mask streams, so they are set before `pipe.start()`.
The class option takes a mask of `1 << rs2_segmentation_class`; its range maximum holds every class the camera supports, so the example stops with a message when a requested class is not among them:
```cpp
sensor.set_option( RS2_OPTION_SEGMENTATION_MODE, RS2_SEGMENTATION_MODE_HIGH_SPEED );
int const supported = int( sensor.get_option_range( RS2_OPTION_SEGMENTATION_CLASS ).max );
if( classes & ~supported )
    throw std::runtime_error( "This camera segments: " + class_names( supported ) + ". Not supported: " + class_names( classes & ~supported ) );
sensor.set_option( RS2_OPTION_SEGMENTATION_CLASS, float( classes ) );  // e.g. ( 1 << RS2_SEGMENTATION_CLASS_FLOOR ) | ( 1 << RS2_SEGMENTATION_CLASS_PERSON )
```

Each label gets an RGBA color (transparent for 0, no class), and the colored mask is drawn on the rectangle of the color image.
The mask is scaled to the window with nearest neighbor (`GL_NEAREST`), which never blends two labels into one pixel.

See [Perception](../../doc/perception.md#segmentation-mask) for the mask and its metadata.
