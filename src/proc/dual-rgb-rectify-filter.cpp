// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "dual-rgb-rectify-filter.h"
#include <librealsense2/hpp/rs_processing.hpp>
#include "core/frame-interface.h"
#include "core/sensor-interface.h"
#include "core/video.h"
#include "environment.h"
#include "stream.h"   // rs2_stream_profile -> stream_profile_interface
#include <algorithm>
#include <cstring>

#ifdef RS2_USE_CUDA
#include "cuda/cuda-rggb.cuh"
#include "rsutils/accelerators/gpu.h"   // rsutils::rs2_is_gpu_available
#endif

namespace librealsense {

dual_rgb_rectify_filter::dual_rgb_rectify_filter()
    : stream_filter_processing_block( "RGB Rectification" )
{
    // Only act on color streams; everything else passes through.
    _stream_filter.stream = RS2_STREAM_COLOR;
    _stream_filter.format = RS2_FORMAT_RGB8;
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

namespace {

// The firmware's rectification of the IR pair, from the sensor that produced the color frame. The dual-RGB
// eyes are the IR imagers, so both are rectified exactly as the ASIC rectifies the IR.
struct fw_rectification
{
    // Krect at w x h: the intrinsics of the left IR, which the ASIC rectifies into. Not found without an IR
    // profile at that size (e.g. a recording without IR, or a color size the firmware has no Krect for).
    bool has_krect = false;
    rect::pinhole krect = {};
    // Each eye's rotation into that rectified frame (row-major, imager -> rectified): the Color 1 -> Infrared 1
    // and Color 2 -> Infrared 2 extrinsics, i.e. the coefficients table's world2left / world2right. Not found
    // without the IR streams.
    bool has_rotations = false;
    float R_left[9] = {};
    float R_right[9] = {};
};

fw_rectification find_fw_rectification( const rs2::frame & f, const rs2::stream_profile & color_left,
                                         const rs2::stream_profile & color_right, int w, int h )
{
    fw_rectification fw;
    try
    {
        // Internal API: the frame's sensor may be gone (frames kept past the device), and the C API would
        // dereference it
        auto sensor = reinterpret_cast< frame_interface * >( f.get() )->get_sensor();
        if( ! sensor )
            return fw;
        std::shared_ptr< stream_profile_interface > ir[2];   // any Infrared 1 / 2 profile: extrinsics are per stream
        for( auto & p : sensor->get_stream_profiles() )
        {
            if( p->get_stream_type() != RS2_STREAM_INFRARED )
                continue;
            const int index = p->get_stream_index();
            if( index != 1 && index != 2 )
                continue;
            if( ! ir[index - 1] )
                ir[index - 1] = p;
            if( index != 1 || fw.has_krect )
                continue;
            auto vp = std::dynamic_pointer_cast< video_stream_profile_interface >( p );
            if( ! vp || (int)vp->get_width() != w || (int)vp->get_height() != h )
                continue;
            auto k = vp->get_intrinsics();
            if( ! ( k.fx > 0.f && k.fy > 0.f ) )
                continue;
            fw.krect = { k.fx, k.fy, k.ppx, k.ppy };
            fw.has_krect = true;
        }

        auto & graph = environment::get_instance().get_extrinsics_graph();
        rs2_extrinsics to_ir[2];
        if( ir[0] && ir[1] && graph.try_fetch_extrinsics( *color_left.get()->profile, *ir[0], &to_ir[0] )
            && graph.try_fetch_extrinsics( *color_right.get()->profile, *ir[1], &to_ir[1] ) )
        {
            for( int r = 0; r < 3; ++r )   // rs2_extrinsics rotations are column-major
                for( int c = 0; c < 3; ++c )
                {
                    fw.R_left[r * 3 + c] = to_ir[0].rotation[c * 3 + r];
                    fw.R_right[r * 3 + c] = to_ir[1].rotation[c * 3 + r];
                }
            fw.has_rotations = true;
        }
    }
    catch( const std::exception & e )
    {
        LOG_DEBUG( "RGB Rectification: no firmware rectification: " << e.what() );
    }
    return fw;
}

}  // namespace

void dual_rgb_rectify_filter::ensure_maps( const rs2::frame & f )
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

    // Rectify as the firmware rectifies the IR: each eye turned by its own table rotation, then projected with
    // Krect, so the result lines up with the IR / depth at this resolution
    const auto fw = find_fw_rectification( f, _p0, _p1, out_w, out_h );
    if( ! fw.has_krect )   // e.g. a recording without IR: the output geometry then differs from live
        LOG_INFO( "RGB Rectification: no IR at " << out_w << "x" << out_h
                                                 << "; rectifying to the left fx and the image center" );
    const rect::pinhole * out_k = fw.has_krect ? &fw.krect : nullptr;
    if( fw.has_rotations )
        _rc = rect::compute_with_rotations( inL, inR, fw.R_left, fw.R_right, out_w, out_h, out_k );
    else
    {
        // Without the IR streams, rectify the pair to each other (Bouguet) from the left -> right extrinsics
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
        ensure_maps( f );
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
