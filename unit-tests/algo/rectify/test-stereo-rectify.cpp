// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:add-file ../../../src/proc/stereo-rectify.cpp

// rect::compute / compute_with_rotations (the D401/D405 dual-RGB rectification): after rectification a 3D point must land on the same row
// in both eyes, whatever the relative rotation of the two imagers.

#include "../algo-common.h"
#include <src/proc/stereo-rectify.h>
#include <librealsense2/rsutil.h>

#include <algorithm>
#include <cmath>

using namespace librealsense;

namespace {

rs2_intrinsics pinhole( float fx, float ppx, float ppy )
{
    rs2_intrinsics in = {};
    in.width = 1280;
    in.height = 720;
    in.fx = fx;
    in.fy = fx;
    in.ppx = ppx;
    in.ppy = ppy;
    in.model = RS2_DISTORTION_BROWN_CONRADY;
    float coeffs[5] = { -0.05f, 0.03f, 0.0004f, -0.0003f, 0.f };
    for( int i = 0; i < 5; ++i )
        in.coeffs[i] = coeffs[i];
    return in;
}

// rotation vector -> 3x3 row-major
void rotation( const float om[3], float R[9] )
{
    float th = std::sqrt( om[0] * om[0] + om[1] * om[1] + om[2] * om[2] );
    float x = om[0] / th, y = om[1] / th, z = om[2] / th, c = std::cos( th ), s = std::sin( th ), C = 1 - c;
    float m[9] = { c + x * x * C,     x * y * C - z * s, x * z * C + y * s,
                   y * x * C + z * s, c + y * y * C,     y * z * C - x * s,
                   z * x * C - y * s, z * y * C + x * s, c + z * z * C };
    std::copy( m, m + 9, R );
}

// rotation vector -> rs2_extrinsics rotation (column-major)
rs2_extrinsics left_to_right( const float om[3], const float t[3] )
{
    float R[9];
    rotation( om, R );
    rs2_extrinsics e;
    for( int r = 0; r < 3; ++r )
        for( int col = 0; col < 3; ++col )
            e.rotation[col * 3 + r] = R[r * 3 + col];
    for( int i = 0; i < 3; ++i )
        e.translation[i] = t[i];
    return e;
}

void apply( const float R[9], const float p[3], float o[3] )   // row-major
{
    for( int r = 0; r < 3; ++r )
        o[r] = R[r * 3] * p[0] + R[r * 3 + 1] * p[1] + R[r * 3 + 2] * p[2];
}

// The largest row difference (px) between the two rectified eyes over a grid of 3D points at several depths
float max_row_error( const rect::rectification & rc, const rs2_extrinsics & lr )
{
    float worst = 0.f;
    for( float depth : { 0.25f, 0.6f, 1.5f, 4.f } )
        for( float u = -0.5f; u <= 0.5f; u += 0.1f )
            for( float v = -0.3f; v <= 0.3f; v += 0.1f )
            {
                float pl[3] = { u * depth, v * depth, depth };   // in the left camera
                float pr[3];
                rs2_transform_point_to_point( pr, &lr, pl );
                float l[3], r[3];
                apply( rc.R_left, pl, l );
                apply( rc.R_right, pr, r );
                float row_l = rc.out.fy * l[1] / l[2], row_r = rc.out.fy * r[1] / r[2];
                worst = std::max( worst, std::fabs( row_l - row_r ) );
            }
    return worst;
}

}  // namespace


