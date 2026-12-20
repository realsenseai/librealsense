// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2023 RealSense, Inc. All Rights Reserved.

#include "d500-depth-mapping.h"

#include "d500-safety.h"
#include "d500-info.h"
#include "d585s-md.h"
#include "mapping-timing.h"
#include "mapping-pcl-check.h"
#include "segmentation-mask.h"
#include "librealsense-exception.h"
#include <rsutils/string/from.h>
#include "d500-types/safety-interface-config.h"

#include <algorithm>
#include <vector>
#include <map>
#include <cstddef>

#include "ds/ds-timestamp.h"
#include "ds/ds-options.h"
#include <src/backend.h>
#include <rsutils/type/fourcc.h>
using rs_fourcc = rsutils::type::fourcc;
#include "stream.h"

#include "platform/platform-utils.h"
#include "pose.h"   // identity_matrix
#include "proc/synthetic-stream.h"

#include <src/metadata-parser.h>
#include <rsutils/json.h>
#include <rsutils/number/crc32.h>
#include <set>
#include <cstring>

namespace librealsense
{
    // Use the same validated UVC capture identity as the Mapping timestamp reader.
    class mapping_capture_parser : public md_attribute_parser_base
    {
        rs2_frame_metadata_value const _attribute;
    public:
        explicit mapping_capture_parser( rs2_frame_metadata_value attribute ) : _attribute( attribute ) {}
        bool find( const frame & f, rs2_metadata_type * value ) const override
        {
            uint32_t counter = 0;
            uint64_t timestamp = 0;
            if( _attribute == RS2_FRAME_METADATA_FRAME_COUNTER )
            {
                if( ! get_mapping_frame_counter( f, counter ) )
                    return false;
                if( value )
                    *value = counter;
                return true;
            }
            if( ! get_mapping_capture_timing( f, counter, timestamp ) )
                return false;
            if( _attribute == RS2_FRAME_METADATA_ACTUAL_FPS )
                return ds_md_attribute_actual_fps().find( f, value );
            if( value )
                *value = _attribute == RS2_FRAME_METADATA_SENSOR_TIMESTAMP ? timestamp : counter;
            return true;
        }
    };

    // SDK-internal tag for GMSL MUX XYZRGB profiles, never sent to the driver or FW (the FW gets a format byte).
    // It tells XYZRGB from XYZ (GREY) at their shared 1280x720@15; over USB both arrive as GREY
    const uint32_t pcl_xyzrgb_mux_fourcc = rs_fourcc( 'X', 'Y', 'Z', 'C' );

    const std::map<uint32_t, rs2_format> mapping_fourcc_to_rs2_format = {
        {rs_fourcc('G','R','E','Y'), RS2_FORMAT_Y8},
        // point cloud - w/a done in backend in order to distinguish between occupancy
        // and labeled point cloud streams - PAL8 instead of GREY 
        // because both are received as GREY 
        {rs_fourcc('P','A','L','8'), RS2_FORMAT_Y8},
        {pcl_xyzrgb_mux_fourcc, RS2_FORMAT_XYZRGB32F}
    };
    // Device point-cloud profiles: formats may share a resolution, so format + resolution pick one.
    // pcl_code( format ) is both the requested PCL format and the metadata point_format.
    namespace {

    struct pcl_profile { rs2_format format; uint32_t width, height, fps; uint16_t profile_id; uint8_t point_stride; };
    uint8_t pcl_code( rs2_format format ) { return ds::stream_format_code( ds::MUX_POINT_CLOUD_STREAM, format ); }
    const pcl_profile pcl_profiles[] = { { RS2_FORMAT_XYZ32F, 640, 480, 30, 0x0001, 12 },
                                         { RS2_FORMAT_XYZ32F, 1280, 720, 15, 0x0002, 12 },
                                         { RS2_FORMAT_XYZRGB32F, 640, 480, 15, 0x0003, 16 },
                                         { RS2_FORMAT_XYZRGB32F, 1280, 720, 15, 0x0004, 16 } };

    // The table entry for a requested Point Cloud profile or nullptr
    const pcl_profile * find_pcl_profile( const stream_profile_interface & profile )
    {
        auto const sp = to_profile( &profile );
        if( sp.stream != RS2_STREAM_POINT_CLOUD )
            return nullptr;
        auto const it = std::find_if( std::begin( pcl_profiles ), std::end( pcl_profiles ), [&]( const pcl_profile & p ) {
            return p.format == sp.format && p.width == sp.width && p.height == sp.height && p.fps == sp.fps;
        } );
        return it == std::end( pcl_profiles ) ? nullptr : it;
    }

    }  // namespace

    // RSUSB reports both Occupancy and Labeled Point Cloud as GREY.
    // Identify the payload by size and keep the original format for UVC negotiation.
    bool is_labeled_point_cloud_transport( const platform::stream_profile & p, bool safety_layout )
    {
        if( p.format != rs_fourcc( 'G', 'R', 'E', 'Y' ) )
            return false;
        if( safety_layout )
            return p.width == 2880 && ( p.height == 1040 || p.height == 260 || p.height == 32 );
        return p.width == 640 && p.height == 360;
    }

    // True for a device point-cloud transport profile: GREY carries no point format, so any table resolution matches
    bool is_pcl_transport( const platform::stream_profile & p )
    {
        return p.format == rs_fourcc( 'G', 'R', 'E', 'Y' )
            && std::any_of( std::begin( pcl_profiles ), std::end( pcl_profiles ), [&]( const pcl_profile & t ) {
                   return t.width == p.width && t.height == p.height && t.fps == p.fps;
               } );
    }

    namespace {

    // The transport profile is GREY (Y8); the payload is the requested point format. Validate the frame against
    // the committed profile, then relabel it to the requested profile without copying, so the metadata and the
    // buffer are kept. Invalid frames are dropped.
    class pcl_relabel_block : public stream_filter_processing_block
    {
        rs2_format _format;
        std::shared_ptr< stream_profile_interface > _source;
        std::shared_ptr< stream_profile_interface > _target;
        pcl_expected _expected;
        pcl_session _session;
        unsigned long long _dropped = 0;
        unsigned _restarts_logged = 0;
        bool _warned_no_metadata = false;
        bool _warned_unknown_layout = false;

    public:
        explicit pcl_relabel_block( rs2_format format )
            : stream_filter_processing_block( "PCL passthrough" )
            , _format( format )
        {
        }

    protected:
        rs2::frame process_frame( const rs2::frame_source &, const rs2::frame & f ) override
        {
            auto fi = (frame_interface *)f.get();
            auto source = fi->get_stream();
            if( source != _source )
            {
                _source = source;
                _target = source->clone();
                _target->set_format( _format );
                _target->set_stream_type( RS2_STREAM_POINT_CLOUD );
                _target->set_stream_index( source->get_stream_index() );  // clone() does not copy the index

                _expected = pcl_expected();
                if( auto vsp = dynamic_cast< video_stream_profile_interface * >( source.get() ) )
                {
                    _expected.width = vsp->get_width();
                    _expected.height = vsp->get_height();
                    if( auto p = find_pcl_profile( *_target ) )
                    {
                        _expected.profile_id = p->profile_id;
                        _expected.point_stride = p->point_stride;
                        _expected.point_format = pcl_code( p->format );
                    }
                }
            }

            auto lf = dynamic_cast< frame * >( fi );
            if( ! lf )
                return {};

            const uint8_t * md = nullptr;
            size_t md_size = 0;
            auto const & ad = lf->additional_data;
            if( ad.metadata_size > platform::uvc_header_size && ad.metadata_size <= ad.metadata_blob.size() )
            {
                md = ad.metadata_blob.data() + platform::uvc_header_size;
                md_size = ad.metadata_size - platform::uvc_header_size;
            }
            else if( ! _warned_no_metadata )
            {
                _warned_no_metadata = true;
                LOG_WARNING( "Point cloud frames carry no UVC metadata: only the payload size is validated" );
            }

            auto result = check_pcl_frame( reinterpret_cast< const uint8_t * >( lf->get_frame_data() ),
                                           lf->get_frame_data_size(),
                                           md,
                                           md_size,
                                           _expected,
                                           _session );
            if( _session.restarts != _restarts_logged )
            {
                _restarts_logged = _session.restarts;
                LOG_WARNING( "Point cloud stream restarted by the device (stream generation " << _session.generation
                                                                                             << ") at frame "
                                                                                             << lf->get_frame_number() );
            }
            if( result != pcl_frame_check::ok )
            {
                if( _dropped++ % 100 == 0 )
                    LOG_WARNING( "Point cloud frame " << lf->get_frame_number() << " dropped: " << to_string( result )
                                                      << " (payload " << lf->get_frame_data_size() << " B, expected "
                                                      << size_t( _expected.width ) * _expected.height * _expected.point_stride
                                                      << " B; " << _dropped << " dropped so far)" );
                return {};
            }

            if( _session.unknown_metadata_layout && ! _warned_unknown_layout )
            {
                _warned_unknown_layout = true;
                LOG_WARNING( "Point cloud metadata has an unknown layout: only the payload size is validated" );
            }

            fi->set_stream( _target );
            return f;
        }

