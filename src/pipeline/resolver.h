// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2015 RealSense, Inc. All Rights Reserved.

#pragma once

#include <map>
#include <mutex>
#include <condition_variable>
#include <algorithm>
#include <cmath>
#include <set>
#include <vector>
#include "sensor.h"
#include "types.h"
#include "stream.h"
#include <src/core/device-interface.h>

namespace librealsense
{
    namespace util
    {
        enum config_preset
        {
            best_quality,
            largest_image,
            highest_framerate,
        };

        class config
        {
        public:
            struct index_type
            {
                rs2_stream stream;
                int index;

                bool operator<(const index_type& other) const
                {
                    return std::make_pair(stream, index) <
                        std::make_pair(other.stream, other.index);
                }
            };

            static bool match_stream(const index_type& a, const index_type& b)
            {
                if (a.stream != RS2_STREAM_ANY && b.stream != RS2_STREAM_ANY && (a.stream != b.stream))
                    return false;
                if (a.index != -1 && b.index != -1 && (a.index != b.index))
                    return false;

                return true;
            }

            template<class Stream_Profile>
            static bool match(const Stream_Profile& a, const Stream_Profile& b)
            {
                if (a.stream_type() != RS2_STREAM_ANY && b.stream_type() != RS2_STREAM_ANY && (a.stream_type() != b.stream_type()))
                    return false;
                 if (a.stream_index() != -1 && b.stream_index() != -1 && (a.stream_index() != b.stream_index()))
                     return false;
                if (a.format() != RS2_FORMAT_ANY && b.format() != RS2_FORMAT_ANY && (a.format() != b.format()))
                    return false;
                if (a.fps() != 0 && b.fps() != 0 && (a.fps() != b.fps()))
                    return false;

                if (auto vid_a = dynamic_cast<video_stream_profile_interface*>(a))
                {
                    if (auto vid_b = dynamic_cast<video_stream_profile_interface*>(b))
                    {
                        if (vid_a->get_width() != 0 && vid_b->get_width() != 0 && (vid_a->get_width() != vid_b->get_width()))
                            return false;
                        if (vid_a->get_height() != 0 && vid_b->get_height() != 0 && (vid_a->get_height() != vid_b->get_height()))
                            return false;
                    }
                    else return false;
                }
                return true;
            }

            static bool match(const stream_profile_interface* a, const stream_profile& b)
            {
                if (a->get_stream_type() != RS2_STREAM_ANY && b.stream != RS2_STREAM_ANY && (a->get_stream_type() != b.stream))
                    return false;
                if (a->get_stream_index() != -1 && b.index != -1 && (a->get_stream_index() != b.index))
                    return false;
                if (a->get_format() != RS2_FORMAT_ANY && b.format != RS2_FORMAT_ANY && (a->get_format() != b.format))
                    return false;
                if (a->get_framerate() != 0 && b.fps != 0 && (a->get_framerate() != b.fps))
                    return false;

                if (auto vid_a = dynamic_cast<const video_stream_profile_interface*>(a))
                {
                    if (vid_a->get_width() != 0 && b.width != 0 && (vid_a->get_width() != b.width))
                        return false;
                    if (vid_a->get_height() != 0 && b.height != 0 && (vid_a->get_height() != b.height))
                        return false;
                }

                return true;
            }

            static bool has_wildcards(const stream_profile_interface* a)
            {
                if (a->get_framerate() == 0 || a->get_stream_type() == RS2_STREAM_ANY || a->get_stream_index() == -1 || a->get_format() == RS2_FORMAT_ANY) return true;
                if (auto vid_a = dynamic_cast<const video_stream_profile_interface*>(a))
                {
                    if (vid_a->get_width() == 0 || vid_a->get_height() == 0) return true;
                }
                return false;
            }

