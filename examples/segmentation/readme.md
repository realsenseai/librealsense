# rs-segmentation Sample

## Overview

This sample streams color and the RGB segmentation mask of a D585, and draws the labels of the mask over the color image.
Each mask pixel holds 0 for no class, or its `rs2_segmentation_class` + 1: floor is green, person red and forklift blue; pixels without a class show the plain color image.

## Requirements

- A D585 over USB.
- FW that produces the mask (`RS2_STREAM_SEGMENTATION`).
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

If the mask stops while color goes on, the labels disappear after a second. If no frames arrive for 10 seconds, the example stops with a message.

## Code Overview

The mask is a stream of the Perception sensor. The camera builds it from color and depth (RGB-D), and it lines up with the color image of the RGB camera, at 640x360 Y8. The camera runs it next to color at 640x360 only:
```cpp
cfg.enable_stream( RS2_STREAM_COLOR, 640, 360, RS2_FORMAT_RGB8, 15 );
cfg.enable_stream( RS2_STREAM_SEGMENTATION, 640, 360, RS2_FORMAT_Y8, 15 );
```

`RS2_OPTION_SEGMENTATION_CLASS` cannot change while the mask streams, so it is set before `pipe.start()`.
It takes a mask of `1 << rs2_segmentation_class`; its range maximum holds every class the camera supports, so the example stops with a message when a requested class is not among them:
```cpp
int const supported = int( sensor.get_option_range( RS2_OPTION_SEGMENTATION_CLASS ).max );
if( classes & ~supported )
    throw std::runtime_error( "This camera segments: " + class_names( supported ) + ". Not supported: " + class_names( classes & ~supported ) );
sensor.set_option( RS2_OPTION_SEGMENTATION_CLASS, float( classes ) );  // e.g. ( 1 << RS2_SEGMENTATION_CLASS_FLOOR ) | ( 1 << RS2_SEGMENTATION_CLASS_PERSON )
```

Each label gets an RGBA color (transparent for 0, no class), and the colored mask is drawn on the rectangle of the color image.
The mask is scaled to the window with nearest neighbor (`GL_NEAREST`), which never blends two labels into one pixel.

See [Perception](../../doc/perception.md#segmentation-mask) for the mask and its metadata.