        // The base block passes the input frame on when process_frame() returns nothing; drop it instead
        rs2::frame prepare_output( const rs2::frame_source & source, rs2::frame input, std::vector< rs2::frame > results ) override
        {
            if( results.empty() )
                return {};
            return stream_filter_processing_block::prepare_output( source, input, results );
        }
    };

    // The mask arrives on the Labeled PCL transport (GREY / PAL8 640x360): validate it against the committed mask
    // profile and relabel it as the segmentation stream without copying. Invalid frames are dropped.
    class segmentation_mask_block : public stream_filter_processing_block
    {
        rs2_segmentation_output _output;
        std::shared_ptr< stream_profile_interface > _source;
        std::shared_ptr< stream_profile_interface > _target;
        segmentation_expected _expected;
        pcl_session _session;
        unsigned long long _dropped = 0;
        unsigned _restarts_logged = 0;
        bool _warned_unknown_layout = false;

    public:
        explicit segmentation_mask_block( rs2_segmentation_output output )
            : stream_filter_processing_block( "Segmentation mask" )
            , _output( output )
        {
        }

    protected:
        rs2::frame process_frame( const rs2::frame_source &, const rs2::frame & f ) override
        {
            auto fi = (frame_interface *)f.get();
            auto source = fi->get_stream();
            if( source != _source )
            {
                _source = source;
                _target = source->clone();
                _target->set_format( RS2_FORMAT_Y8 );
                _target->set_stream_type( RS2_STREAM_SEGMENTATION );
                _target->set_stream_index( _output );
                _expected = segmentation_expected();
                _session = pcl_session();
                if( auto vsp = dynamic_cast< video_stream_profile_interface * >( source.get() ) )
                {
                    _expected.width = vsp->get_width();
                    _expected.height = vsp->get_height();
                    if( auto p = find_segmentation_profile( _output, _expected.width, _expected.height, source->get_framerate() ) )
                        _expected.profile_id = p->profile_id;
                }
            }

            auto lf = dynamic_cast< frame * >( fi );
            if( ! lf )
                return {};

            const uint8_t * md = nullptr;
            size_t md_size = 0;
            auto const & ad = lf->additional_data;
            if( ad.metadata_size > platform::uvc_header_size && ad.metadata_size <= ad.metadata_blob.size() )
            {
                md = ad.metadata_blob.data() + platform::uvc_header_size;
                md_size = ad.metadata_size - platform::uvc_header_size;
            }

            auto result = check_segmentation_frame( reinterpret_cast< const uint8_t * >( lf->get_frame_data() ),
                                                    lf->get_frame_data_size(), md, md_size, _expected, _session );
            if( _session.restarts != _restarts_logged )
            {
                _restarts_logged = _session.restarts;
                LOG_WARNING( "Segmentation stream restarted by the device (stream generation " << _session.generation
                                                                                              << ") at frame "
                                                                                              << lf->get_frame_number() );
            }
            if( result != pcl_frame_check::ok )
            {
                if( _dropped++ % 100 == 0 )
                    LOG_WARNING( "Segmentation frame " << lf->get_frame_number() << " dropped: " << to_string( result )
                                                       << " (" << _dropped << " dropped so far)" );
                return {};
            }
            if( _session.unknown_metadata_layout && ! _warned_unknown_layout )
            {
                _warned_unknown_layout = true;
                LOG_WARNING( "Segmentation metadata has an unknown layout: only the payload size is validated" );
            }

            fi->set_stream( _target );
            return f;
        }

        rs2::frame prepare_output( const rs2::frame_source & source, rs2::frame input, std::vector< rs2::frame > results ) override
        {
            if( results.empty() )
                return {};
            return stream_filter_processing_block::prepare_output( source, input, results );
        }
    };

    // Classes are flags: the range spans 1 to every supported class, and a value must hold supported classes only
    class segmentation_class_option : public uvc_xu_option< uint8_t >
    {
    public:
        using uvc_xu_option< uint8_t >::uvc_xu_option;

        option_range get_range() const override
        {
            auto const r = uvc_xu_option< uint8_t >::get_range();
            return { 1.f, float( supported( r ) ), 1.f, r.def };
        }

        void set( float value ) override
        {
            auto const classes = supported( uvc_xu_option< uint8_t >::get_range() );
            if( ! is_valid_segmentation_class( value, classes ) )
                throw invalid_value_exception( rsutils::string::from()
                                               << "Segmentation class " << value
                                               << " must combine one or more of the supported classes (" << int( classes ) << ")" );
            uvc_xu_option< uint8_t >::set( value );
        }

    private:
        static uint8_t supported( const option_range & r ) { return uint8_t( r.step ); }  // GET_RES: the supported class bits
    };

    }  // namespace

    const std::map<uint32_t, rs2_stream> mapping_fourcc_to_rs2_stream = {
        {rs_fourcc('G','R','E','Y'), RS2_STREAM_OCCUPANCY},
        {rs_fourcc('P','A','L','8'), RS2_STREAM_LABELED_POINT_CLOUD},
        {pcl_xyzrgb_mux_fourcc, RS2_STREAM_POINT_CLOUD}
    };

    // Occupancy as the GMSL IR node multiplexes it: MUX stream id, metadata id (routing, and its own required
    // block of 136+ bytes) and the 320x256 grid; 80 KB, so reserved on every capture
    const platform::muxed_stream occupancy_muxed_stream
        = { "Occupancy",
            ds::MUX_OCCUPANCY_STREAM,
            { uint32_t( md_type::META_DATA_INTEL_OCCUPANCY_ID ), uint32_t( md_type::META_DATA_INTEL_OCCUPANCY_ID ), 136, true },
            { 320, 256, rs_fourcc( 'G', 'R', 'E', 'Y' ), 320 * 256, true } };

    // Labeled point cloud on the same node, routed by its own Capture Timing id and carrying the point cloud metadata
    // block: 640x360 headerless XYZ + label points. PAL8 as the USB backends tag it. About 3 MB, so not reserved
    const platform::muxed_stream labeled_point_cloud_muxed_stream
        = { "Labeled Point Cloud",
            ds::MUX_LPCL_STREAM,
            { 0x80000043, uint32_t( md_type::META_DATA_INTEL_POINT_CLOUD_ID ), sizeof( md_point_cloud ), true },
            { 640, 360, rs_fourcc( 'P', 'A', 'L', '8' ), 640 * 360 * ( 3 * sizeof( float ) + 1 ), false } };

    // Point cloud: one stream with a record per profile, so one registration per PCL table entry. XYZ is GREY as on USB
    platform::muxed_stream pcl_muxed_stream( const pcl_profile & t )
    {
        uint32_t const format = t.format == RS2_FORMAT_XYZRGB32F ? pcl_xyzrgb_mux_fourcc : uint32_t( rs_fourcc( 'G', 'R', 'E', 'Y' ) );
        return { "Point Cloud",
                 ds::MUX_POINT_CLOUD_STREAM,
                 { uint32_t( md_type::META_DATA_INTEL_POINT_CLOUD_ID ), uint32_t( md_type::META_DATA_INTEL_POINT_CLOUD_ID ), sizeof( md_point_cloud ), true },
                 { t.width, t.height, format, size_t( t.width ) * t.height * t.point_stride, false } };
    }

