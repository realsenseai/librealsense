// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2023 RealSense, Inc. All Rights Reserved.

#pragma once

#include "processing-blocks-factory.h"

#include <vector>
#include <unordered_set>
#include <unordered_map>
#include <map>
#include <memory>
#include <mutex>

namespace librealsense
{
    class frame_interface;

    // Converts frames from camera formats to other (user requested) formats
    // Terminology, since `profiles` are used for many different meanings
    // 1. Camera outputs `raw profiles`
    // 2. Converters (processing blocks) are able to convert `source profiles` to `target profiles`
    // 3. User requests to convert `from profiles` into `to profiles`
    // Sometimes the meaning is similar but the struct internal fields are updated at different times

    class formats_converter
    {
    public:
        void register_converter( const std::vector< stream_profile > & source,
                                        const std::vector< stream_profile > & target,
                                        std::function< std::shared_ptr< processing_block >( void ) > generate_func );
        void register_converter( const processing_block_factory & pbf );
        void register_converters( const std::vector< processing_block_factory > & pbfs );
        void clear_registered_converters();

        // Don't convert to types other then the raw camera formats (use only identity formats)
        // Convert only interleaved formats (Y8I, Y12I), no colored infrared.
        void drop_non_basic_formats();

        // The source format a requested profile must be converted from, where several are possible
        using source_formats = std::unordered_map< stream_profile, rs2_format >;

        stream_profiles get_all_possible_profiles( const stream_profiles & raw_profiles );
        void prepare_to_convert( stream_profiles to_profiles, const source_formats & sources );
        // Converts more profiles while the active ones keep converting; returns the raw profiles that become active
        stream_profiles add_to_convert( stream_profiles to_profiles, const source_formats & sources );
        // Stops converting these profiles; returns the raw profiles no other active profile uses
        stream_profiles remove_from_convert( const stream_profiles & to_profiles );

        stream_profiles get_active_source_profiles() const;
        // The source format each of these active profiles is converted from
        source_formats get_active_source_formats( const stream_profiles & profiles ) const;

        void set_frames_callback( rs2_frame_callback_sptr callback );
        rs2_frame_callback_sptr get_frames_callback() const;
        void convert_frame( frame_holder & f );

        stream_profiles const & get_source_profiles_from_target( std::shared_ptr< stream_profile_interface > const & target_profile ) const;
        // The raw profiles that opening this profile alone reads by default
        stream_profiles get_opened_source_profiles( std::shared_ptr< stream_profile_interface > const & target_profile ) const;
        // The formats of the raw profiles this profile can be converted from: the default, then in converter registration order
        std::vector< rs2_format > get_source_formats( std::shared_ptr< stream_profile_interface > const & target_profile ) const;

    protected:
        void clear_active_cache();
        void update_target_profiles_data( const stream_profiles & from_profiles );
        void cache_from_profiles( const stream_profiles & from_profiles );

        std::shared_ptr< stream_profile_interface > clone_profile( const std::shared_ptr< stream_profile_interface > & from_profile,
                                                                   rs2_stream target_stream = RS2_STREAM_ANY ) const;
        bool is_profile_in_list( const std::shared_ptr< stream_profile_interface > & profile, const stream_profiles & profiles ) const;

        std::pair< std::shared_ptr< processing_block_factory >, stream_profiles >
            find_pbf_matching_most_profiles( const stream_profiles & profiles, const source_formats & sources ) const;
        // The converters opening these profiles uses, each with the profiles it outputs
        std::vector< std::pair< std::shared_ptr< processing_block_factory >, stream_profiles > >
            select_converters( stream_profiles profiles, const source_formats & sources = {} ) const;

        std::shared_ptr< stream_profile_interface > find_cached_profile_for_frame( rs2_format format, rs2_stream stream, int index );

        std::vector< std::shared_ptr< processing_block_factory > > _pb_factories;
        std::unordered_map< processing_block_factory *, stream_profiles > _pbf_supported_profiles;
        std::unordered_map< stream_profile, stream_profiles > _target_profiles_to_raw_profiles;

        // A converter of one raw profile and the target profiles it serves; it is dropped with the last of them
        struct converter_use
        {
            std::shared_ptr< processing_block > pb;
            std::unordered_set< stream_profile > targets;
        };
        // An active raw profile's converters by factory, and a copy of them that frames use outside the lock
        struct raw_profile_use
        {
            std::map< std::shared_ptr< processing_block_factory >, converter_use > by_factory;
            std::shared_ptr< const std::unordered_set< std::shared_ptr< processing_block > > > converters;
        };
        static void refresh_converters( raw_profile_use & use );
        std::unordered_map< std::shared_ptr< stream_profile_interface >, raw_profile_use > _raw_profile_to_converters;
        std::unordered_map< rs2_format, stream_profiles > _format_mapping_to_from_profiles;
        // Guards the two active maps above: streams may be added or removed while frames are converted
        mutable std::mutex _active_mutex;
        rs2_frame_callback_sptr _output_callback;

        // Swapped from the record sensor's start/stop while converter threads may be using it; copy it under the
        // mutex (get_frames_callback) before calling it.
        mutable std::mutex _callback_mutex;
        rs2_frame_callback_sptr _converted_frames_callback;
    };
}