            static bool has_wildcards(const stream_profile& a)
            {
                if (a.fps == 0 || a.stream == RS2_STREAM_ANY || a.format == RS2_FORMAT_ANY) return true;
                if (a.width == 0 || a.height == 0) return true;
                if (a.index == -1) return true;
                return false;
            }

            std::map<index_type, stream_profile> get_requests()
            {
                return _requests;
            }

            class multistream
            {
            public:
                multistream() {}

                explicit multistream(std::map<int, sensor_interface*> results,
                                     std::map<index_type, std::shared_ptr<stream_profile_interface>> profiles,
                                     std::map<int, stream_profiles> dev_to_profiles,
                                     std::map< index_type, rs2_format > wire_formats)
                        :   _profiles(std::move(profiles)),
                            _dev_to_profiles(std::move(dev_to_profiles)),
                            _results(std::move(results)),
                            _wire_formats(std::move(wire_formats))
                {}

                // The wire format a stream is opened from; RS2_FORMAT_ANY for the default
                rs2_format wire_format( index_type stream ) const
                {
                    auto it = _wire_formats.find( stream );
                    return it != _wire_formats.end() ? it->second : RS2_FORMAT_ANY;
                }

                void open()
                {
                    // Camera has a limitation such that opening the color sensor after the
                    // depth sensor may cause the depth sensor a reset. 
                    // This artifact may cause unexpected behavior when we ask to stop the sensor in parallel or control it
                    // while it is doing a reset. 
                    // As a workaround for pipeline API usage, we use the assumption that depth sensor is first in the map if it is added to the configuration,
                    // When we reverse iterate it, the depth sensor opening will be last This should not affect other stream
                    // which are capable of being opened decoupled from other sensors
                    _opened.clear();
                    _started.clear();
                    with_rollback( [&]
                    {
                        for( auto const & step : ordered_opens( true ) )
                        {
                            open( _results.at( step.first ), step.second );
                            _opened.push_back( _results.at( step.first ) );
                        }
                    } );
                }

                template<class T>
                void start(T callback)
                {
                    // USB starts the hardware at open(), DDS at start(). Keep the same
                    // dependencies in both orders, with derived streams last.
                    with_rollback( [&]
                    {
                        for( int index : ordered_sensor_indices( false ) )
                        {
                            _results.at( index )->start( callback );
                            _started.push_back( _results.at( index ) );
                        }
                    } );
                }

                template< class T >
                void open_and_start( T callback )
                {
                    // Calling open() than start() opens all relevant sensors before starting any of them.
                    // For some device backends we want to open and start each sensor before opening the next sensor.
                    _opened.clear();
                    _started.clear();
                    with_rollback( [&]
                    {
                        for( auto const & step : ordered_opens( true ) )
                        {
                            auto sub = _results.at( step.first );
                            open( sub, step.second );
                            _opened.push_back( sub );
                            if( std::find( _started.begin(), _started.end(), sub ) != _started.end() )
                                continue;   // the rest of the pose's sensor joins its running streams
                            sub->start( callback );
                            _started.push_back( sub );
                        }
                    } );
                }

                void stop()
                {
                    for (auto&& sensor : _results)
                        sensor.second->stop();
                }

                void close()
                {
                    for (auto&& sensor : _results)
                        sensor.second->close();
                }
                std::map<index_type, std::shared_ptr<stream_profile_interface>> get_profiles() const
                {
                    return _profiles;
                }

                std::map<int, stream_profiles> get_profiles_per_sensor() const
                {
                    return _dev_to_profiles;
                }
            private:
                friend class config;

                void open( sensor_interface * sub, const stream_profiles & profiles ) const
                {
                    std::vector< rs2_format > wires;
                    for( auto & p : profiles )
                        wires.push_back( wire_format( { p->get_stream_type(), p->get_stream_index() } ) );
                    sub->open_with_wire_formats( profiles, wires );
                }