    d500_depth_mapping::d500_depth_mapping( std::shared_ptr< const d500_info > const & dev_info)
        : device( dev_info ), d500_device( dev_info ),
        _occupancy_stream(new stream(RS2_STREAM_OCCUPANCY)),
        _point_cloud_stream(new stream(RS2_STREAM_LABELED_POINT_CLOUD)),
        _pcl_stream(new stream(RS2_STREAM_POINT_CLOUD)),
        _segmentation_stream(new stream(RS2_STREAM_SEGMENTATION))
    {
        using namespace ds;

        const auto pid = dev_info->get_group().uvc_devices.front().pid;

        _is_safety_layout = ( pid == D585S_PID || pid == D585_LEGACY_PID );
        _is_d585s = ( pid == D585S_PID );

        // Over GMSL these Perception streams are multiplexed on the depth sensor's IR node, one device each; over USB
        // the Mapping function has its own interface
        auto const depth_uvc = get_raw_depth_sensor()->get_uvc_device();
        platform::muxed_stream_enable const enable
            = [this, alive = _is_alive]( uint32_t stream_id, bool on, const platform::stream_profile & p )
        {
            if( *alive )  // sensors outlive the device's HW monitor
                enable_muxed_stream( stream_id, on, p.width, p.height, p.fps,
                                     pcl_code( p.format == pcl_xyzrgb_mux_fourcc ? RS2_FORMAT_XYZRGB32F : RS2_FORMAT_XYZ32F ) );
        };
        std::vector< std::shared_ptr< platform::uvc_device > > perception_devs;
        std::vector< platform::muxed_stream > descs = { occupancy_muxed_stream, labeled_point_cloud_muxed_stream };
        if( ! _is_safety_layout )
            for( auto const & t : pcl_profiles )
                descs.push_back( pcl_muxed_stream( t ) );
        for( auto const & desc : descs )
            if( auto dev = depth_uvc->create_muxed_stream_device( desc, enable ) )
                perception_devs.push_back( dev );
        std::shared_ptr< platform::uvc_device > mapping_dev;
        std::string physical_port;
        if( ! perception_devs.empty() )
        {
            mapping_dev = std::make_shared< platform::multi_pins_uvc_device >( perception_devs );
            physical_port = mapping_dev->get_device_location();
            LOG_DEBUG( "Perception streams are multiplexed on " << physical_port );
        }
        else
        {
            const uint32_t mapping_stream_mi = _is_safety_layout ? 13 : 11;
            auto mapping_devs_info = filter_by_mi( dev_info->get_group().uvc_devices, mapping_stream_mi);

            // A missing interface most commonly means older FW that predates depth mapping.
            // Degrade gracefully (no occupancy/point-cloud streams) instead of failing the
            // whole device - some units in the field won't have this FW yet.
            if (mapping_devs_info.size() != 1)
            {
                LOG_WARNING( "depth mapping device not found (expected 1, found " << mapping_devs_info.size()
                    << ") - occupancy/point-cloud streams will not be available" );
                return;
            }
            mapping_dev = get_backend()->create_uvc_device( mapping_devs_info.front() );
            physical_port = mapping_devs_info.front().device_path;
        }

        if( ! _is_safety_layout )  // d500_perception puts these streams on the Perception sensor
        {
            _mapping_devs = perception_devs.empty() ? std::vector< std::shared_ptr< platform::uvc_device > >{ mapping_dev }
                                                    : perception_devs;
            _mapping_port = physical_port;
        }
        else
        {
            auto mapping_ep = create_depth_mapping_device( dev_info->get_context(), mapping_dev, physical_port );
            _depth_mapping_idx = add_sensor(mapping_ep);
            _depth_mapping_active = true;
        }
        add_stream_combination_validator( [this]( const stream_profiles & requests )
            { colors_with_mapping_or_throw( requests, get_sensor( _depth_mapping_idx ).get_active_streams() ); } );
    }

    std::shared_ptr< stream_profile_interface > find_stream( const stream_profiles & profiles, rs2_stream type )
    {
        auto it = std::find_if( profiles.begin(), profiles.end(),
                                [type]( const std::shared_ptr< stream_profile_interface > & p ) { return p && p->get_stream_type() == type; } );
        return it == profiles.end() ? nullptr : *it;
    }

    void d500_depth_mapping::colors_with_mapping_or_throw( const stream_profiles & depth_streams,
                                                           const stream_profiles & mapping_streams ) const
    {
        // Over USB, 2C colors that streamed with Occupancy/LPCL can deliver no frames after they stop, until a hardware reset
        if( _is_safety_layout || _is_mipi_device || ! find_stream( depth_streams, RS2_STREAM_COLOR ) )
            return;
        auto mapping = find_stream( mapping_streams, RS2_STREAM_OCCUPANCY );
        if( ! mapping )
            mapping = find_stream( mapping_streams, RS2_STREAM_LABELED_POINT_CLOUD );
        if( mapping )
            throw wrong_api_call_sequence_exception( rsutils::string::from()
                << "Color and " << rs2_stream_to_string( mapping->get_stream_type() ) << " cannot stream together over USB" );
    }

    std::shared_ptr<synthetic_sensor> d500_depth_mapping::create_depth_mapping_device(std::shared_ptr<context> ctx,
        std::shared_ptr<platform::uvc_device> mapping_device, const std::string& physical_port)
    {
        using namespace ds;

        std::unique_ptr<frame_timestamp_reader> ds_timestamp_reader_backup(new ds_timestamp_reader());
        std::unique_ptr<frame_timestamp_reader> ds_timestamp_reader_metadata(new ds_timestamp_reader_from_metadata_depth_mapping(std::move(ds_timestamp_reader_backup)));

        auto enable_global_time_option = std::shared_ptr<global_time_option>(new global_time_option());

        auto raw_mapping_ep = std::make_shared<uvc_sensor>("Raw Depth Mapping Device",
            mapping_device,
            std::unique_ptr<frame_timestamp_reader>(new global_timestamp_reader(std::move(ds_timestamp_reader_metadata), _tf_keeper, enable_global_time_option)),
            this);

        raw_mapping_ep->set_stream_id_resolver( [](
            const std::vector< platform::stream_profile > &, const platform::stream_profile & p, rs2_stream & type, std::vector< int > & )
        {
            if( is_labeled_point_cloud_transport( p, true ) )
                type = RS2_STREAM_LABELED_POINT_CLOUD;
        } );

        auto mapping_ep = std::make_shared<d500_depth_mapping_camera>(this,
            raw_mapping_ep,
            mapping_fourcc_to_rs2_format,
            mapping_fourcc_to_rs2_stream);

        mapping_ep->register_option(RS2_OPTION_GLOBAL_TIME_ENABLED, enable_global_time_option);

        mapping_ep->register_info(RS2_CAMERA_INFO_PHYSICAL_PORT, physical_port);

        // register_extrinsics
        register_extrinsics();

        // register options
        register_options(mapping_ep, raw_mapping_ep);

        // register metadata
        register_metadata(raw_mapping_ep);

        // register processing blocks
        register_processing_blocks(mapping_ep);
        
        return mapping_ep;
    }

