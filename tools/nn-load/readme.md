# rs-nn-load Tool

## Goal
`rs-nn-load` is a console application for uploading an NN model package from the Perception Service to a camera.

## Supported Cameras
D585 and D585F over USB or GMSL, and D555 over USB, with firmware that supports NN model upload. Other cameras, including D535 and D585S, and D555 over Ethernet, don't support it. Run `rs-nn-load -l` to check a camera.

## Prerequisites
- A package the camera accepts: a locked camera takes only packages signed with its key, and only with firmware that checks NN package signatures. Older firmware refuses every upload to a locked camera, even though `rs-nn-load -l` lists the camera as supported.
- No NN stream (Object Detection or Custom NN) may be streaming during the upload; other streams, e.g. Occupancy, may.

## Usage
Run `rs-nn-load -l` to list the connected cameras that accept NN models and whether upload is available on each:

```
Connected NN loader devices:
1) RealSense D585 s/n 541522320235, firmware version: 7.61.47203.18002, upload supported
```

Then upload a package with `rs-nn-load -f <package>`, adding `-s <serial_number>` when more than one such camera is connected:

```
Uploading DamoYolo.hkrp to RealSense D585 s/n 541522320235. Please don't disconnect the device!
NN model upload progress: 100[%]
NN model installed, waiting for the device to reconnect...
Device 541522320235 reconnected with the new NN model
```

When the install is done the camera resets and comes back with the new model. If the upload does not complete, wait a minute before reconnecting the camera, as it may still be writing the model, then upload again.

A full firmware update replaces slot 2 with the content of the firmware image, so upload a custom network (`--slot 2`) again after updating the firmware.

## Command Line Parameters

|Flag   |Description   |Default|
|---|---|---|
|`-l`|List the connected devices that accept NN models||
|`-f <path>`|Path of the NN model package||
|`-s <serial_number>`|The device to upload to, mandatory if more than one is connected||
|`--target <flash\|ddr>`|Where to store the model; only `flash` is supported|`flash`|
|`--slot <number>`|Model slot: 0 for Object Detection weights, 2 for a custom network (code + weights)|0|
|`--no-activate`|Store the model without activating it; not supported yet||
