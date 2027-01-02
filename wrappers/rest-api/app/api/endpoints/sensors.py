# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""
REST API endpoints for sensor enumeration and per-sensor streaming control.

Each sensor is driven as the SDK's rs2::sensor: open -> start -> stop -> close, one route each.
Unlike the pipeline's /stream/* endpoints, each sensor (depth, color, IMU) runs on its own.
"""

from fastapi import APIRouter, Depends, Path, Response
from typing import Annotated, List, Optional, Union

from app.models.sensor import SensorInfo, SensorOpenRequest, StreamProfile
from app.api.dependencies import get_camera, get_sensor
from app.services.camera import Camera
from app.services.sensor import Sensor

router = APIRouter()

# Profiles from the sensor's stream_profiles, e.g. depth + IR; {"profiles": [...]} is the deprecated form
Profiles = Union[List[StreamProfile], SensorOpenRequest]


def _rows(request: Profiles, response: Response) -> List[StreamProfile]:
    if isinstance(request, list):
        return request
    response.headers["Deprecation"] = "@1797724800"  # RFC 9745: since 2026-12-20
    return request.profiles


@router.get("/", response_model=List[SensorInfo])
def get_sensors(
    camera: Camera = Depends(get_camera),
):
    """
    Get a list of all sensors for a specific RealSense device.
    """
    return [s.info() for s in camera.sensors]


@router.get("/{sensor_index}", response_model=SensorInfo)
def get_sensor_info(
    sensor: Sensor = Depends(get_sensor),
):
    """
    Get details of a specific sensor for a RealSense device.
    """
    return sensor.info()


@router.get("/{sensor_index}/camera_active_streams", response_model=List[StreamProfile])
def get_camera_active_streams(
    sensor: Sensor = Depends(get_sensor),
):
    """
    Every stream the camera runs for this sensor, as the SDK's sensor.get_camera_active_streams(): also
    those it started for another stream (e.g. Depth for Occupancy Grid).
    """
    return sensor.camera_active_streams()


@router.post("/{sensor_index}/open")
def open_sensor(
    sensor_index: Annotated[int, Path(ge=0)],
    request: Profiles,
    response: Response,
    camera: Camera = Depends(get_camera),
):
    """
    Open a sensor with profiles from its `stream_profiles` (several for e.g. depth + IR),
    as the SDK's sensor.open() does; start it next. A running Perception sensor opens more streams.
    """
    return camera.open_sensor(sensor_index, _rows(request, response))


@router.post("/{sensor_index}/start")
def start_sensor(
    sensor_index: Annotated[int, Path(ge=0)],
    camera: Camera = Depends(get_camera),
):
    """Start streaming from an opened sensor, as the SDK's sensor.start() does."""
    return camera.start_sensor(sensor_index)


@router.post("/{sensor_index}/stop")
def stop_sensor(
    sensor_index: Annotated[int, Path(ge=0)],
    camera: Camera = Depends(get_camera),
):
    """Stop streaming from a sensor, as the SDK's sensor.stop() does; it stays open. Others keep streaming."""
    return camera.stop_sensor(sensor_index)


@router.post("/{sensor_index}/close")
def close_sensor(
    sensor_index: Annotated[int, Path(ge=0)],
    response: Response,
    request: Optional[Profiles] = None,
    camera: Camera = Depends(get_camera),
):
    """
    Close a stopped sensor, freeing it, as the SDK's sensor.close() does; with profiles, only those
    streams, while the others keep streaming (Perception sensor).
    """
    return camera.close_sensor(sensor_index, None if request is None else _rows(request, response))