    void d500_depth_mapping::register_extrinsics()
    {
        using rsutils::json;
        // Lazy because it reads the safety interface config table over the HW monitor,
        // and the depth mapping device may be constructed before the rest of the device
        // is fully up (though it may not be the case in the device contructor's order, in ds500-factory)
        _depth_to_depth_mapping_extrinsics = std::make_shared< rsutils::lazy< rs2_extrinsics > > ( [this]()
            {
                // Mapping streams are in the robot frame FW builds from the safety interface camera_position
                // (ROS axes: +X forward, +Y left, +Z up); report that pose as depth -> mapping.
                // FW default without a camera position: axis conversion only, mounted 180 mm high (GRID_INSTALL_POS_VERTICAL).
                auto fw_default_pose = []()
                {
                    rs2_extrinsics pose = {};
                    const float depth_to_mapping[9] = { 0.f, -1.f,  0.f,     // column 1
                                                        0.f,  0.f, -1.f,     // column 2
                                                        1.f,  0.f,  0.f };   // column 3
                    std::memcpy( pose.rotation, depth_to_mapping, sizeof( depth_to_mapping ) );
                    pose.translation[2] = 0.18f;
                    return pose;
                };

                // Read via the shared HW-monitor path - depth mapping doesn't require a d500_safety sibling.
                rs2_extrinsics res = {};
                try
                {
                    // The working copy is in RAM; a unit configured but not yet loaded has it in flash only
                    std::string sic;
                    try
                    {
                        sic = read_safety_interface_config( _hw_monitor, RS2_CALIB_LOCATION_RAM );
                    }
                    catch( const std::exception & ram_error )
                    {
                        LOG_DEBUG( "Depth mapping: safety interface config not in RAM (" << ram_error.what() << "), reading flash" );
                        sic = read_safety_interface_config( _hw_monitor, RS2_CALIB_LOCATION_FLASH );
                    }
                    json sic_json = json::parse( sic );
                    camera_position extrinsics_from_preset( sic_json["safety_interface_config"]["camera_position"] );
                    auto rot = extrinsics_from_preset.get_rotation();
                    auto trans = extrinsics_from_preset.get_translation();

                    // converting row-major matrix to column-major
                    float rotation_matrix[9] = { rot[0][0], rot[1][0], rot[2][0],
                                                 rot[0][1], rot[1][1], rot[2][1],
                                                 rot[0][2], rot[1][2], rot[2][2] };
                    std::memcpy( res.rotation, &rotation_matrix, sizeof rotation_matrix );
                    std::memcpy( res.translation, trans.data(), trans.size() * sizeof( float ) );

                    // An unset record reads as zeros: not a rotation (FW applies its default then)
                    const float det = rot[0][0] * ( rot[1][1] * rot[2][2] - rot[1][2] * rot[2][1] )
                                    - rot[0][1] * ( rot[1][0] * rot[2][2] - rot[1][2] * rot[2][0] )
                                    + rot[0][2] * ( rot[1][0] * rot[2][1] - rot[1][1] * rot[2][0] );
                    if( ! _is_safety_layout && std::abs( det - 1.f ) > 0.05f )
                        throw std::runtime_error( rsutils::string::from() << "camera_position rotation is not a rotation (det " << det << ")" );
                    LOG_INFO( "Depth mapping: camera position from the safety interface config, translation "
                              << res.translation[0] << ", " << res.translation[1] << ", " << res.translation[2] << " m" );
                    return res;
                }
                catch( const std::exception & e )
                {
                    if( _is_safety_layout )
                        throw std::runtime_error( rsutils::string::from() << "Could not read safety interface config: " << e.what() );
                    LOG_WARNING( "Depth mapping: camera position unavailable (" << e.what()
                                 << "); mapping streams use the FW default pose (axis conversion, 180 mm mount height)" );
                    return fw_default_pose();
                }
            });

        register_stream_to_extrinsic_group(*_occupancy_stream, 0);
        environment::get_instance().get_extrinsics_graph().register_extrinsics(*_depth_stream, *_occupancy_stream, _depth_to_depth_mapping_extrinsics);

        register_stream_to_extrinsic_group(*_point_cloud_stream, 0);
        environment::get_instance().get_extrinsics_graph().register_extrinsics(*_depth_stream, *_point_cloud_stream, _depth_to_depth_mapping_extrinsics);

        // The device point cloud is in the depth optical frame.
        register_stream_to_extrinsic_group(*_pcl_stream, 0);
        environment::get_instance().get_extrinsics_graph().register_same_extrinsics(*_depth_stream, *_pcl_stream);
    }

    void d500_depth_mapping::add_streams_if_active( std::vector< std::shared_ptr< stream_interface > > & streams ) const
    {
        if( is_depth_mapping_active() )
        {
            streams.push_back( _occupancy_stream );
            streams.push_back( _point_cloud_stream );
            if( ! _is_safety_layout )
                streams.push_back( _pcl_stream );
        }
    }

    void d500_depth_mapping::add_profile_tag_if_active( std::vector< tagged_profile > & tags ) const
    {
        if( is_depth_mapping_active() && _is_safety_layout )
        {
            // The occupancy canvas is transposed on this layout.
            tags.push_back( { RS2_STREAM_OCCUPANCY, -1, 256, 320, RS2_FORMAT_Y8, 30,
                              profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT } );
        }
    }

    void d500_depth_mapping::register_options(std::shared_ptr<d500_depth_mapping_sensor> occupancy_ep, std::shared_ptr<uvc_sensor> raw_mapping_sensor)
    {
        // Segmentation is supported on all D500 cameras except D585S
        if( _is_d585s )
            return;

        _raw_depth_mapping_ep = raw_mapping_sensor;  // the depth mapping params share the Mapping XU
        raw_mapping_sensor->register_xu( ds::mapping_xu ); // make sure the XU is initialized every time we power the camera

        platform::control_range stream_select;
        _supports_stream_selection = is_xu_published( raw_mapping_sensor, ds::mapping_xu, ds::d500_mapping_xu_id::STREAM_SELECT,
                                                      sizeof( uint8_t ), RS2_OPTION_COUNT, &stream_select );
        if( _supports_stream_selection && ! stream_select.max.empty() )
            _stream_select_max = stream_select.max[0];
        try  // GMSL: a "not supported" answer clears it later. USB: the read-only control has no range, so read it once
        {
            _profiles_supported = _is_mipi_device || ! read_profiles_xu().empty();
        }
        catch( const std::exception & e )
        {
            LOG_DEBUG( "GET_PROFILES not published: " << e.what() );
        }
        platform::control_range pcl_format;
        _supports_pcl_format = _supports_stream_selection
                            && is_xu_published( raw_mapping_sensor, ds::mapping_xu, ds::d500_mapping_xu_id::PCL_FORMAT,
                                                sizeof( uint8_t ), RS2_OPTION_COUNT, &pcl_format );
        // The PCL format maximum tells whether the USB FW produces XYZRGB
        _xyzrgb_format_control = _supports_pcl_format && ! pcl_format.max.empty()
                              && pcl_format.max[0] >= pcl_code( RS2_FORMAT_XYZRGB32F );
        // The camera reads these only when a Mapping stream starts, so Object Detection alone doesn't stop a write
        auto mapping_open = [sensor = occupancy_ep.get()]
        {
            auto const active = sensor->get_active_streams();
            return std::any_of( active.begin(), active.end(),
                                []( auto & p ) { return p->get_stream_type() != RS2_STREAM_OBJECT_DETECTION; } );
        };
        std::string const mapping_open_reason
            = "Not settable while a Mapping stream (Occupancy Grid, Labeled PCL, Point Cloud or Segmentation) is open";

        // Mapping XU controls: Depth node over MIPI, Mapping node over USB
        auto const xu_host = _is_mipi_device ? get_raw_depth_sensor() : raw_mapping_sensor;
        auto register_locked = [&]( rs2_option option, std::shared_ptr< librealsense::option > xu_option )
        {
            occupancy_ep->register_option( option, std::make_shared< locked_option >( xu_option, mapping_open, mapping_open_reason ) );
        };
        auto register_mapping_option = [&]( ds::d500_mapping_xu_id control, rs2_option option, const char * description )
        {
            if( is_xu_published( xu_host, ds::mapping_xu, control, sizeof( uint8_t ), option ) )
                register_locked( option, std::make_shared< uvc_xu_option< uint8_t > >( xu_host, ds::mapping_xu, control, description ) );
        };

        platform::control_range mode;
        if( is_xu_published( xu_host, ds::mapping_xu, ds::d500_mapping_xu_id::SEGMENTATION_MODE, sizeof( uint8_t ),
                             RS2_OPTION_SEGMENTATION_MODE, &mode ) )
        {
            _segmentation_mode_max = mode.max.empty() ? 0 : mode.max[0];
            register_locked( RS2_OPTION_SEGMENTATION_MODE,
                             std::make_shared< uvc_xu_option< uint8_t > >(
                                 xu_host, ds::mapping_xu, ds::d500_mapping_xu_id::SEGMENTATION_MODE,
                                 "Segmentation model: High Speed (RGB) or High Accuracy (RGB-D)",
                                 std::map< float, std::string >{
                                     { float( RS2_SEGMENTATION_MODE_HIGH_SPEED ), get_string( RS2_SEGMENTATION_MODE_HIGH_SPEED ) },
                                     { float( RS2_SEGMENTATION_MODE_HIGH_ACCURACY ), get_string( RS2_SEGMENTATION_MODE_HIGH_ACCURACY ) } } ) );
        }
        if( is_xu_published( xu_host, ds::mapping_xu, ds::d500_mapping_xu_id::SEGMENTATION_CLASS, sizeof( uint8_t ),
                             RS2_OPTION_SEGMENTATION_CLASS ) )
            register_locked( RS2_OPTION_SEGMENTATION_CLASS,
                             std::make_shared< segmentation_class_option >(
                                 xu_host, ds::mapping_xu, ds::d500_mapping_xu_id::SEGMENTATION_CLASS,
                                 "Classes to segment: Floor (1), Person (2), Forklift (4), combined with |" ) );

        // Over USB only firmware with XYZRGB exposes occlusion removal.
        if( _is_mipi_device || _xyzrgb_format_control )
            register_mapping_option( ds::d500_mapping_xu_id::PCL_OCCLUSION_REMOVAL, RS2_OPTION_POINT_CLOUD_OCCLUSION_REMOVAL,
                                     "On = XYZRGB points hidden from the RGB camera get no color" );
        register_mapping_option( ds::d500_mapping_xu_id::OCCUPANCY_GRID_SEGMENTATION, RS2_OPTION_OCCUPANCY_GRID_SEGMENTATION,
                                 "Off = depth-only labeling, On = segmentation labels in the occupancy grid" );
        register_mapping_option( ds::d500_mapping_xu_id::LPCL_SEGMENTATION, RS2_OPTION_LABELED_POINT_CLOUD_SEGMENTATION,
                                 "Off = depth-only labeling, On = segmentation labels in the labeled point cloud" );
    }