                // On failure, stops and closes only what this multistream started and opened, then rethrows: the
                // pipeline never becomes active, so nothing else would release them.
                template< class F >
                void with_rollback( F && action )
                {
                    try
                    {
                        action();
                    }
                    catch( ... )
                    {
                        for( auto sub : _started )
                            try { sub->stop(); } catch( ... ) {}
                        for( auto sub : _opened )
                            try { sub->close(); } catch( ... ) {}
                        _started.clear();
                        _opened.clear();
                        throw;
                    }
                }

                // On D585 USB, opening Pose locks the stereo resolution. VGA and HD need a
                // running Depth or IR stream to select the grid before the tracker starts.
                bool stereo_before_pose( device_interface const & dev ) const
                {
                    if( ! dev.supports_info( RS2_CAMERA_INFO_PRODUCT_LINE )
                        || dev.get_info( RS2_CAMERA_INFO_PRODUCT_LINE ) != "D500"
                        || ! dev.supports_info( RS2_CAMERA_INFO_CONNECTION_TYPE )
                        || dev.get_info( RS2_CAMERA_INFO_CONNECTION_TYPE ) != "USB" )
                        return false;

                    for( auto const & entry : _profiles )
                    {
                        if( entry.first.stream != RS2_STREAM_DEPTH && entry.first.stream != RS2_STREAM_INFRARED )
                            continue;
                        auto const profile = config::to_request( entry.second.get() );
                        if( ( profile.width == 640 && profile.height == 480 )
                            || ( profile.width == 1280 && profile.height == 720 ) )
                            return true;
                    }
                    return false;
                }

                // Keep Pose separate from the rest of its sensor, which joins the derived streams last.
                std::vector< std::pair< int, stream_profiles > > ordered_opens( bool reverse ) const
                {
                    std::vector< std::pair< int, stream_profiles > > pose, producers, derived;
                    auto add = [&]( int index )
                    {
                        stream_profiles rest;
                        for( auto const & p : _dev_to_profiles.at( index ) )
                            if( p->get_stream_type() == RS2_STREAM_POSE )
                                pose.emplace_back( index, stream_profiles{ p } );
                            else
                                rest.push_back( p );
                        bool const after_pose = rest.size() < _dev_to_profiles.at( index ).size();
                        if( ! rest.empty() )
                            ( after_pose || has_derived_stream( rest ) ? derived : producers ).emplace_back( index, rest );
                    };
                    if( reverse )
                        for( auto it = _dev_to_profiles.rbegin(); it != _dev_to_profiles.rend(); ++it )
                            add( it->first );
                    else
                        for( auto & kvp : _dev_to_profiles )
                            add( kvp.first );
                    bool const video_first = ! pose.empty()
                        && stereo_before_pose( _results.at( pose.front().first )->get_device() );
                    producers.insert( video_first ? producers.end() : producers.begin(), pose.begin(), pose.end() );
                    producers.insert( producers.end(), derived.begin(), derived.end() );
                    return producers;
                }

                // Sensor indices in the order of their first open
                std::vector< int > ordered_sensor_indices( bool reverse ) const
                {
                    std::vector< int > indices;
                    for( auto const & step : ordered_opens( reverse ) )
                        if( std::find( indices.begin(), indices.end(), step.first ) == indices.end() )
                            indices.push_back( step.first );
                    return indices;
                }

                // Streams the device computes from another stream it produces: object detection
                // runs on color; the D5xx mapping streams (occupancy, labeled point cloud) are built
                // from depth. When the producer is requested too, it must be streaming first.
                static bool has_derived_stream( stream_profiles const & profiles )
                {
                    for( auto const & profile : profiles )
                    {
                        switch( profile->get_stream_type() )
                        {
                        case RS2_STREAM_OBJECT_DETECTION:
                        case RS2_STREAM_OCCUPANCY:
                        case RS2_STREAM_LABELED_POINT_CLOUD:
                        case RS2_STREAM_POINT_CLOUD:
                            return true;
                        default:
                            break;
                        }
                    }
                    return false;
                }

