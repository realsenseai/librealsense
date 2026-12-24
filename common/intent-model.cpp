// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "intent-model.h"
#include "device-model.h"
#include "subdevice-model.h"
#include "viewer.h"
#include "ux-window.h"

#include <librealsense2/h/rs_dpp_header.h>
#include <realsense_imgui.h>
#include <rsutils/easylogging/easyloggingpp.h>
#include <rsutils/string/from.h>

#include <algorithm>
#include <climits>
#include <regex>

namespace rs2
{
    static int const UNKNOWN = INT_MIN;  // a value that could not be read
    static int const MAX_LISTED_VALUES = 32;  // a control with more values gets a number input instead of a list

    // Column positions, shared by the headers and their rows
    static float const FORMAT_X = 200, SIZE_X = 330, FPS_X = 460, WIRE_X = 540;  // streams
    static float const FORMAT_W = 120;  // the format and wire format lists: fits MOTION_XYZ32F
    static float const CONTROL_X = 150, REQUIRED_X = 380, NOW_X = 560;  // controls

    // Any composite option of the DPP family (see rs_dpp_header.h); its state is the first parameter
#pragma pack( push, 1 )
    struct dpp_value
    {
        dpp_header header;
        int32_t params[8];
    };
    struct dpp_range
    {
        dpp_value min, max, step, def;
    };
#pragma pack( pop )

    static std::string resolution( const stream_profile & p )
    {
        auto vp = p.as< video_stream_profile >();
        return vp ? rsutils::string::from() << vp.width() << " x " << vp.height() : std::string( "-" );
    }

    // The profile as a stream entry of the Intent JSON
    static rsutils::json stream_entry( const stream_profile & p )
    {
        auto vp = p.as< video_stream_profile >();
        return { { "stream", rs2_stream_to_string( p.stream_type() ) }, { "index", p.stream_index() },
                 { "output_format", rs2_format_to_string( p.format() ) }, { "width", vp ? vp.width() : 0 },
                 { "height", vp ? vp.height() : 0 }, { "fps", p.fps() } };
    }

    static std::string sensor_name( const subdevice_model & sub )
    {
        return sub.s->get_info( RS2_CAMERA_INFO_NAME );
    }

    // The controls of an Intent JSON, each with its "sensor"
    static rsutils::json bound_controls( const std::string & json )
    {
        rsutils::json controls = rsutils::json::array();
        for( auto & sensor : rsutils::json::parse( json ).value( "sensors", rsutils::json::array() ) )
            for( auto c : sensor.value( "controls", rsutils::json::array() ) )
            {
                c["sensor"] = sensor["sensor"];
                controls.push_back( c );
            }
        return controls;
    }

    static void push_unique( std::vector< std::string > & v, const std::string & s )
    {
        if( std::find( v.begin(), v.end(), s ) == v.end() )
            v.push_back( s );
    }

    intent_model::intent_model( const device & dev )
        : _dev( dev )
    {
        _probing = static_cast< bool >( _dev );
    }

    intent_model::~intent_model()
    {
        if( _read.valid() )
            _read.wait();
        if( _own.empty() )
            return;
        try
        {
            if( ! _dev.is_streaming() && _dev.get_intent() == _own )
                _dev.clear_intent();
        }
        catch( const std::exception & e )
        {
            LOG_WARNING( "Clearing the Global Intent this Viewer set failed: " << e.what() );
        }
    }

    bool intent_model::declares( int unique_id ) const
    {
        return std::any_of( _declared.begin(), _declared.end(), [&]( const stream_profile & p ) { return p.unique_id() == unique_id; } );
    }

    std::vector< stream_profile > intent_model::declared_profiles( const subdevice_model & sub, bool ticked_only ) const
    {
        std::vector< stream_profile > profiles;
        for( auto & p : _declared )
        {
            auto const ticked = sub.stream_enabled.find( p.unique_id() );
            if( ticked != sub.stream_enabled.end() && ( ticked->second || ! ticked_only ) )
                profiles.push_back( p );
        }
        return profiles;
    }

