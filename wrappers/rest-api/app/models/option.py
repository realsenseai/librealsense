# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

from pydantic import BaseModel
from typing import Dict, Optional, Union

class OptionUpdate(BaseModel):
    value: float

class OptionInfo(BaseModel):
    """One option, as rs2::options reports it; the map holding it, or the URL it came from, names it"""
    name: str  # the SDK's, e.g. "Laser Power"
    description: str
    current_value: Optional[Union[float, int, bool, str]]  # by the option's type in the SDK; null: can't be read now, like temperature when not streaming
    default_value: Optional[float]  # these four null: the SDK could not read the range
    min_value: Optional[float]
    max_value: Optional[float]
    step: Optional[float]
    read_only: bool
    stream: str  # the stream it belongs to, as the SDK's get_option_stream; any if to none
    value_descriptions: Dict[str, str]  # each value's label, as far as the SDK has them; often none

class AdvancedControl(BaseModel):
    """One advanced-mode field, as the SDK reports its group: value, minimum and maximum"""
    current_value: Union[int, float]
    min_value: Union[int, float]
    max_value: Union[int, float]
    integer: bool  # an int field: JSON alone loses the difference between 10 and 10.0

class FilterInfo(BaseModel):
    """One post-processing filter; the map holding it names it"""
    enabled: bool
    options: Dict[str, OptionInfo]