                std::map<index_type, std::shared_ptr<stream_profile_interface>> _profiles;
                std::map<index_type, sensor_interface*> _devices;
                std::map<int, sensor_interface*> _results;
                std::map<int, stream_profiles> _dev_to_profiles;
                std::map< index_type, rs2_format > _wire_formats;
                std::vector< sensor_interface * > _opened, _started;   // for rollback when open/start fails
            };

            config() : require_all(true) {}

            void enable_streams(stream_profiles profiles)
            {
                std::map<std::tuple<int, int>, std::vector<std::shared_ptr<stream_profile_interface>>> profiles_map;

                for (auto profile : profiles)
                {
                    profiles_map[std::make_tuple(profile->get_unique_id(), profile->get_stream_index())].push_back(profile);
                }

                for (auto profs : profiles_map)
                {
                    std::sort(begin(profs.second), end(profs.second), sort_best_quality);
                    auto p = profs.second.front().get();
                    auto vp = dynamic_cast<video_stream_profile*>(p);
                    if (vp)
                    {
                        enable_stream(vp->get_stream_type(), vp->get_stream_index(), vp->get_width(), vp->get_height(), vp->get_format(), vp->get_framerate());
                        continue;
                    }
                    enable_stream(p->get_stream_type(), p->get_stream_index(), 0, 0, p->get_format(), p->get_framerate());
                }
            }

            void enable_stream(rs2_stream stream, int index, uint32_t width, uint32_t height, rs2_format format, uint32_t fps)
            {
                _requests[{stream, index}] = stream_profile{ format, stream, index, width, height, fps };
                require_all = true;
            }

            void disable_stream(rs2_stream stream)
            {
                // disable_stream doesn't change require_all because we want both
                // enable_stream(COLOR); disable_stream(COLOR);
                // and enable_all(best_quality); disable_stream(MOTION_DATA);
                // to work as expected.

                auto itr = _requests.begin();
                while( itr != _requests.end())
                {
                    if(itr->first.stream == stream)
                    {
                        _requests.erase(itr++);
                    }
                    else
                    {
                        itr++;
                    }
                }
            }

            void disable_all()
            {
                _requests.clear();
            }

            // The wire format named per stream and index (-1: any); ANY at an exact index overrides one named for -1
            void set_wire_formats( std::map< index_type, rs2_format > wire_formats )
            {
                _wire_formats = std::move( wire_formats );
            }

            void close(multistream stream)
            {
                for (auto&& sensor : stream._results)
                    sensor.second->close();
            }

         /*   template <typename... Args>
            bool can_enable_stream(device_interface* dev, rs2_stream stream, Args... args) {
                config c(*this);
                c.enable_stream(stream, args...);
                for (auto && kvp : c.map_streams(dev))
                    if (kvp.second->get_stream_type() == stream)
                        return true;
                return false;
            }*/

           bool can_enable_stream(const device_interface* dev, rs2_stream stream, int index, int width, int height, rs2_format format, int fps)
           {
               config c(*this);
               c.enable_stream(stream, index, width, height, format, fps);
               for (auto && kvp : c.map_streams(dev))

                   if (kvp.second->get_stream_type() == stream && kvp.second->get_stream_index() == index)
                       return true;

               auto it = _requests.erase({stream, index});
               return false;
           }