    // get_intent() also names each stream's wire format, which no profile carries
    void intent_model::set_declared( device_model & model )
    {
        _declared.clear();
        for( auto & sensor : rsutils::json::parse( _json ).value( "sensors", rsutils::json::array() ) )
            for( auto s : sensor.value( "streams", rsutils::json::array() ) )
            {
                s.erase( "wire_format" );
                for( auto & sub : model.subdevices )
                {
                    if( sensor_name( *sub ) != sensor.value( "sensor", std::string() ) )
                        continue;
                    auto it = std::find_if( sub->profiles.begin(), sub->profiles.end(), [&]( const stream_profile & p ) { return stream_entry( p ) == s; } );
                    if( it != sub->profiles.end() )
                        _declared.push_back( *it );
                }
            }
    }

    void intent_model::update( device_model & model, viewer_model & viewer )
    {
        if( _read.valid() && _read.wait_for( std::chrono::seconds( 0 ) ) == std::future_status::ready )
        {
            try
            {
                take( _read.get(), model, viewer );
            }
            catch( const not_implemented_error & )  // the firmware takes no Intent
            {
                _probing = false;
            }
            catch( const std::exception & e )
            {
                LOG_DEBUG( "Reading the Global Intent failed: " << e.what() );
            }
        }
        if( _read.valid() || ! ( _supported || _probing ) || ! _poll )
            return;
        std::vector< std::function< int() > > readers;
        if( _window_open )
            for( auto & c : _controls )
                readers.push_back( c.read );
        // Off the UI thread: every call is a camera transaction
        _read = std::async( std::launch::async, [dev = _dev, readers, generation = _generation, window = _window_open]
        {
            reading r;
            r.generation = generation;
            r.set = dev.is_intent_set();
            r.streaming = dev.is_streaming();
            if( r.set || window )
            {
                r.json = dev.get_intent();
                if( dev.is_intent_set() != r.set )  // set or cleared by another application in between: read again
                    r.generation = -1;
            }
            for( auto & read : readers )
            {
                try
                {
                    r.now.push_back( read() );
                }
                catch( const std::exception & e )
                {
                    LOG_DEBUG( "Reading a bound control failed: " << e.what() );
                    r.now.push_back( UNKNOWN );
                }
            }
            return r;
        } );
    }

    void intent_model::take( const reading & r, device_model & model, viewer_model & viewer )
    {
        _supported = true;
        if( r.generation != _generation )  // started before this Viewer's last write
            return;
        _streaming = r.streaming;
        for( size_t i = 0; i < r.now.size() && i < _controls.size(); ++i )
        {
            _controls[i].now_known = r.now[i] != UNKNOWN;
            if( _controls[i].now_known )
                _controls[i].now = r.now[i];
        }
        bool const changed = r.set != _set || ( r.set && r.json != _json );
        if( ! r.json.empty() )
            _json = r.json;
        if( ! changed )
            return;

        _set = r.set;
        _declared.clear();
        if( _set )
            set_declared( model );
        std::string note;
        if( _set && _json != _own )
            note = "Global Intent set by another application. The stream selection follows it.";
        else if( ! _set )
            note = "Global Intent cleared by another application.";
        if( note.empty() )
            return;
        _own.clear();
        model.follow_intent();
        if( _window_open && _set )
            fill_from_intent();
        if( _window_open )
            report( note, false );
        viewer.not_model->add_notification( { note, RS2_LOG_SEVERITY_INFO, RS2_NOTIFICATION_CATEGORY_UNKNOWN_ERROR } );
    }

