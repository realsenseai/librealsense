// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2024 RealSense, Inc. All Rights Reserved.
#pragma once

#include <rsutils/number/float3.h>
#include <cstdint>


namespace rs2 {


using rsutils::number::float3;

// A 0-1 color channel as 0-255
inline uint8_t to_color_byte( float channel ) { return uint8_t( channel * 255.f + .5f ); }


}  // namespace rs2