TEST_CASE( "rectified rows align for rotated imagers" )
{
    auto inL = pinhole( 650.f, 642.f, 358.f );
    auto inR = pinhole( 655.f, 637.f, 363.f );
    float t[3] = { -0.018f, 0.0002f, 0.0001f };
    // ~0.6 deg mostly roll (as on a D401), plus the same about each other axis; and a 2 deg rotation
    float rotations[][3] = { { 0.001f, -0.002f, 0.0101f },
                             { 0.0101f, 0.f, 0.f },
                             { 0.f, 0.0101f, 0.f },
                             { 0.f, 0.f, -0.0101f },
                             { 0.02f, -0.015f, 0.025f } };
    for( auto & om : rotations )
    {
        auto lr = left_to_right( om, t );
        auto rc = rect::compute( inL, inR, lr, 1280, 720 );
        CAPTURE( om[0], om[1], om[2] );
        // Turning each eye the wrong half leaves them 2 * om apart: rows ~7 px off for the 0.6 deg roll
        CHECK( max_row_error( rc, lr ) < 0.01f );
    }
}

TEST_CASE( "extrinsics rotation reads back row-major" )
{
    float om[3] = { 0.02f, -0.04f, 0.09f };
    float t[3] = { 0.f, 0.f, 0.f };
    float R[9], got[9];
    rotation( om, R );
    rect::rotation_row_major( left_to_right( om, t ), got );
    for( int i = 0; i < 9; ++i )
        CHECK( got[i] == R[i] );
}


TEST_CASE( "rectification of parallel imagers is identity" )
{
    auto in = pinhole( 650.f, 640.f, 360.f );
    float om[3] = { 1e-12f, 0.f, 0.f };
    float t[3] = { -0.018f, 0.f, 0.f };
    auto rc = rect::compute( in, in, left_to_right( om, t ), 1280, 720 );
    for( int i = 0; i < 9; ++i )
    {
        float expected = ( i % 4 == 0 ) ? 1.f : 0.f;
        CHECK( std::fabs( rc.R_left[i] - expected ) < 1e-6f );
        CHECK( std::fabs( rc.R_right[i] - expected ) < 1e-6f );
    }
}

TEST_CASE( "remap table samples the source pixel of each rectified ray" )
{
    auto inL = pinhole( 650.f, 642.f, 358.f );
    auto inR = pinhole( 655.f, 637.f, 363.f );
    float om[3] = { 0.001f, -0.002f, 0.0101f };
    float t[3] = { -0.018f, 0.0002f, 0.0001f };
    auto lr = left_to_right( om, t );
    // Default output camera (left fx, center), and a given one (as the firmware's rectified IR Krect at 1280x720)
    const rect::pinhole fw_krect = { 644.76f, 645.9f, 643.53f, 358.64f };   // fx != fy: catches a swap
    for( const rect::pinhole * out_k : { (const rect::pinhole *)nullptr, &fw_krect } )
    {
        auto rc = rect::compute( inL, inR, lr, 1280, 720, out_k );
        CAPTURE( out_k != nullptr );
        if( out_k )
        {
            CHECK( rc.out.fx == out_k->fx );
            CHECK( rc.out.fy == out_k->fy );
            CHECK( rc.out.ppx == out_k->ppx );
            CHECK( rc.out.ppy == out_k->ppy );
        }
        else
        {
            CHECK( rc.out.fx == inL.fx );
            CHECK( rc.out.fy == inL.fx );
            CHECK( rc.out.ppx == 640.f );
            CHECK( rc.out.ppy == 360.f );
        }

        // A 3D point seen by both eyes: its source pixel in each eye is what that eye's table holds at the point's
        // rectified pixel. Pick the point on an integer rectified pixel of the left eye so no interpolation is needed.
        const int u = 900, v = 200;
        const float depth = 1.2f;
        float ray[3] = { ( u - rc.out.ppx ) / rc.out.fx, ( v - rc.out.ppy ) / rc.out.fy, 1.f };
        float pl[3];
        for( int r = 0; r < 3; ++r )   // R_left^T * ray
            pl[r] = ( rc.R_left[r] * ray[0] + rc.R_left[3 + r] * ray[1] + rc.R_left[6 + r] * ray[2] ) * depth;
        float src[2];
        rs2_project_point_to_pixel( src, &inL, pl );
        CHECK( std::fabs( rc.left.sx[v * 1280 + u] - src[0] ) < 1e-3f );
        CHECK( std::fabs( rc.left.sy[v * 1280 + u] - src[1] ) < 1e-3f );

        // The same point in the right eye lands on the same rectified row
        float pr[3], r[3];
        rs2_transform_point_to_point( pr, &lr, pl );
        apply( rc.R_right, pr, r );
        CHECK( std::fabs( rc.out.fy * r[1] / r[2] + rc.out.ppy - v ) < 0.01f );
    }
}