    void intent_model::build_rows( device_model & model )
    {
        _streams.clear();
        for( auto & sub : model.subdevices )
        {
            size_t const first = _streams.size();
            for( auto & p : sub->profiles )
            {
                auto it = std::find_if( _streams.begin() + first, _streams.end(), [&]( const stream_row & row ) { return row.selected.unique_id() == p.unique_id(); } );
                if( it == _streams.end() )
                {
                    stream_row row;
                    row.sub = sub;
                    row.name = p.stream_name();
                    row.selected = p;
                    _streams.push_back( row );
                    it = _streams.end() - 1;
                }
                it->profiles.push_back( p );
            }
            std::stable_sort( _streams.begin() + first, _streams.end(), []( const stream_row & a, const stream_row & b )
                              { return std::make_pair( a.selected.stream_type(), a.selected.stream_index() )
                                     < std::make_pair( b.selected.stream_type(), b.selected.stream_index() ); } );
        }

        // get_intent() lists every bound control
        _controls.clear();
        for( auto & c : bound_controls( _json ) )
        {
            control_row row;
            row.sensor = c.value( "sensor", std::string() );
            row.composite = c.contains( "composite_option" );
            row.name = c.value( row.composite ? "composite_option" : "option", std::string() );
            row.required = c.value( "value", 0 );
            auto sub = std::find_if( model.subdevices.begin(), model.subdevices.end(), [&]( const std::shared_ptr< subdevice_model > & s )
                                     { return row.sensor == sensor_name( *s ); } );
            if( sub == model.subdevices.end() )
                continue;
            auto s = ( *sub )->s;
            if( row.composite )
            {
                int id = 0;
                while( id < RS2_COMPOSITE_OPTION_COUNT && row.name != rs2_composite_option_id_to_string( rs2_composite_option_id( id ) ) )
                    ++id;
                if( id == RS2_COMPOSITE_OPTION_COUNT )
                    continue;
                auto const cid = rs2_composite_option_id( id );
                std::shared_ptr< options > owner;  // the sensor or one of its embedded filters
                if( s->supports_composite_option( cid ) )
                    owner = s;
                for( auto & f : s->query_embedded_filters() )
                    if( ! owner && f.supports_composite_option( cid ) )
                        owner = std::make_shared< embedded_filter >( f );
                if( ! owner )
                    continue;
                auto const range = owner->get_composite_option_range_as< dpp_range >( cid );
                for( int v = range.min.params[0]; v <= range.max.params[0]; ++v )
                    row.values.push_back( v );
                row.def = range.def.params[0];
                row.read = [owner, cid] { return owner->get_composite_option_as< dpp_value >( cid ).params[0]; };
                row.write = [owner, cid]( int v )
                {
                    auto value = owner->get_composite_option_as< dpp_value >( cid );
                    value.params[0] = v;
                    owner->set_composite_option_from( cid, value );
                };
            }
            else
            {
                auto const opt = rs2_option_from_string( row.name.c_str() );
                if( ! s->supports( opt ) )
                    continue;
                auto const range = s->get_option_range( opt );
                if( range.step > 0 && ( range.max - range.min ) / range.step < MAX_LISTED_VALUES )
                    for( float v = range.min; v <= range.max; v += range.step )
                    {
                        row.values.push_back( int( v ) );
                        auto desc = s->get_option_value_description( opt, v );
                        row.labels.push_back( desc ? desc : "" );
                    }
                row.def = int( range.def );
                row.read = [s, opt] { return int( s->get_option( opt ) ); };
                row.write = [s, opt]( int v ) { s->set_option( opt, float( v ) ); };
            }
            row.labels.resize( row.values.size() );
            bool const toggle = row.values.size() == 2 && row.values[0] == 0 && row.values[1] == 1;
            for( size_t i = 0; i < row.values.size(); ++i )
                if( row.labels[i].empty() )
                    row.labels[i] = toggle ? ( i ? "On" : "Off" ) : std::to_string( row.values[i] );
            _controls.push_back( row );
        }
    }

    void intent_model::declare( const std::vector< stream_profile > & profiles )
    {
        for( auto & row : _streams )
        {
            auto it = std::find_if( profiles.begin(), profiles.end(), [&]( const stream_profile & p ) { return p.unique_id() == row.selected.unique_id(); } );
            row.declared = it != profiles.end();
            row.wire.clear();
            if( row.declared )
                row.selected = *it;
        }
    }