            multistream resolve(device_interface* dev)
            {
                 auto mapping = map_streams(dev);

                // If required, make sure we've succeeded at opening
                // all the requested streams
                if (require_all)
                {
                    std::set<index_type> all_streams;
                    for (auto && kvp : mapping)
                        all_streams.insert({ kvp.second->get_stream_type(), kvp.second->get_stream_index() });

                    for (auto && kvp : _requests)
                    {
                        auto it = std::find_if(std::begin(all_streams), std::end(all_streams), [&](const index_type& i)
                        {
                            return match_stream(kvp.first, i);
                        });
                        if (it == std::end(all_streams))
                            throw std::runtime_error("Config couldn't configure all streams");
                    }
                }

                // Unpack the data returned by assign
                std::map<int, stream_profiles> dev_to_profiles;
                std::map<index_type, std::shared_ptr<stream_profile_interface>> stream_to_profile;

                std::map<int, sensor_interface*> sensors_map;
                for(auto i = 0; i< dev->get_sensors_count(); i++)
                {
                    if (mapping.find(i) != mapping.end())
                    {
                        sensors_map[i] = &dev->get_sensor(i);
                    }
                }

                std::map< index_type, rs2_format > wire_formats;
                for (auto && kvp : mapping) {
                    dev_to_profiles[kvp.first].push_back(kvp.second);
                    index_type idx{ kvp.second->get_stream_type(), kvp.second->get_stream_index() };
                    stream_to_profile[idx] = kvp.second;
                    wire_formats[idx] = wire_format_of( kvp.second.get() );
                }

                // TODO: make sure it works
                return multistream(std::move(sensors_map), std::move(stream_to_profile), std::move(dev_to_profiles), std::move(wire_formats));
            }

        private:
            static bool sort_highest_framerate(const std::shared_ptr<stream_profile_interface> lhs, const std::shared_ptr<stream_profile_interface> rhs) {
                return lhs->get_framerate() < rhs->get_framerate();
            }

            static bool sort_largest_image(std::shared_ptr<stream_profile_interface> lhs, std::shared_ptr<stream_profile_interface> rhs) {
                if (auto a = dynamic_cast<video_stream_profile_interface*>(lhs.get()))
                    if (auto b = dynamic_cast<video_stream_profile_interface*>(rhs.get()))
                        return a->get_width()*a->get_height() > b->get_width()*b->get_height();
                return sort_highest_framerate(lhs, rhs);
            }

            static bool is_best_format(rs2_stream stream, rs2_format format)
            {
                switch (stream)
                {
                case rs2_stream::RS2_STREAM_COLOR: return format == RS2_FORMAT_RGB8;
                case rs2_stream::RS2_STREAM_DEPTH: return format == RS2_FORMAT_Z16;
                case rs2_stream::RS2_STREAM_INFRARED: return format == RS2_FORMAT_Y8;
                }
                return false;
            }

            static bool sort_best_quality(std::shared_ptr<stream_profile_interface> lhs, std::shared_ptr<stream_profile_interface> rhs) {
                if (auto a = dynamic_cast<video_stream_profile_interface*>(lhs.get()))
                {
                    if (auto b = dynamic_cast<video_stream_profile_interface*>(rhs.get()))
                    {
                        return std::make_tuple(a->get_width() == 640 && a->get_height() == 480, a->get_framerate() == 30, is_best_format(a->get_stream_type(), a->get_format()))
                            > std::make_tuple(b->get_width() == 640 && b->get_height() == 480, b->get_framerate() == 30, is_best_format(b->get_stream_type(), b->get_format()));
                    }
                }
                return sort_highest_framerate(lhs, rhs);
            }

            static void auto_complete(std::vector<stream_profile> &requests, stream_profiles candidates, const device_interface* dev)
            {
                for (auto & request : requests)
                {
                    if (!has_wildcards(request)) continue;
                    for (auto candidate : candidates)
                    {
                        if (match(candidate.get(), request) && !dev->contradicts(candidate.get(), requests))
                        {
                            request = to_request(candidate.get());
                            break;
                        }
                    }
                    if (has_wildcards(request))
                        throw std::runtime_error(std::string("Couldn't autocomplete request for subdevice"));
                }
            }

