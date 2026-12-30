// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "dual-rgb-rectify-filter.h"
#include <librealsense2/hpp/rs_processing.hpp>
#include "core/sensor-interface.h"
#include "core/video.h"
#include "environment.h"
#include "stream.h"   // rs2_stream_profile -> stream_profile_interface
#include <rsutils/json.h>
#include <algorithm>
#include <cstring>

#ifdef RS2_USE_CUDA
#include "cuda/cuda-rggb.cuh"
#include "rsutils/accelerators/gpu.h"   // rsutils::rs2_is_gpu_available
#endif

namespace librealsense {

namespace {

// How the filter rectifies: the dual-RGB eyes are the IR imagers, so both are rectified exactly as the ASIC
// rectifies the IR:
// - source camera: each eye's raw calibration, from its color profile's intrinsics;
// - rotation: each eye is turned by its own rotation into the rectified frame, its Color -> Infrared
//   extrinsics (the coefficients table's world2left / world2right);
// - output camera: the firmware's rectified camera (Krect), the Infrared 1 intrinsics at the same resolution.
// The result lines up with the IR / depth. The rotations and Krect come from the camera's sensor when live, and
// from the filter's recorded settings on playback. Fallbacks, for recordings made before these were recorded:
// without rotations the eyes are rectified to each other (Bouguet, from the left -> right extrinsics); without a
// Krect at that size the output camera is the left fx and the image center.
fw_rectification read_fw_rectification( sensor_interface const & sensor )
{
    fw_rectification fw;
    std::shared_ptr< stream_profile_interface > ir[2], color[2];   // any profile: extrinsics are per stream
    for( auto & p : sensor.get_stream_profiles() )
    {
        const int eye = p->get_stream_index() - 1;
        if( eye != 0 && eye != 1 )
            continue;
        if( p->get_stream_type() == RS2_STREAM_COLOR && ! color[eye] )
            color[eye] = p;
        if( p->get_stream_type() != RS2_STREAM_INFRARED )
            continue;
        if( ! ir[eye] )
            ir[eye] = p;
        auto vp = std::dynamic_pointer_cast< video_stream_profile_interface >( p );
        if( eye != 0 || ! vp || vp->get_format() == RS2_FORMAT_Y16 )   // Y16 is the unrectified IR: no intrinsics
            continue;
        const int w = (int)vp->get_width(), h = (int)vp->get_height();
        if( fw.find_krect( w, h ) )
            continue;
        try
        {
            auto k = vp->get_intrinsics();
            if( k.fx > 0.f && k.fy > 0.f )
                fw.krect.push_back( { w, h, { k.fx, k.fy, k.ppx, k.ppy } } );
        }
        catch( std::exception const & e )
        {
            LOG_DEBUG( "RGB Rectification: no IR intrinsics at " << w << "x" << h << ": " << e.what() );
        }
    }

    auto & graph = environment::get_instance().get_extrinsics_graph();
    rs2_extrinsics to_ir[2];
    if( ir[0] && ir[1] && color[0] && color[1] && graph.try_fetch_extrinsics( *color[0], *ir[0], &to_ir[0] )
        && graph.try_fetch_extrinsics( *color[1], *ir[1], &to_ir[1] ) )
    {
        rect::rotation_row_major( to_ir[0], fw.R_left );
        rect::rotation_row_major( to_ir[1], fw.R_right );
        fw.has_rotations = true;
    }
    return fw;
}

rsutils::json to_json( fw_rectification const & fw )
{
    auto j = rsutils::json::object();
    auto krect = rsutils::json::array();
    for( auto & c : fw.krect )
        krect.push_back( { { "width", c.width }, { "height", c.height },
                           { "fx", c.k.fx }, { "fy", c.k.fy }, { "ppx", c.k.ppx }, { "ppy", c.k.ppy } } );
    j["krect"] = std::move( krect );
    if( fw.has_rotations )
    {
        j["left-rotation"] = std::vector< float >( fw.R_left, fw.R_left + 9 );
        j["right-rotation"] = std::vector< float >( fw.R_right, fw.R_right + 9 );
    }
    return j;
}

fw_rectification from_json( rsutils::json const & j )
{
    fw_rectification fw;
    for( auto & c : j.at( "krect" ) )
        fw.krect.push_back( { c.at( "width" ).get< int >(), c.at( "height" ).get< int >(),
                              { c.at( "fx" ).get< float >(), c.at( "fy" ).get< float >(),
                                c.at( "ppx" ).get< float >(), c.at( "ppy" ).get< float >() } } );
    if( j.contains( "left-rotation" ) )
    {
        auto left = j.at( "left-rotation" ).get< std::vector< float > >();
        auto right = j.at( "right-rotation" ).get< std::vector< float > >();
        if( left.size() != 9 || right.size() != 9 )
            throw invalid_value_exception( "expected 3x3 rotations" );
        std::copy( left.begin(), left.end(), fw.R_left );
        std::copy( right.begin(), right.end(), fw.R_right );
        fw.has_rotations = true;
    }
    return fw;
}

}  // namespace

rect::pinhole const * fw_rectification::find_krect( int width, int height ) const
{
    for( auto & c : krect )
        if( c.width == width && c.height == height )
            return &c.k;
    return nullptr;
}

static void filter_color( stream_filter & filter )
{
    // Only act on color streams; everything else passes through.
    filter.stream = RS2_STREAM_COLOR;
    filter.format = RS2_FORMAT_RGB8;
}

dual_rgb_rectify_filter::dual_rgb_rectify_filter( std::weak_ptr< sensor_interface const > sensor )
    : stream_filter_processing_block( "RGB Rectification" )
    , _sensor( sensor )
{
    filter_color( _stream_filter );
}

dual_rgb_rectify_filter::dual_rgb_rectify_filter( rsutils::json const & settings )
    : stream_filter_processing_block( "RGB Rectification" )
{
    filter_color( _stream_filter );
    if( ! settings.is_null() )
    {
        try
        {
            _recorded = from_json( settings );
        }
        catch( std::exception const & e )
        {
            LOG_WARNING( "RGB Rectification: invalid recorded calibration: " << e.what() );
        }
    }
}

dual_rgb_rectify_filter::~dual_rgb_rectify_filter()
{
    // Lock so free_device_maps() can't race an in-flight process_frame() on the other pin's thread.
    std::lock_guard< std::mutex > lock( _mutex );
    free_device_maps();
}

void dual_rgb_rectify_filter::free_device_maps()
{
#ifdef RS2_USE_CUDA
    for( int i = 0; i < 2; ++i )
    {
        rscuda::rggb_cuda_free( _dmap_sx[i] );
        rscuda::rggb_cuda_free( _dmap_sy[i] );
        _dmap_sx[i] = nullptr;
        _dmap_sy[i] = nullptr;
    }
#endif
}

fw_rectification dual_rgb_rectify_filter::get_fw_rectification() const
{
    auto sensor = _sensor.lock();
    return sensor ? read_fw_rectification( *sensor ) : _recorded;
}

rsutils::json dual_rgb_rectify_filter::get_settings() const
{
    auto fw = get_fw_rectification();
    if( fw.krect.empty() && ! fw.has_rotations )
        return {};
    return to_json( fw );
}

void dual_rgb_rectify_filter::ensure_maps()
{
    if( ! _p0 || ! _p1 )
        return;

    // Both color eyes stream at the same selected output resolution; build the rectification at
    // that geometry. The color profile intrinsics are already resolution-correct -- for the D401
    // GMSL get_color_intrinsics reports the native 1288x808 calibration transformed by the same
    // center-crop + bilinear-scale the image path applies (rggb_converter / crop_scale_rgb8), so we
    // use them as-is. (The old path hardcoded the native 1288x808 size, which no advertised
    // resolution matches -> the map geometry never lined up with the frame and rectify never ran.)
    const int out_w = _p0.width(), out_h = _p0.height();
    if( out_w <= 0 || out_h <= 0 )
        return;

    rs2_intrinsics inL = _p0.get_intrinsics();
    rs2_intrinsics inR = _p1.get_intrinsics();

    // Rectify as the firmware rectifies the IR (see read_fw_rectification)
    fw_rectification fw;
    try
    {
        fw = get_fw_rectification();
    }
    catch( std::exception const & e )
    {
        LOG_WARNING( "RGB Rectification: failed to read the firmware rectification: " << e.what() );
    }
    const rect::pinhole * out_k = fw.find_krect( out_w, out_h );
    if( ! out_k )   // e.g. an old recording: the output geometry then differs from live
        LOG_INFO( "RGB Rectification: no IR at " << out_w << "x" << out_h
                                                 << "; rectifying to the left fx and the image center" );
    if( fw.has_rotations )
        _rc = rect::compute_with_rotations( inL, inR, fw.R_left, fw.R_right, out_w, out_h, out_k );
    else
    {
        LOG_INFO( "RGB Rectification: no Color -> IR rotations; rectifying the eyes to each other" );
        _rc = rect::compute( inL, inR, _p0.get_extrinsics_to( _p1 ), out_w, out_h, out_k );
    }
    _maps_w = out_w;   // remember the geometry these tables were built for, so a resolution change
    _maps_h = out_h;   // invalidates them (see process_frame) instead of cutting the frame.
    _ready = true;

    // The rectified image is a pinhole projection with the rectified camera _rc.out (see
    // rect::build_table), and the source distortion has been remapped out. Clone
    // each eye's profile with those intrinsics so consumers that deproject (rs2_deproject_pixel_to_point,
    // pointcloud, align) get the geometry of the image we actually hand them.
    auto rectified_intrinsics = [&]( const rs2::video_stream_profile & src ) {
        rs2_intrinsics in = src.get_intrinsics();
        in.fx = _rc.out.fx;
        in.fy = _rc.out.fy;
        in.ppx = _rc.out.ppx;
        in.ppy = _rc.out.ppy;
        in.model = RS2_DISTORTION_NONE;
        for( auto & c : in.coeffs )
            c = 0.f;
        return in;
    };
    _tgt_p[0] = _p0.clone( _p0.stream_type(), _p0.stream_index(), _p0.format(), out_w, out_h, rectified_intrinsics( _p0 ) );
    _tgt_p[1] = _p1.clone( _p1.stream_type(), _p1.stream_index(), _p1.format(), out_w, out_h, rectified_intrinsics( _p1 ) );

#ifdef RS2_USE_CUDA
    // Upload the (constant) remap tables to the device once so the GPU remap reads them directly.
    if( rsutils::rs2_is_gpu_available() )
    {
        const size_t lbytes = _rc.left.sx.size()  * sizeof( float );
        const size_t rbytes = _rc.right.sx.size() * sizeof( float );
        _dmap_sx[0] = rscuda::rggb_cuda_alloc_upload( _rc.left.sx.data(),  lbytes );
        _dmap_sy[0] = rscuda::rggb_cuda_alloc_upload( _rc.left.sy.data(),  lbytes );
        _dmap_sx[1] = rscuda::rggb_cuda_alloc_upload( _rc.right.sx.data(), rbytes );
        _dmap_sy[1] = rscuda::rggb_cuda_alloc_upload( _rc.right.sy.data(), rbytes );
    }
#endif
}

rs2::frame dual_rgb_rectify_filter::process_frame( const rs2::frame_source & source, const rs2::frame & f )
{
    auto vf = f.as< rs2::video_frame >();
    if( ! vf || vf.get_profile().format() != RS2_FORMAT_RGB8 )
        return f;

    // Both color pins' threads call this on one shared instance; serialize all shared-state access
    // (profiles, _ready, maps, _rc, _tmp, device pointers) and the internal free_device_maps() call.
    std::lock_guard< std::mutex > lock( _mutex );

    const int idx = vf.get_profile().stream_index();
    if( idx != 1 && idx != 2 )
        return f;   // not one of the two stereo-imager colors
    const int eye = idx - 1;   // D401/D405 number their imagers like IR: Color 1 is the left eye, Color 2 the right

    // If the stream resolution changed since the maps were built, they are for the old geometry and
    // would remap into only part of the frame (e.g. 848-wide maps into a 1280 frame -> right ~34%
    // black). Drop the cached maps + captured profiles so they rebuild at the new size.
    if( _ready && ( vf.get_width() != _maps_w || vf.get_height() != _maps_h ) )
    {
        free_device_maps();
        _p0 = rs2::video_stream_profile{};
        _p1 = rs2::video_stream_profile{};
        _tgt_p[0] = rs2::stream_profile{};
        _tgt_p[1] = rs2::stream_profile{};
        _ready = false;
    }

    if( auto vsp = vf.get_profile().as< rs2::video_stream_profile >() )
    {
        rs2::video_stream_profile & p = eye == 0 ? _p0 : _p1;
        if( ! p ) p = vsp;
    }

    if( ! _ready )
    {
        ensure_maps();
        if( ! _ready )
            return f;   // pass through until both eyes' calibration is available
    }

    const rect::remap_table & t = ( eye == 1 ) ? _rc.right : _rc.left;
    const int w = vf.get_width(), h = vf.get_height();
    const int src_stride = vf.get_stride_in_bytes();   // honor the frame's real (possibly padded) stride
    if( t.w > w || t.h > h )
        return f;   // unexpected geometry; don't touch
    if( ! _tgt_p[eye] )
        return f;   // no rectified profile to advertise; better to pass the frame through unchanged

    rs2::frame tgt = source.allocate_video_frame( _tgt_p[eye], f );
    auto tvf = tgt.as< rs2::video_frame >();
    if( ! tvf )
        return f;
    uint8_t * dst = static_cast< uint8_t * >( const_cast< void * >( tvf.get_data() ) );
    const int dstride = tvf.get_stride_in_bytes();

#ifdef RS2_USE_CUDA
    // GPU remap straight into the output frame (in place under zero-copy, no host round-trip).
    if( rsutils::rs2_is_gpu_available() && _dmap_sx[eye] && _dmap_sy[eye] )
    {
        rscuda::rggb_remap_rgb8_cuda( static_cast< const uint8_t * >( vf.get_data() ), w, h, src_stride,
                                      static_cast< const float * >( _dmap_sx[eye] ),
                                      static_cast< const float * >( _dmap_sy[eye] ),
                                      t.w, t.h, dst, dstride );
        return tgt;
    }
#endif

    // CPU: rectify the real-width content into scratch, then place it (left-aligned) into the
    // output frame (any padding columns stay zero), so the stream's advertised geometry is unchanged.
    _tmp.resize( (size_t)t.w * t.h * 3 );
    rect::remap_rgb8( static_cast< const uint8_t * >( vf.get_data() ), w, h, src_stride, t, _tmp.data() );
    const int rows = std::min( h, t.h );   // never read past the (t.h-row) remap scratch
    for( int y = 0; y < rows; ++y )
    {
        std::memcpy( dst + (size_t)y * dstride, _tmp.data() + (size_t)y * t.w * 3, (size_t)t.w * 3 );
        if( w > t.w )
            std::memset( dst + (size_t)y * dstride + t.w * 3, 0, (size_t)( w - t.w ) * 3 );
    }
    for( int y = rows; y < h; ++y )        // frame taller than the table: zero the remaining rows
        std::memset( dst + (size_t)y * dstride, 0, (size_t)w * 3 );
    return tgt;
}

}  // namespace librealsense