    void d500_depth_mapping::register_metadata(std::shared_ptr<uvc_sensor> raw_mapping_ep)
    {
        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_FRAME_TIMESTAMP, 
            make_uvc_header_parser(&platform::uvc_header::timestamp));

        register_occupancy_metadata(raw_mapping_ep);
        register_point_cloud_metadata(raw_mapping_ep);

        raw_mapping_ep->register_metadata( RS2_FRAME_METADATA_FRAME_COUNTER,
            std::make_shared< mapping_capture_parser >( RS2_FRAME_METADATA_FRAME_COUNTER ) );
        raw_mapping_ep->register_metadata( RS2_FRAME_METADATA_SENSOR_TIMESTAMP,
            std::make_shared< mapping_capture_parser >( RS2_FRAME_METADATA_SENSOR_TIMESTAMP ) );
        raw_mapping_ep->register_metadata( RS2_FRAME_METADATA_ACTUAL_FPS,
            std::make_shared< mapping_capture_parser >( RS2_FRAME_METADATA_ACTUAL_FPS ) );
    }


    void d500_depth_mapping::register_occupancy_metadata(std::shared_ptr<uvc_sensor> raw_mapping_ep)
    {
        // attributes of md_occupancy
        auto md_prop_offset = metadata_raw_mode_offset +
            offsetof(md_mapping_mode, intel_occupancy);

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DEPTH_FRAME_COUNTER,
            make_attribute_parser(&md_occupancy::depth_frame_counter,
                md_occupancy_attributes::depth_frame_counter_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_FLOOR_DETECTION,
            make_attribute_parser(&md_occupancy::floor_detection,
                md_occupancy_attributes::floor_detection_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_FILL_RATE,
            make_attribute_parser(&md_occupancy::diagnostic_zone_fill_rate,
                md_occupancy_attributes::diagnostic_zone_fill_rate_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DEPTH_FILL_RATE,
            make_attribute_parser(&md_occupancy::depth_fill_rate,
                md_occupancy_attributes::depth_fill_rate_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SENSOR_ANGLE_ROLL,
            make_attribute_parser(&md_occupancy::sensor_roll_angle,
                md_occupancy_attributes::sensor_roll_angle_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SENSOR_ANGLE_PITCH,
            make_attribute_parser(&md_occupancy::sensor_pitch_angle,
                md_occupancy_attributes::sensor_pitch_angle_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_MEDIAN_HEIGHT,
            make_attribute_parser(&md_occupancy::diagnostic_zone_median_height,
                md_occupancy_attributes::diagnostic_zone_median_height_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DEPTH_STDEV,
            make_attribute_parser(&md_occupancy::depth_stdev,
                md_occupancy_attributes::depth_stdev_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SAFETY_PRESET_ID,
            make_attribute_parser(&md_occupancy::safety_preset_id,
                md_occupancy_attributes::safety_preset_info, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SAFETY_PRESET_ERROR_TYPE,
            make_attribute_parser(&md_occupancy::safety_preset_error_type,
                md_occupancy_attributes::safety_preset_info, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SAFETY_PRESET_ERROR_PARAM_1,
            make_attribute_parser(&md_occupancy::safety_preset_error_param_1,
                md_occupancy_attributes::safety_preset_info, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SAFETY_PRESET_ERROR_PARAM_2,
            make_attribute_parser(&md_occupancy::safety_preset_error_param_2,
                md_occupancy_attributes::safety_preset_info, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_0_X_CORD,
           make_attribute_parser(&md_occupancy::danger_zone_point_0_x_cord,
               md_occupancy_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_0_Y_CORD,
           make_attribute_parser(&md_occupancy::danger_zone_point_0_y_cord,
               md_occupancy_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_1_X_CORD,
           make_attribute_parser(&md_occupancy::danger_zone_point_1_x_cord,
               md_occupancy_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_1_Y_CORD,
           make_attribute_parser(&md_occupancy::danger_zone_point_1_y_cord,
               md_occupancy_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_2_X_CORD,
           make_attribute_parser(&md_occupancy::danger_zone_point_2_x_cord,
               md_occupancy_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_2_Y_CORD,
           make_attribute_parser(&md_occupancy::danger_zone_point_2_y_cord,
               md_occupancy_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_3_X_CORD,
           make_attribute_parser(&md_occupancy::danger_zone_point_3_x_cord,
               md_occupancy_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_3_Y_CORD,
           make_attribute_parser(&md_occupancy::danger_zone_point_3_y_cord,
               md_occupancy_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_0_X_CORD,
           make_attribute_parser(&md_occupancy::warning_zone_point_0_x_cord,
               md_occupancy_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_0_Y_CORD,
           make_attribute_parser(&md_occupancy::warning_zone_point_0_y_cord,
               md_occupancy_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_1_X_CORD,
           make_attribute_parser(&md_occupancy::warning_zone_point_1_x_cord,
               md_occupancy_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_1_Y_CORD,
           make_attribute_parser(&md_occupancy::warning_zone_point_1_y_cord,
               md_occupancy_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_2_X_CORD,
           make_attribute_parser(&md_occupancy::warning_zone_point_2_x_cord,
               md_occupancy_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_2_Y_CORD,
           make_attribute_parser(&md_occupancy::warning_zone_point_2_y_cord,
               md_occupancy_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_3_X_CORD,
           make_attribute_parser(&md_occupancy::warning_zone_point_3_x_cord,
               md_occupancy_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_3_Y_CORD,
           make_attribute_parser(&md_occupancy::warning_zone_point_3_y_cord,
               md_occupancy_attributes::warning_zone, md_prop_offset));  

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_0_X_CORD,
           make_attribute_parser(&md_occupancy::diagnostic_zone_point_0_x_cord,
               md_occupancy_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_0_Y_CORD,
           make_attribute_parser(&md_occupancy::diagnostic_zone_point_0_y_cord,
               md_occupancy_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_1_X_CORD,
           make_attribute_parser(&md_occupancy::diagnostic_zone_point_1_x_cord,
               md_occupancy_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_1_Y_CORD,
           make_attribute_parser(&md_occupancy::diagnostic_zone_point_1_y_cord,
               md_occupancy_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_2_X_CORD,
           make_attribute_parser(&md_occupancy::diagnostic_zone_point_2_x_cord,
               md_occupancy_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_2_Y_CORD,
           make_attribute_parser(&md_occupancy::diagnostic_zone_point_2_y_cord,
               md_occupancy_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_3_X_CORD,
           make_attribute_parser(&md_occupancy::diagnostic_zone_point_3_x_cord,
               md_occupancy_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_3_Y_CORD,
           make_attribute_parser(&md_occupancy::diagnostic_zone_point_3_y_cord,
               md_occupancy_attributes::diagnostic_zone, md_prop_offset));  

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_OCCUPANCY_GRID_ROWS,
            make_attribute_parser(&md_occupancy::grid_rows,
                md_occupancy_attributes::grid_rows_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_OCCUPANCY_GRID_COLUMNS,
            make_attribute_parser(&md_occupancy::grid_columns,
                md_occupancy_attributes::grid_columns_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_OCCUPANCY_CELL_SIZE,
            make_attribute_parser(&md_occupancy::cell_size,
                md_occupancy_attributes::cell_size_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_OCCUPANCY_GRID_ORIGIN_X,
            make_attribute_parser(&md_occupancy::grid_origin_x_mm,
                md_occupancy_attributes::grid_origin_x_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_OCCUPANCY_GRID_ORIGIN_Y,
            make_attribute_parser(&md_occupancy::grid_origin_y_mm,
                md_occupancy_attributes::grid_origin_y_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SEGMENTATION_MODE,
            make_attribute_parser(&md_occupancy::segmentation_mode,
                md_occupancy_attributes::segmentation_mode_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SEGMENTATION_CLASSES,
            make_attribute_parser(&md_occupancy::segmentation_classes,
                md_occupancy_attributes::segmentation_classes_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_CRC,
            make_attribute_parser(&md_occupancy::payload_crc32,
                md_occupancy_attributes::payload_crc32_attribute, md_prop_offset));
    }

    void d500_depth_mapping::register_point_cloud_metadata(std::shared_ptr<uvc_sensor> raw_mapping_ep)
    {
        // attributes of md_point_cloud
        auto md_prop_offset = metadata_raw_mode_offset +
            offsetof(md_mapping_mode, intel_point_cloud);

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DEPTH_FRAME_COUNTER,
            make_attribute_parser(&md_point_cloud::depth_frame_counter,
                md_point_cloud_attributes::depth_frame_counter_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_FLOOR_DETECTION,
            make_attribute_parser(&md_point_cloud::floor_detection,
                md_point_cloud_attributes::floor_detection_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_FILL_RATE,
            make_attribute_parser(&md_point_cloud::diagnostic_zone_fill_rate,
                md_point_cloud_attributes::diagnostic_zone_fill_rate, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DEPTH_FILL_RATE,
            make_attribute_parser(&md_point_cloud::depth_fill_rate,
                md_point_cloud_attributes::depth_fill_rate_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SENSOR_ANGLE_ROLL,
            make_attribute_parser(&md_point_cloud::sensor_roll_angle,
                md_point_cloud_attributes::sensor_roll_angle_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SENSOR_ANGLE_PITCH,
            make_attribute_parser(&md_point_cloud::sensor_pitch_angle,
                md_point_cloud_attributes::sensor_pitch_angle_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_MEDIAN_HEIGHT,
            make_attribute_parser(&md_point_cloud::diagnostic_zone_median_height,
                md_point_cloud_attributes::diagnostic_zone_median_height_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DEPTH_STDEV,
            make_attribute_parser(&md_point_cloud::depth_stdev,
                md_point_cloud_attributes::depth_stdev_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SAFETY_PRESET_ID,
            make_attribute_parser(&md_point_cloud::safety_preset_id,
                md_point_cloud_attributes::safety_preset_info, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SAFETY_PRESET_ERROR_TYPE,
            make_attribute_parser(&md_point_cloud::safety_preset_error_type,
                md_point_cloud_attributes::safety_preset_info, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SAFETY_PRESET_ERROR_PARAM_1,
            make_attribute_parser(&md_point_cloud::safety_preset_error_param_1,
                md_point_cloud_attributes::safety_preset_info, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SAFETY_PRESET_ERROR_PARAM_2,
            make_attribute_parser(&md_point_cloud::safety_preset_error_param_2,
                md_point_cloud_attributes::safety_preset_info, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_0_X_CORD,
           make_attribute_parser(&md_point_cloud::danger_zone_point_0_x_cord,
               md_point_cloud_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_0_Y_CORD,
           make_attribute_parser(&md_point_cloud::danger_zone_point_0_y_cord,
               md_point_cloud_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_1_X_CORD,
           make_attribute_parser(&md_point_cloud::danger_zone_point_1_x_cord,
               md_point_cloud_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_1_Y_CORD,
           make_attribute_parser(&md_point_cloud::danger_zone_point_1_y_cord,
               md_point_cloud_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_2_X_CORD,
           make_attribute_parser(&md_point_cloud::danger_zone_point_2_x_cord,
               md_point_cloud_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_2_Y_CORD,
           make_attribute_parser(&md_point_cloud::danger_zone_point_2_y_cord,
               md_point_cloud_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_3_X_CORD,
           make_attribute_parser(&md_point_cloud::danger_zone_point_3_x_cord,
               md_point_cloud_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DANGER_ZONE_POINT_3_Y_CORD,
           make_attribute_parser(&md_point_cloud::danger_zone_point_3_y_cord,
               md_point_cloud_attributes::danger_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_0_X_CORD,
           make_attribute_parser(&md_point_cloud::warning_zone_point_0_x_cord,
               md_point_cloud_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_0_Y_CORD,
           make_attribute_parser(&md_point_cloud::warning_zone_point_0_y_cord,
               md_point_cloud_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_1_X_CORD,
           make_attribute_parser(&md_point_cloud::warning_zone_point_1_x_cord,
               md_point_cloud_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_1_Y_CORD,
           make_attribute_parser(&md_point_cloud::warning_zone_point_1_y_cord,
               md_point_cloud_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_2_X_CORD,
           make_attribute_parser(&md_point_cloud::warning_zone_point_2_x_cord,
               md_point_cloud_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_2_Y_CORD,
           make_attribute_parser(&md_point_cloud::warning_zone_point_2_y_cord,
               md_point_cloud_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_3_X_CORD,
           make_attribute_parser(&md_point_cloud::warning_zone_point_3_x_cord,
               md_point_cloud_attributes::warning_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_WARNING_ZONE_POINT_3_Y_CORD,
           make_attribute_parser(&md_point_cloud::warning_zone_point_3_y_cord,
               md_point_cloud_attributes::warning_zone, md_prop_offset));  

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_0_X_CORD,
           make_attribute_parser(&md_point_cloud::diagnostic_zone_point_0_x_cord,
               md_point_cloud_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_0_Y_CORD,
           make_attribute_parser(&md_point_cloud::diagnostic_zone_point_0_y_cord,
               md_point_cloud_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_1_X_CORD,
           make_attribute_parser(&md_point_cloud::diagnostic_zone_point_1_x_cord,
               md_point_cloud_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_1_Y_CORD,
           make_attribute_parser(&md_point_cloud::diagnostic_zone_point_1_y_cord,
               md_point_cloud_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_2_X_CORD,
           make_attribute_parser(&md_point_cloud::diagnostic_zone_point_2_x_cord,
               md_point_cloud_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_2_Y_CORD,
           make_attribute_parser(&md_point_cloud::diagnostic_zone_point_2_y_cord,
               md_point_cloud_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_3_X_CORD,
           make_attribute_parser(&md_point_cloud::diagnostic_zone_point_3_x_cord,
               md_point_cloud_attributes::diagnostic_zone, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_3_Y_CORD,
           make_attribute_parser(&md_point_cloud::diagnostic_zone_point_3_y_cord,
               md_point_cloud_attributes::diagnostic_zone, md_prop_offset));  

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_NUMBER_OF_3D_VERTICES,
            make_attribute_parser(&md_point_cloud::number_of_3d_vertices,
                md_point_cloud_attributes::number_of_3d_vertices_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_COLOR_FRAME_COUNTER,
            make_attribute_parser(&md_point_cloud::color_frame_counter,
                md_point_cloud_attributes::color_frame_counter_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_COLOR_SYNC_DELTA,
            make_attribute_parser(&md_point_cloud::color_sync_delta_us,
                md_point_cloud_attributes::color_sync_delta_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SEGMENTATION_MODE,
            make_attribute_parser(&md_point_cloud::segmentation_mode,
                md_point_cloud_attributes::segmentation_mode_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_SEGMENTATION_CLASSES,
            make_attribute_parser(&md_point_cloud::segmentation_classes,
                md_point_cloud_attributes::segmentation_classes_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_PCL_OCCLUSION_REMOVAL,
            make_attribute_parser(&md_point_cloud::occlusion_removal,
                md_point_cloud_attributes::occlusion_removal_attribute, md_prop_offset));

        raw_mapping_ep->register_metadata(RS2_FRAME_METADATA_CRC,
            make_attribute_parser(&md_point_cloud::payload_crc32,
                md_point_cloud_attributes::payload_crc32_attribute, md_prop_offset));
    }

void d500_depth_mapping::register_processing_blocks( std::shared_ptr< d500_depth_mapping_sensor > mapping_ep )
    {
        processing_block_factory occ_pbf
            = { { { RS2_FORMAT_Y8, RS2_STREAM_OCCUPANCY } },
                { { RS2_FORMAT_Y8, RS2_STREAM_OCCUPANCY } },
                []() {
                    return std::make_shared< identity_processing_block >();
                } };
        mapping_ep->register_processing_block( occ_pbf );

        processing_block_factory lpc_pbf
            = { { { RS2_FORMAT_Y8, RS2_STREAM_LABELED_POINT_CLOUD } },
                { { RS2_FORMAT_Y8, RS2_STREAM_LABELED_POINT_CLOUD } },
                []() {
                    return std::make_shared< identity_processing_block >();
                } };
        mapping_ep->register_processing_block( lpc_pbf );
        processing_block_factory pcl_pbf
            = { { { RS2_FORMAT_Y8, RS2_STREAM_POINT_CLOUD } },
                { { RS2_FORMAT_XYZ32F, RS2_STREAM_POINT_CLOUD } },
                []() {
                    return std::make_shared< pcl_relabel_block >( RS2_FORMAT_XYZ32F );
                } };
        mapping_ep->register_processing_block( pcl_pbf );
        // Source: Y8 when the USB format control offers XYZRGB, else the GMSL tag's XYZRGB32F, which no USB profile has
        mapping_ep->register_processing_block( { { { _xyzrgb_format_control ? RS2_FORMAT_Y8 : RS2_FORMAT_XYZRGB32F, RS2_STREAM_POINT_CLOUD } },
                                                 { { RS2_FORMAT_XYZRGB32F, RS2_STREAM_POINT_CLOUD } },
                                                 []() { return std::make_shared< pcl_relabel_block >( RS2_FORMAT_XYZRGB32F ); } } );
        // The RGB mask shares the Labeled PCL transport; STREAM_SELECT tells them apart. GMSL has no mask member yet
        bool const rgb_mask = ! _is_mipi_device
                           && is_segmentation_output_supported( RS2_SEGMENTATION_OUTPUT_RGB_MASK, _stream_select_max,
                                                                _segmentation_mode_max );
        LOG_DEBUG( "Segmentation RGB mask " << ( rgb_mask ? "offered" : "not offered" ) << ": STREAM_SELECT max "
                                            << _stream_select_max << ", segmentation mode max " << _segmentation_mode_max );
        if( rgb_mask )
            mapping_ep->register_processing_block(
                { { { RS2_FORMAT_Y8, RS2_STREAM_LABELED_POINT_CLOUD } },
                  { { RS2_FORMAT_Y8, RS2_STREAM_SEGMENTATION, RS2_SEGMENTATION_OUTPUT_RGB_MASK } },
                  []() { return std::make_shared< segmentation_mask_block >( RS2_SEGMENTATION_OUTPUT_RGB_MASK ); } } );
    }

    stream_profiles d500_depth_mapping_sensor::init_stream_profiles()
    {
        auto lock = environment::get_instance().get_extrinsics_graph().lock();
        auto results = synthetic_sensor::init_stream_profiles();
        stream_profiles relevant_results;
        for (auto p : results)
        {
            if (p->get_stream_type() == RS2_STREAM_OCCUPANCY)
            {
                const auto&& profile = to_profile(p.get());
                // Keep only the canvas. The PCL tuples (pcl_profiles) are
                // remapped to RS2_STREAM_POINT_CLOUD by the raw sensor's stream-id resolver;
                // any other GREY size on this interface is not occupancy.
                if (_owner->_is_safety_layout ? (profile.width == 2880)
                                              : (profile.width != 320 || profile.height != 256))
                    continue;
                relevant_results.push_back(std::move(p));
            }
            else if (p->get_stream_type() == RS2_STREAM_LABELED_POINT_CLOUD)
            {
                const auto&& profile = to_profile(p.get());
                if (_owner->_is_safety_layout ? (profile.width == 256)
                                              : (profile.width != 640 || profile.height != 360))
                    continue;
                relevant_results.push_back(std::move(p));
            }
            else if (p->get_stream_type() == RS2_STREAM_POINT_CLOUD)
            {
                if (_owner->_is_safety_layout || ! find_pcl_profile(*p))
                    continue;
                relevant_results.push_back(std::move(p));
            }
            else if (p->get_stream_type() == RS2_STREAM_SEGMENTATION)
            {
                const auto&& profile = to_profile(p.get());
                if (! find_segmentation_profile(profile.index, profile.width, profile.height, profile.fps))
                    continue;
                relevant_results.push_back(std::move(p));
            }
            else
                relevant_results.push_back(std::move(p));  // the Perception sensor's Object Detection
        }
        // XYZ ahead of XYZRGB: a request without a format, or code taking the first profile, keeps getting XYZ
        std::stable_partition( relevant_results.begin(), relevant_results.end(),
                               []( const std::shared_ptr< stream_profile_interface > & p )
                               { return p->get_format() != RS2_FORMAT_XYZRGB32F; } );

        for (auto p : relevant_results)
        {
            // Register stream types
            if (p->get_stream_type() == RS2_STREAM_OCCUPANCY)
                assign_stream(_owner->_occupancy_stream, p);
            else if (p->get_stream_type() == RS2_STREAM_LABELED_POINT_CLOUD)
                assign_stream(_owner->_point_cloud_stream, p);
            else if (p->get_stream_type() == RS2_STREAM_POINT_CLOUD)
                assign_stream(_owner->_pcl_stream, p);
            else if (p->get_stream_type() == RS2_STREAM_SEGMENTATION)
                assign_stream(_owner->_segmentation_stream, p);

            auto&& video = dynamic_cast<video_stream_profile_interface*>(p.get());
            if( ! video )  // the Perception sensor's Object Detection: a perception profile, no image
                continue;
            const auto&& profile = to_profile(p.get());

            std::weak_ptr<d500_depth_mapping_sensor> wp =
                std::dynamic_pointer_cast<d500_depth_mapping_sensor>(this->shared_from_this());
            video->set_intrinsics([profile, wp]()
                {
                    auto sp = wp.lock();
                    if (sp)
                        return sp->get_intrinsics(profile);
                    else
                        return rs2_intrinsics{};
                });
        }

        return relevant_results;
    }

    void d500_depth_mapping_sensor::open(const stream_profiles& requests)
    {
        // D585S keeps its own Mapping stream rules
        if( ! _owner->_is_safety_layout && requests.size() > 1 )
            throw invalid_value_exception(rsutils::string::from()
                << "The Depth Mapping Camera streams one of Point Cloud, Labeled Point Cloud, Occupancy, or Segmentation at a time; "
                << requests.size() << " profiles were requested");

        _owner->colors_with_mapping_or_throw( _owner->get_depth_sensor().get_active_streams(), requests );
        // The selection and the commit inside open() are one transaction; an open sensor reports its own error
        std::lock_guard< std::recursive_mutex > lock( _synthetic_configure_lock );
        if( ! is_opened() )
            _owner->select_mapping_stream(requests);
        synthetic_sensor::open(requests);
    }

    void d500_depth_mapping::select_mapping_stream( const stream_profiles & requests ) const
    {
        static const std::map< rs2_stream, uint8_t > stream_select = { { RS2_STREAM_POINT_CLOUD, ds::MAPPING_STREAM_PCL },
                                                                      { RS2_STREAM_LABELED_POINT_CLOUD, ds::MAPPING_STREAM_LPCL },
                                                                      { RS2_STREAM_OCCUPANCY, ds::MAPPING_STREAM_OG } };
        if( ! _supports_stream_selection || requests.empty() )
            return;
        rs2_stream const type = requests.front()->get_stream_type();
        auto const it = stream_select.find( type );
        bool const mask = type == RS2_STREAM_SEGMENTATION;
        if( it == stream_select.end() && ! mask )
            return;
        // Writable copies: on Windows the KS SET buffer is in/out, and a read-only one faults
        uint8_t select = mask ? segmentation_stream_select( rs2_segmentation_output( requests.front()->get_stream_index() ) )
                              : it->second;
        auto const pcl = _supports_pcl_format ? find_pcl_profile( *requests.front() ) : nullptr;
        LOG_DEBUG( "Mapping XU stream select " << int( select ) << " for " << rs2_stream_to_string( type )
                                               << ( pcl ? ", PCL format " + std::to_string( pcl_code( pcl->format ) ) : std::string() ) );
        uint8_t format = pcl ? pcl_code( pcl->format ) : 0;
        _raw_depth_mapping_ep->invoke_powered( [&]( platform::uvc_device & dev )
        {
            if( ! dev.set_xu( ds::mapping_xu, ds::STREAM_SELECT, &select, sizeof( select ) )
                || ( pcl && ! dev.set_xu( ds::mapping_xu, ds::PCL_FORMAT, &format, sizeof( format ) ) ) )
                throw io_exception( rsutils::string::from()
                                    << "Failed to select " << rs2_stream_to_string( type ) << " on the Mapping XU" );
        } );
    }

    rs2_intrinsics d500_depth_mapping_sensor::get_intrinsics(const stream_profile& profile) const
    {
        return rs2_intrinsics();
    }

    // FW replies with the header followed by { "result": { "code", "message" }, "configured", "params" }.
    // "result" is the outcome of the last SET ("OK", "OUT_OF_RANGE", ...; "IDLE" before any); the rest is read from flash.
    static rsutils::json read_depth_mapping_reply( uvc_sensor & raw_ep )
    {
        std::vector< uint8_t > reply( ds::DEPTH_MAPPING_PARAMS_LEN, 0 );
        raw_ep.invoke_powered( [&]( platform::uvc_device & dev )
        {
            if( ! dev.get_xu( ds::mapping_xu, ds::DEPTH_MAPPING_PARAMS, reply.data(), ds::DEPTH_MAPPING_PARAMS_LEN ) )
                throw io_exception( "Failed to read depth mapping params" );
        } );

        ds::depth_mapping_params_header header;
        std::memcpy( &header, reply.data(), sizeof( header ) );
        auto json = reply.data() + sizeof( header );
        if( header.version != ds::DEPTH_MAPPING_PARAMS_VERSION )
            throw io_exception( rsutils::string::from() << "Unsupported depth mapping params version " << header.version );
        if( header.json_size == 0 || header.json_size > ds::DEPTH_MAPPING_PARAMS_LEN - sizeof( header ) )
            throw io_exception( rsutils::string::from() << "Invalid depth mapping params JSON size " << header.json_size );
        if( rsutils::number::calc_crc32( json, header.json_size ) != header.json_crc )
            throw io_exception( "Depth mapping params CRC mismatch" );
        auto reply_json = rsutils::json::parse( std::string( json, json + header.json_size ), nullptr, false );
        if( reply_json.is_discarded() || ! reply_json.is_object() )
            throw io_exception( "Depth mapping params reply is not a JSON object" );
        return reply_json;
    }

    // A missing key means FW broke the reply contract; say which key instead of surfacing a bare json error
    static rsutils::json const & depth_mapping_reply_field( rsutils::json const & j, char const * key )
    {
        auto it = j.find( key );
        if( it == j.end() )
            throw io_exception( rsutils::string::from() << "Depth mapping params reply is missing '" << key << "'" );
        return *it;
    }

    std::vector< uint8_t > d500_depth_mapping::read_profiles_xu() const
    {
        std::vector< uint8_t > reply( ds::GET_PROFILES_XU_LEN, 0 );
        bool ok = false;
        _raw_depth_mapping_ep->invoke_powered( [&]( platform::uvc_device & dev )
        {
            ok = dev.get_xu( ds::mapping_xu, ds::GET_PROFILES, reply.data(), ds::GET_PROFILES_XU_LEN );
        } );
        if( ! ok )
            throw invalid_value_exception( "GET_PROFILES read failed" );
        return reply;
    }

    std::string d500_depth_mapping::get_depth_mapping_params() const
    {
        if( ! _raw_depth_mapping_ep )
            throw not_implemented_exception( "Depth mapping params are not supported on this device" );
        std::lock_guard< std::mutex > lock( _depth_mapping_params_mutex );
        auto reply = read_depth_mapping_reply( *_raw_depth_mapping_ep );
        return depth_mapping_reply_field( reply, "params" ).dump();
    }

    void d500_depth_mapping::set_depth_mapping_params( const std::string & params_json_str ) const
    {
        if( ! _raw_depth_mapping_ep )
            throw not_implemented_exception( "Depth mapping params are not supported on this device" );

        ds::depth_mapping_params_header header;
        const size_t max_json_size = ds::DEPTH_MAPPING_PARAMS_LEN - sizeof( header );
        if( params_json_str.empty() || params_json_str.size() > max_json_size )
            throw invalid_value_exception( rsutils::string::from() << "Depth mapping params JSON is " << params_json_str.size()
                                                                   << " bytes; must be 1.." << max_json_size );

        auto json = reinterpret_cast< const uint8_t * >( params_json_str.data() );
        header.version = ds::DEPTH_MAPPING_PARAMS_VERSION;
        header.json_size = static_cast< uint16_t >( params_json_str.size() );
        header.json_crc = rsutils::number::calc_crc32( json, params_json_str.size() );

        // Held across SET_CUR and the GET that explains a failure, so that GET reads this call's result
        std::lock_guard< std::mutex > lock( _depth_mapping_params_mutex );
        auto & raw_ep = *_raw_depth_mapping_ep;
        std::vector< uint8_t > data( ds::DEPTH_MAPPING_PARAMS_LEN, 0 );
        std::memcpy( data.data(), &header, sizeof( header ) );
        std::copy( params_json_str.begin(), params_json_str.end(), data.begin() + sizeof( header ) );

        // FW validates and writes flash before completing SET_CUR, and STALLs a rejected payload. Depending on the
        // backend a STALL either throws or returns false; both send us to GET_CUR for FW's reason.
        bool set_ok = false;
        std::string transfer_error;
        try
        {
            raw_ep.invoke_powered( [&]( platform::uvc_device & dev )
            {
                set_ok = dev.set_xu( ds::mapping_xu, ds::DEPTH_MAPPING_PARAMS, data.data(), ds::DEPTH_MAPPING_PARAMS_LEN );
            } );
        }
        catch( std::exception const & e )
        {
            transfer_error = e.what();
        }
        if( set_ok )
            return;

        std::string const failed = transfer_error.empty() ? std::string( "Failed to set depth mapping params" )
                                                          : "Failed to set depth mapping params: " + transfer_error;
        rsutils::json reply;
        try
        {
            reply = read_depth_mapping_reply( raw_ep );
        }
        catch( std::exception const & )
        {
            throw io_exception( failed );
        }
        auto & result = depth_mapping_reply_field( reply, "result" );
        auto & code_field = depth_mapping_reply_field( result, "code" );
        if( ! code_field.is_string() )
            throw io_exception( "Depth mapping params reply has a non-string 'code'" );
        auto code = code_field.get< std::string >();
        // A transfer that failed without FW rejecting it leaves no reason of its own
        if( code == "OK" || code == "IDLE" )
            throw io_exception( failed );

        std::string error = rsutils::string::from() << "Failed to set depth mapping params: " << code << ": "
                                                    << result.value( "message", std::string() );
        // Codes caused by the caller's JSON are invalid values; header, CRC and flash failures are I/O errors
        static const std::set< std::string > invalid_input_codes
            = { "PARSE_ERROR", "UNKNOWN_KEY", "WRONG_TYPE", "OUT_OF_RANGE", "MISSING_MANDATORY" };
        if( invalid_input_codes.count( code ) )
            throw invalid_value_exception( error );
        throw io_exception( error );
    }
}