    void intent_model::fill_from_selection( device_model & model )
    {
        std::vector< stream_profile > selected;
        for( auto & sub : model.subdevices )
        {
            try
            {
                auto const profiles = _set ? declared_profiles( *sub, true ) : sub->get_selected_profiles( false );
                selected.insert( selected.end(), profiles.begin(), profiles.end() );
            }
            catch( const std::exception & e )  // nothing of this sensor is declared
            {
                LOG_DEBUG( "No valid selection on " << sub->s->get_info( RS2_CAMERA_INFO_NAME ) << ": " << e.what() );
            }
        }
        declare( selected );
        for( auto & c : _controls )
            if( c.now_known )
                c.required = c.now;
        report( "Filled from the current stream selection and control values. Validate checks it with the camera.", false );
    }

    void intent_model::fill_from_intent()
    {
        declare( _declared );
        // A wire format other than the default was chosen
        for( auto & sensor : rsutils::json::parse( _json ).value( "sensors", rsutils::json::array() ) )
            for( auto s : sensor.value( "streams", rsutils::json::array() ) )
            {
                auto const wire = s.value( "wire_format", std::string() );
                s.erase( "wire_format" );
                for( auto & row : _streams )
                    if( row.declared && stream_entry( row.selected ) == s )
                    {
                        auto const wires = row.sub->s->get_wire_formats( row.selected );
                        row.wire = wires.empty() || wire == rs2_format_to_string( wires.front() ) ? "" : wire;
                    }
            }
        for( auto & e : bound_controls( _json ) )
            for( auto & c : _controls )
                if( e.value( "sensor", std::string() ) == c.sensor && e.value( c.composite ? "composite_option" : "option", std::string() ) == c.name )
                    c.required = e.value( "value", 0 );
    }

    // The streams the Viewer ticks at connect (default profiles) and each control's default
    void intent_model::fill_defaults()
    {
        for( auto & row : _streams )
        {
            auto def = std::find_if( row.profiles.begin(), row.profiles.end(), []( const stream_profile & p ) { return p.is_default(); } );
            row.declared = def != row.profiles.end();
            row.selected = row.declared ? *def : row.profiles.front();
            row.wire.clear();
        }
        for( auto & c : _controls )
            c.required = c.def;
    }

    rsutils::json intent_model::entry( const stream_row & row ) const
    {
        auto e = stream_entry( row.selected );
        if( ! row.wire.empty() )
            e["wire_format"] = row.wire;
        return e;
    }

    std::string intent_model::to_json() const
    {
        rsutils::json sensors = rsutils::json::array();
        auto const sensor_entry = [&]( const std::string & name ) -> rsutils::json &
        {
            for( auto & e : sensors )
                if( e["sensor"] == name )
                    return e;
            sensors.push_back( { { "sensor", name }, { "streams", rsutils::json::array() }, { "controls", rsutils::json::array() } } );
            return sensors.back();
        };
        for( auto & row : _streams )
            if( row.declared )
                sensor_entry( sensor_name( *row.sub ) )["streams"].push_back( entry( row ) );
        for( auto & c : _controls )
            sensor_entry( c.sensor )["controls"].push_back( { { c.composite ? "composite_option" : "option", c.name }, { "value", c.required } } );
        return rsutils::json( { { "sensors", sensors } } ).dump( 2 );
    }