TEST_CASE( "firmware rotations rectify each eye into the IR frame" )
{
    // As the coefficients table: each imager's rotation to the frame the ASIC rectifies the IR into (row-major,
    // imager -> rectified), the right imager 18 mm along x in that frame. The eyes are turned differently, so
    // half-and-half (Bouguet) would land elsewhere; given these rotations, both must land exactly in that frame.
    auto inL = pinhole( 650.f, 642.f, 358.f );
    auto inR = pinhole( 655.f, 637.f, 363.f );
    float om_l[3] = { 0.002f, -0.004f, 0.009f }, om_r[3] = { -0.001f, 0.003f, -0.002f };
    float R_l[9], R_r[9];
    rotation( om_l, R_l );
    rotation( om_r, R_r );
    const float c_r[3] = { 0.018f, 0.f, 0.f };   // the right imager's center in the rectified frame
    const rect::pinhole fw_krect = { 644.76f, 645.9f, 643.53f, 358.64f };

    auto rc = rect::compute_with_rotations( inL, inR, R_l, R_r, 1280, 720, &fw_krect );
    for( int i = 0; i < 9; ++i )
    {
        CHECK( rc.R_left[i] == R_l[i] );
        CHECK( rc.R_right[i] == R_r[i] );
    }
    CHECK( rc.out.fx == fw_krect.fx );
    CHECK( rc.out.ppy == fw_krect.ppy );

    // A 3D point (in the rectified frame) on an integer pixel of the output: each eye's table must hold the raw
    // pixel where that eye sees it, so after the remap both eyes show it at the same pixel the IR would
    const int u = 900, v = 200;
    for( float depth : { 0.3f, 1.2f, 4.f } )
    {
        float P[3] = { ( u - fw_krect.ppx ) / fw_krect.fx * depth, ( v - fw_krect.ppy ) / fw_krect.fy * depth, depth };
        float pl[3];
        for( int r = 0; r < 3; ++r )   // imager = R^T * rectified
            pl[r] = R_l[r] * P[0] + R_l[3 + r] * P[1] + R_l[6 + r] * P[2];
        CAPTURE( depth );
        float src[2];
        rs2_project_point_to_pixel( src, &inL, pl );
        CHECK( std::fabs( rc.left.sx[v * 1280 + u] - src[0] ) < 1e-3f );
        CHECK( std::fabs( rc.left.sy[v * 1280 + u] - src[1] ) < 1e-3f );

        // The right eye sees it on the same row v, shifted by the disparity: check the table at the nearest
        // integer pixel, for the point there (relative to the right imager's center, in the rectified frame)
        const int ur = (int)std::lround( u - fw_krect.fx * c_r[0] / depth );
        const float Pr[3] = { P[0] - c_r[0], P[1] - c_r[1], P[2] - c_r[2] };
        CHECK( std::fabs( fw_krect.fy * Pr[1] / Pr[2] + fw_krect.ppy - v ) < 1e-3f );
        float Qr[3] = { ( ur - fw_krect.ppx ) / fw_krect.fx * depth, Pr[1], depth }, qr[3];
        for( int r = 0; r < 3; ++r )
            qr[r] = R_r[r] * Qr[0] + R_r[3 + r] * Qr[1] + R_r[6 + r] * Qr[2];
        rs2_project_point_to_pixel( src, &inR, qr );
        CHECK( std::fabs( rc.right.sx[v * 1280 + ur] - src[0] ) < 1e-3f );
        CHECK( std::fabs( rc.right.sy[v * 1280 + ur] - src[1] ) < 1e-3f );
    }
}
