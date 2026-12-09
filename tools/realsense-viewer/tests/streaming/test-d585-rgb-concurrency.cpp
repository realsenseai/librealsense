// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "viewer-test-helpers.h"

#include <array>


static void run_d585_concurrent_rgb( viewer_test & test, int sessions, int cycles, int hold_seconds )
{
    rs2::device_model * device = nullptr;
    std::shared_ptr< rs2::subdevice_model > stereo, rgb;
    auto find_concurrent_device = [&]
    {
        for( auto & candidate : test.device_models )
        {
            if( ! candidate->dev.supports( RS2_CAMERA_INFO_PRODUCT_ID )
                || std::string( candidate->dev.get_info( RS2_CAMERA_INFO_PRODUCT_ID ) ) != "0C07" )
                continue;

            for( auto & sub : candidate->subdevices )
            {
                bool depth = false, color0 = false, color1 = false, color2 = false;
                for( auto & p : sub->profiles )
                {
                    depth |= p.stream_type() == RS2_STREAM_DEPTH;
                    color0 |= p.stream_type() == RS2_STREAM_COLOR && p.stream_index() == 0;
                    color1 |= p.stream_type() == RS2_STREAM_COLOR && p.stream_index() == 1;
                    color2 |= p.stream_type() == RS2_STREAM_COLOR && p.stream_index() == 2;
                }
                if( depth && color1 && color2 ) stereo = sub;
                if( color0 && !depth ) rgb = sub;
            }
            if( stereo && rgb )
            {
                device = candidate.get();
                return true;
            }
            stereo.reset();
            rgb.reset();
        }
        return false;
    };
    test.wait_until( 80, 0.2f, find_concurrent_device );

    if( ! device )
    {
        IM_ERRORF( "%s", "D585 concurrent RGB USB topology not connected" );
        return;
    }

    auto find_profile = []( std::shared_ptr< rs2::subdevice_model > const & sub,
                            rs2_stream stream, int index, rs2_format format, int fps )
    {
        for( auto & p : sub->profiles )
        {
            auto video = p.as< rs2::video_stream_profile >();
            if( video && p.stream_type() == stream && p.stream_index() == index
                && p.format() == format && p.fps() == fps
                && video.width() == 640 && video.height() == 480 )
                return p;
        }
        return rs2::stream_profile();
    };

    auto depth = find_profile( stereo, RS2_STREAM_DEPTH, 0, RS2_FORMAT_Z16, 15 );
    auto infrared = find_profile( stereo, RS2_STREAM_INFRARED, 1, RS2_FORMAT_Y8, 15 );
    auto left = find_profile( stereo, RS2_STREAM_COLOR, 1, RS2_FORMAT_RGB8, 15 );
    auto right = find_profile( stereo, RS2_STREAM_COLOR, 2, RS2_FORMAT_RGB8, 15 );
    auto regular = find_profile( rgb, RS2_STREAM_COLOR, 0, RS2_FORMAT_RGB8, 30 );
    if( ! depth || ! infrared || ! left || ! right || ! regular )
    {
        IM_ERRORF( "%s", "Required 640x480 Depth/IR/Dual 15 FPS or RGB 30 FPS profile missing" );
        return;
    }

    stereo->update_ui( { depth, infrared, left, right } );
    rgb->update_ui( { regular } );
    IM_CHECK( stereo->get_selected_profiles().size() == 4 );
    IM_CHECK( rgb->get_selected_profiles().size() == 1 );
    std::array< rs2::stream_profile, 4 > base{ depth, infrared, left, right };
    auto frames_arrived = [&]( bool with_regular, bool after_baseline,
                               std::array< unsigned long long, 4 > const & baseline )
    {
        std::lock_guard< std::mutex > lock( test.viewer_model.streams_mutex );
        for( size_t i = 0; i < base.size(); ++i )
        {
            auto it = test.viewer_model.streams.find( base[i].unique_id() );
            if( it == test.viewer_model.streams.end() || it->second.frame_number == 0
                || ! it->second.is_stream_alive()
                || ( after_baseline && it->second.frame_number <= baseline[i] ) )
                return false;
        }
        if( with_regular )
        {
            auto it = test.viewer_model.streams.find( regular.unique_id() );
            if( it == test.viewer_model.streams.end() || it->second.frame_number == 0
                || ! it->second.is_stream_alive() )
                return false;
        }
        return true;
    };
    auto snapshot = [&]()
    {
        std::array< unsigned long long, 4 > numbers{};
        std::lock_guard< std::mutex > lock( test.viewer_model.streams_mutex );
        for( size_t i = 0; i < base.size(); ++i )
        {
            auto it = test.viewer_model.streams.find( base[i].unique_id() );
            if( it != test.viewer_model.streams.end() ) numbers[i] = it->second.frame_number;
        }
        return numbers;
    };
    auto log_frames = [&]( char const * stage )
    {
        std::lock_guard< std::mutex > lock( test.viewer_model.streams_mutex );
        for( auto const & profile : { depth, infrared, left, right, regular } )
        {
            auto it = test.viewer_model.streams.find( profile.unique_id() );
            test.imgui->LogInfo( "%s: %s %d frame=%llu alive=%d", stage,
                rs2_stream_to_string( profile.stream_type() ), profile.stream_index(),
                it == test.viewer_model.streams.end() ? 0ULL : it->second.frame_number,
                it != test.viewer_model.streams.end() && it->second.is_stream_alive() );
        }
    };
    // EP13 PD/OD is deliberately outside this five-image validation.
    bool passed = true;
    for( int session = 0; session < sessions && passed; ++session )
    {
        test.imgui->LogInfo( "Session %d/%d: starting Depth/IR/Dual base (POC EP12)",
                             session + 1, sessions );
        test.click_stream_toggle_on( *device, stereo );
        passed = test.wait_until( 30, 0.5f, [&] { return frames_arrived( false, false, {} ); } );
        log_frames( "base" );
        for( int cycle = 0; cycle < cycles && passed; ++cycle )
        {
            test.imgui->LogInfo( "Dedicated cycle %d/%d", cycle + 1, cycles );
            auto before = snapshot();
            test.click_stream_toggle_on( *device, rgb );
            passed = test.wait_until( 30, 0.5f, [&] { return frames_arrived( true, true, before ); } );
            log_frames( "Dedicated on" );
            for( int second = 0; second < hold_seconds && passed; ++second )
            {
                before = snapshot();
                unsigned long long regular_before = 0;
                {
                    std::lock_guard< std::mutex > lock( test.viewer_model.streams_mutex );
                    auto it = test.viewer_model.streams.find( regular.unique_id() );
                    if( it != test.viewer_model.streams.end() )
                        regular_before = it->second.frame_number;
                }
                // Real wall time: --auto's simulated clock cannot establish a hold.
                test.sleep( 1.f );
                passed = frames_arrived( true, true, before );
                {
                    std::lock_guard< std::mutex > lock( test.viewer_model.streams_mutex );
                    auto it = test.viewer_model.streams.find( regular.unique_id() );
                    passed &= it != test.viewer_model.streams.end()
                        && it->second.frame_number > regular_before;
                }
            }
            if( hold_seconds ) log_frames( "Dedicated hold" );
            test.click_stream_toggle_off( *device, rgb );
            before = snapshot();
            passed &= test.wait_until( 30, 0.5f, [&]
            {
                return ! rgb->streaming && frames_arrived( false, true, before );
            } );
            log_frames( "Dedicated off" );
        }
        if( rgb->streaming ) test.click_stream_toggle_off( *device, rgb );
        if( stereo->streaming ) test.click_stream_toggle_off( *device, stereo );
        // Let asynchronous CLOSE finish; the next session must open a fresh base.
        test.sleep( 1.f );
        passed &= test.wait_until( 20, 0.1f, [&]
        {
            std::lock_guard< std::mutex > lock( test.viewer_model.streams_mutex );
            for( auto const & profile : { depth, infrared, left, right, regular } )
                if( test.viewer_model.streams.find( profile.unique_id() )
                    != test.viewer_model.streams.end() )
                    return false;
            return ! stereo->streaming && ! rgb->streaming;
        } );
        test.imgui->LogInfo( "Session %d/%d stopped", session + 1, sessions );
    }
    IM_CHECK( passed );
}

VIEWER_TEST( "streaming", "d585_concurrent_rgb_independent_toggle" )
{
    run_d585_concurrent_rgb( test, 1, 2, 0 );
}

VIEWER_TEST( "streaming", "d585_concurrent_rgb_reopen_regression" )
{
    // Three full base opens/closes, twelve independent RGB cycles, 36 seconds
    // of five-stream holds with every stream required to advance each second.
    run_d585_concurrent_rgb( test, 3, 4, 3 );
}