            static stream_profile to_request(stream_profile_interface* profile)
            {
                stream_profile r;
                r.fps = profile->get_framerate();
                r.stream = profile->get_stream_type();
                r.format = profile->get_format();
                r.index = profile->get_stream_index();
                if (auto vid = dynamic_cast<video_stream_profile_interface*>(profile))
                {
                    r.width = vid->get_width();
                    r.height = vid->get_height();
                }
                else
                {
                    r.width = 1;
                    r.height = 1;
                }
                return r;
            }

            // The wire format named for the profile's stream and index, else for any index of its stream
            rs2_format wire_format_of( const stream_profile_interface * p ) const
            {
                for( int index : { p->get_stream_index(), -1 } )
                {
                    auto it = _wire_formats.find( { p->get_stream_type(), index } );
                    if( it != _wire_formats.end() )
                        return it->second;
                }
                return RS2_FORMAT_ANY;
            }

            stream_profiles map_sub_device( const sensor_interface & sub, stream_profiles profiles, const device_interface * dev ) const
            {
                // A profile serves a request only if it can be converted from the wire format named for it
                profiles.erase( std::remove_if( profiles.begin(), profiles.end(), [&]( const std::shared_ptr< stream_profile_interface > & p )
                                {
                                    auto const wire = wire_format_of( p.get() );
                                    if( wire == RS2_FORMAT_ANY )
                                        return false;
                                    auto const wires = sub.get_wire_formats( *p );
                                    return std::find( wires.begin(), wires.end(), wire ) == wires.end();
                                } ),
                                profiles.end() );
                stream_profiles rv;
                std::set<index_type> satisfied_streams;
                try
                {
                    std::vector<stream_profile> targets;

                    // deal with explicit requests
                    for (auto && kvp : _requests)
                    {
                        if (satisfied_streams.count(kvp.first)) continue; // skip satisfied requests

                         // if any profile on the subdevice can supply this request, consider it satisfiable
                        auto it = std::find_if(begin(profiles), end(profiles), [&kvp](const std::shared_ptr<stream_profile_interface>& profile)
                        {
                            return match(profile.get(), kvp.second);
                        });
                        if (it != end(profiles))
                        {
                            targets.push_back(kvp.second); // store that this request is going to this subdevice
                            satisfied_streams.insert(kvp.first); // mark stream as satisfied
                        }
                    }

                    if (targets.size() > 0) // if subdevice is handling any streams
                    {
                        auto_complete(targets, profiles, dev);

                        for (auto && t : targets)
                        {
                            for (auto && p : profiles)
                            {
                                if (match(p.get(), t))
                                {
                                    rv.push_back(p);
                                    break;
                                }
                            }
                        }
                    }
                }
                catch (const std::exception & e)
                {
                    LOG_ERROR(e.what());
                }
                return rv;
            }

            std::multimap<int, std::shared_ptr<stream_profile_interface>> map_streams(const device_interface* dev) const
            {
                std::multimap<int, std::shared_ptr<stream_profile_interface>> out;

                // Algorithm assumes get_adjacent_devices always
                // returns the devices in the same order
                for (size_t i = 0; i < dev->get_sensors_count(); ++i)
                {
                    auto&& sub = dev->get_sensor(i);

                    auto default_profiles = map_sub_device(sub, sub.get_stream_profiles(profile_tag::PROFILE_TAG_SUPERSET), dev);
                    auto any_profiles = map_sub_device(sub, sub.get_stream_profiles(profile_tag::PROFILE_TAG_ANY), dev);

                    //use any streams if default streams wasn't satisfy
                    auto profiles = default_profiles.size() == any_profiles.size() ? default_profiles : any_profiles;

                    for (auto p : profiles)
                        out.emplace((int)i, p);
                }

                if(_requests.size() != out.size())
                    throw std::runtime_error(std::string("Couldn't resolve requests"));

                return out;
            }

            std::map<index_type, stream_profile> _requests;
            std::map< index_type, rs2_format > _wire_formats;
            bool require_all;
        };
    }
}