    // "sensors[S].streams[N]" / "sensors[S].controls[N]" in an error is the entry's place in the input JSON, i.e.
    // to_json() (see rs2_validate_intent). It means nothing to the user: mark that row and cut it from the text
    void intent_model::report( const std::string & text, bool error )
    {
        _message = text;
        _message_error = error;
        for( auto & row : _streams )
            row.named_by_error = false;
        for( auto & c : _controls )
            c.named_by_error = false;
        std::smatch m;
        if( ! error || ! std::regex_search( text, m, std::regex( R"(Intent sensors\[(\d+)\]\.(streams|controls)\[(\d+)\]:? *)" ) ) )
            return;
        _message = m.prefix().str() + m.suffix().str();
        auto const sensors = rsutils::json::parse( to_json() )["sensors"];
        size_t const s = std::stoul( m[1] ), k = std::stoul( m[3] );
        if( s >= sensors.size() || k >= sensors[s][m[2].str()].size() )
            return;
        auto const & sensor = sensors[s]["sensor"];
        auto const & e = sensors[s][m[2].str()][k];
        if( m[2] == "controls" )
            for( auto & c : _controls )
                c.named_by_error = c.sensor == sensor && c.name == e.value( c.composite ? "composite_option" : "option", std::string() );
        else
            for( auto & row : _streams )
                row.named_by_error = row.declared && sensor_name( *row.sub ) == sensor && entry( row ) == e;
    }

    // Declares, then sets the bound controls to their declared values: the Intent itself changes no control
    void intent_model::apply( device_model & model )
    {
        _dev.set_intent( to_json() );
        ++_generation;
        std::string failed;
        for( auto & c : _controls )
        {
            if( c.now_known && c.now == c.required )
                continue;
            try
            {
                c.write( c.required );
                c.now = c.required;
                c.now_known = true;
            }
            catch( const std::exception & e )
            {
                failed += ( failed.empty() ? "" : "; " ) + c.name + ": " + e.what();
            }
        }
        _json = _own = _dev.get_intent();
        _set = true;
        set_declared( model );
        model.follow_intent();
        if( failed.empty() )
            report( "Applied. The sensors' stream selection and controls follow the Intent.", false );
        else
            report( "Applied, but setting the controls failed: " + failed, true );
    }

    static int combo( const char * id, float x, float width, const std::vector< std::string > & labels, const std::string & current )
    {
        ImGui::SameLine( x );
        if( labels.size() < 2 )  // nothing to choose: a read-only box
        {
            std::string text = labels.empty() ? "-" : labels.front();
            ImGui::PushItemWidth( width );
            ImGui::InputText( id, &text[0], text.size() + 1, ImGuiInputTextFlags_ReadOnly );
            ImGui::PopItemWidth();
            return -1;
        }
        std::vector< const char * > items;
        for( auto & l : labels )
            items.push_back( l.c_str() );
        int i = int( std::find( labels.begin(), labels.end(), current ) - labels.begin() );
        int const before = i;
        ImGui::PushItemWidth( width );
        ImGui::Combo( id, &i, items.data(), int( items.size() ) );
        ImGui::PopItemWidth();
        return i != before ? i : -1;
    }

    static void mark_row()
    {
        auto const pos = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled( pos, { pos.x + ImGui::GetContentRegionAvail().x, pos.y + ImGui::GetFrameHeight() },
                                                   ImColor( redish.x, redish.y, redish.z, 0.3f ) );
    }

    void intent_model::draw_stream_row( stream_row & row )
    {
        ImGui::PushID( &row );
        if( row.named_by_error )
            mark_row();
        ImGui::Checkbox( row.name.c_str(), &row.declared );
        ImGui::BeginDisabled( ! row.declared );
        // Each list holds what the profiles offer with the choices to its left, so the row is always a real profile
        std::string const format = rs2_format_to_string( row.selected.format() ), size = resolution( row.selected ),
                          fps = std::to_string( row.selected.fps() );
        std::vector< std::string > formats, sizes, rates;
        for( auto & p : row.profiles )
        {
            push_unique( formats, rs2_format_to_string( p.format() ) );
            if( rs2_format_to_string( p.format() ) == format )
                push_unique( sizes, resolution( p ) );
            if( rs2_format_to_string( p.format() ) == format && resolution( p ) == size )
                push_unique( rates, std::to_string( p.fps() ) );
        }
        std::sort( rates.begin(), rates.end(), []( const std::string & a, const std::string & b ) { return std::stoi( a ) < std::stoi( b ); } );
        int const f = combo( "##format", FORMAT_X, FORMAT_W, formats, format );
        int const s = combo( "##size", SIZE_X, 120, sizes, size );
        int const r = combo( "##fps", FPS_X, 70, rates, fps );
        // The first wire format is the SDK's default, which the Intent JSON leaves out
        if( row.wires_of != row.selected.get() )
        {
            row.wires.clear();
            for( auto w : row.sub->s->get_wire_formats( row.selected ) )
                row.wires.push_back( rs2_format_to_string( w ) );
            row.wires_of = row.selected.get();
            if( std::find( row.wires.begin(), row.wires.end(), row.wire ) == row.wires.end() )
                row.wire.clear();
        }
        if( row.wires.size() > 1 )  // shown only when there is a choice
        {
            int const w = combo( "##wire", WIRE_X, FORMAT_W, row.wires, row.wire.empty() ? row.wires.front() : row.wire );
            if( w >= 0 )
                row.wire = w ? row.wires[w] : "";
            if( ImGui::IsItemHovered() )
                RsImGui::CustomTooltip( "%s", "The format the camera sends, converted by the SDK. The first is the default" );
        }
        std::string const want_format = f >= 0 ? formats[f] : format, want_size = s >= 0 ? sizes[s] : size, want_fps = r >= 0 ? rates[r] : fps;
        if( f >= 0 || s >= 0 || r >= 0 )
        {
            int best = -1;  // the profile of this format closest to the size and rate chosen
            for( auto & p : row.profiles )
            {
                if( rs2_format_to_string( p.format() ) != want_format )
                    continue;
                int const score = ( resolution( p ) == want_size ) * 2 + ( std::to_string( p.fps() ) == want_fps );
                if( score > best )
                {
                    best = score;
                    row.selected = p;
                }
            }
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }

    void intent_model::draw_control_row( control_row & row )
    {
        ImGui::PushID( &row );
        if( row.named_by_error )
            mark_row();
        ImGui::AlignTextToFramePadding();
        ImGui::Text( "%s", row.sensor.c_str() );
        ImGui::SameLine( CONTROL_X );
        ImGui::Text( "%s", row.name.c_str() );
        auto const label = [&]( int v )
        {
            auto it = std::find( row.values.begin(), row.values.end(), v );
            return it == row.values.end() ? std::to_string( v ) : row.labels[it - row.values.begin()];
        };
        if( row.values.empty() )
        {
            ImGui::SameLine( REQUIRED_X );
            ImGui::PushItemWidth( 150 );
            ImGui::InputInt( "##required", &row.required );
            ImGui::PopItemWidth();
        }
        else
        {
            std::vector< std::string > labels;
            for( auto v : row.values )
                labels.push_back( label( v ) );
            int const i = combo( "##required", REQUIRED_X, 150, labels, label( row.required ) );
            if( i >= 0 )
                row.required = row.values[i];
        }
        ImGui::SameLine( NOW_X );
        ImGui::PushStyleColor( ImGuiCol_Text, row.now_known && row.now != row.required ? orange : grey );
        ImGui::Text( "%s", row.now_known ? label( row.now ).c_str() : "?" );
        ImGui::PopStyleColor();
        ImGui::PopID();
    }

    void intent_model::open( device_model & model )
    {
        _json = _dev.get_intent();
        build_rows( model );
        report( "", false );
        if( _set )
            fill_from_intent();
        else
            fill_from_selection( model );
        _window_open = true;
    }

    void intent_model::draw_rows()
    {
        ImGui::TextDisabled( "Stream" );
        ImGui::SameLine( FORMAT_X );
        ImGui::TextDisabled( "Format" );
        ImGui::SameLine( SIZE_X );
        ImGui::TextDisabled( "Resolution" );
        ImGui::SameLine( FPS_X );
        ImGui::TextDisabled( "FPS" );
        ImGui::SameLine( WIRE_X );
        ImGui::TextDisabled( "Wire format" );
        subdevice_model * sensor = nullptr;
        for( auto & row : _streams )
        {
            if( row.sub.get() != sensor )
            {
                sensor = row.sub.get();
                ImGui::TextColored( sensor_header_light_blue + 0.3f, "%s", sensor->s->get_info( RS2_CAMERA_INFO_NAME ) );
            }
            draw_stream_row( row );
        }
        if( ! _controls.empty() )
        {
            ImGui::Separator();
            ImGui::TextDisabled( "Bound controls" );
            ImGui::SameLine( REQUIRED_X );
            ImGui::TextDisabled( "Required" );
            ImGui::SameLine( NOW_X );
            ImGui::TextDisabled( "Now" );
            for( auto & c : _controls )
                draw_control_row( c );
        }
        ImGui::Separator();
        if( ImGui::TreeNode( "JSON that Apply sends" ) )
        {
            std::string text = to_json();
            ImGui::InputTextMultiline( "##json", &text[0], text.size() + 1, { -1, 200 }, ImGuiInputTextFlags_ReadOnly );
            ImGui::TreePop();
        }
    }

    bool intent_model::draw_actions( device_model & model, bool busy )
    {
        bool start = false;
        char const * const busy_tip = "Stop every stream of the camera first: it takes an Intent only while idle";
        auto const act = [&]( const std::function< void() > & f )
        {
            try
            {
                f();
            }
            catch( const std::exception & e )
            {
                report( e.what(), true );
            }
        };
        bool const any = std::any_of( _streams.begin(), _streams.end(), []( const stream_row & row ) { return row.declared; } );
        ImGui::BeginDisabled( busy || ! any );
        if( ImGui::Button( "Validate" ) )
            act( [&] {
                _dev.validate_intent( to_json() );
                report( "Valid: the camera would accept this Intent. Nothing was stored.", false );
            } );
        ImGui::SameLine();
        if( ImGui::Button( "Apply" ) )
            act( [&] { apply( model ); } );
        ImGui::SameLine();
        if( ImGui::Button( "Apply & Start" ) )
            act( [&] {
                apply( model );
                start = ! _message_error;
            } );
        ImGui::EndDisabled();
        if( ( busy || ! any ) && ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
            RsImGui::CustomTooltip( busy ? busy_tip : "Declare at least one stream" );
        ImGui::SameLine();
        ImGui::BeginDisabled( busy || ! _set );
        if( ImGui::Button( "Clear Intent" ) )
            act( [&] {
                _dev.clear_intent();
                ++_generation;
                _own.clear();
                _set = false;
                _declared.clear();
                report( "Cleared: any stream can start.", false );
            } );
        ImGui::EndDisabled();
        if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
            RsImGui::CustomTooltip( ! _set ? "No Intent is set" : busy ? busy_tip : "Clear the Intent: any stream can start again" );
        return start;
    }

    bool intent_model::draw_window( ux_window & window, device_model & model, std::string & error_message )
    {
        std::string const title = rsutils::string::from() << "Global Intent##" << model.id;
        bool const busy = _streaming || model.is_streaming();
        if( _open_requested )
        {
            _open_requested = false;
            try
            {
                open( model );
                ImGui::OpenPopup( title.c_str() );
            }
            catch( const std::exception & e )
            {
                error_message = rsutils::string::from() << "Opening the Global Intent window failed: " << e.what();
            }
        }
        if( ! _window_open )
            return false;

        bool start = false;
        // The rows end at the wire format list, then the rows' padding and scrollbar, then the window's 10 px each side
        float const w = WIRE_X + FORMAT_W + 30 + ImGui::GetStyle().ScrollbarSize, h = std::min( 720.f, window.height() - 20 );
        ImGui::SetNextWindowPos( { std::max( window.width() - w, 0.f ) / 2, std::max( window.height() - h, 0.f ) / 2 } );
        ImGui::SetNextWindowSize( { w, h } );
        ImGui::PushStyleColor( ImGuiCol_PopupBg, sensor_bg );
        ImGui::PushStyleColor( ImGuiCol_TextSelectedBg, light_grey );
        ImGui::PushStyleColor( ImGuiCol_Text, light_grey );
        ImGui::PushStyleColor( ImGuiCol_Button, button_color );
        ImGui::PushStyleColor( ImGuiCol_ButtonHovered, button_color + 0.1f );
        ImGui::PushStyleColor( ImGuiCol_ButtonActive, button_color + 0.1f );
        ImGui::PushStyleVar( ImGuiStyleVar_WindowPadding, ImVec2( 10, 10 ) );
        ImGui::PushStyleVar( ImGuiStyleVar_WindowRounding, 1 );
        auto const flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;
        if( ImGui::BeginPopupModal( title.c_str(), nullptr, flags ) )
        {
            ImGui::PushFont( window.get_large_font() );
            ImGui::PushStyleColor( ImGuiCol_Text, white );
            ImGui::Text( "Global Intent" );
            ImGui::PopStyleColor();
            ImGui::PopFont();
            float const title_height = ImGui::GetItemRectSize().y;
            ImGui::SameLine();
            ImGui::SetCursorPosY( ImGui::GetCursorPosY() + title_height - ImGui::GetTextLineHeight() );  // bottom-aligned
            ImGui::TextDisabled( "%s  S/N %s", _dev.get_info( RS2_CAMERA_INFO_NAME ), _dev.get_info( RS2_CAMERA_INFO_SERIAL_NUMBER ) );
            ImGui::Separator();

            std::string state = _set ? "An Intent is set: only declared streams can start." : "No Intent is set: any stream can start.";
            if( busy )
                state += _set ? " The camera is streaming: Apply and Clear wait until every stream stops."
                              : " The camera is streaming: Apply waits until every stream stops.";
            if( _set )
                state += _json == _own ? " Set by this Viewer." : " Set by another application.";
            ImGui::TextWrapped( "%s", state.c_str() );

            if( ImGui::Button( "From current selection" ) )
                fill_from_selection( model );
            ImGui::SameLine();
            if( ImGui::Button( "Reset to defaults" ) )
            {
                fill_defaults();
                report( "Reset to the default streams and profiles and each control's default. Validate checks it with the camera.", false );
            }
            ImGui::SameLine();
            ImGui::BeginDisabled( ! _set );
            if( ImGui::Button( "Read from camera" ) )
            {
                fill_from_intent();
                report( "Showing the Intent set on the camera.", false );
            }
            ImGui::EndDisabled();
            if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
                RsImGui::CustomTooltip( _set ? "Load the Intent set on the camera, dropping the edits made here" : "No Intent is set on the camera" );

            float const footer = ImGui::GetFrameHeightWithSpacing() * 2 + ImGui::GetTextLineHeightWithSpacing() * ( _message.empty() ? 0 : 2 );
            ImGui::BeginChild( "##intent rows", { w - 20, ImGui::GetContentRegionAvail().y - footer }, true );
            draw_rows();
            ImGui::EndChild();

            if( ! _message.empty() )
            {
                ImGui::PushStyleColor( ImGuiCol_Text, _message_error ? redish : light_blue );
                ImGui::TextWrapped( "%s", _message.c_str() );
                ImGui::PopStyleColor();
            }

            start = draw_actions( model, busy );
            ImGui::SameLine( w - 10 - ImGui::CalcTextSize( "Close" ).x - ImGui::GetStyle().FramePadding.x * 2 );  // right-aligned
            if( ImGui::Button( "Close" ) || start )
            {
                _window_open = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::TextDisabled( "Choices list the camera's profiles and are not pre-checked: the camera validates the Intent on Apply." );
            ImGui::EndPopup();
        }
        else
            _window_open = false;
        ImGui::PopStyleVar( 2 );
        ImGui::PopStyleColor( 6 );
        return start;
    }
}
