// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2018 RealSense, Inc. All Rights Reserved
// Enhancing the input video frame by filling missing data.
#pragma once

#include <rsutils/string/from.h>

#include <vector>

namespace librealsense
{
    enum holes_filling_types : uint8_t
    {
        hf_fill_from_left,
        hf_farest_from_around,
        hf_nearest_from_around,
        hf_farest_from_around_bounded,
        hf_max_value
    };

    class hole_filling_filter : public depth_processing_block
    {
    public:
        hole_filling_filter();

    protected:
        void update_configuration(const rs2::frame& f);
        rs2::frame process_frame(const rs2::frame_source& source, const rs2::frame& f) override;

        rs2::frame prepare_target_frame(const rs2::frame& f, const rs2::frame_source& source);

        template<typename T>
        void apply_hole_filling(void * image_data)
        {
            bool fp = (std::is_floating_point<T>::value);
            T* data = reinterpret_cast<T*>(image_data);

            // Select and apply the appropriate hole filling method
            switch (_hole_filling_mode)
            {
            case hf_fill_from_left:
                holes_fill_left(data, _width, _height, _stride);
                break;
            case hf_farest_from_around:
                holes_fill_farest(data, _width, _height, _stride);
                break;
            case hf_nearest_from_around:
                holes_fill_nearest(data, _width, _height, _stride);
                break;
            case hf_farest_from_around_bounded:
                holes_fill_farest_bounded(data, _width, _height, _stride);
                break;
            default:
                throw invalid_value_exception( rsutils::string::from() << "Unsupported hole filling mode: "
                                                                       << _hole_filling_mode << " is out of range." );
            }
        }

        // Implementations of the hole-filling methods
        template<typename T>
        inline void holes_fill_left(T* image_data, size_t width, size_t height, size_t stride)
        {
            std::function<bool(T*)> fp_oper = [](T* ptr) { return !*((int *)ptr); };
            std::function<bool(T*)> uint_oper = [](T* ptr) { return !(*ptr); };
            auto empty = (std::is_floating_point<T>::value) ? fp_oper : uint_oper;

            T* p = image_data;

            for (size_t j = 0; j < height; ++j)
            {
                ++p;
                for (size_t i = 1; i < width; ++i)
                {
                    if (empty(p))
                        *p = *(p - 1);
                    ++p;
                }
            }
        }

        template<typename T>
        inline void holes_fill_farest(T* image_data, size_t width, size_t height, size_t stride)
        {
            std::function<bool(T*)> fp_oper = [](T* ptr) { return !*((int *)ptr); };
            std::function<bool(T*)> uint_oper = [](T* ptr) { return !(*ptr); };
            auto empty = (std::is_floating_point<T>::value) ? fp_oper : uint_oper;

            T tmp = 0;
            T * p = image_data + width;
            T * q = nullptr;
            for (int j = 1; j < height - 1; ++j)
            {
                ++p;
                for (size_t i = 1; i < width; ++i)
                {
                    if (empty(p))
                    {
                        tmp = *(p - width);

                        q = p - width - 1;
                        if (*q > tmp)
                            tmp = *q;

                        q = p - 1;
                        if (*q > tmp)
                            tmp = *q;

                        q = p + width - 1;
                        if (*q > tmp)
                            tmp = *q;

                        q = p + width;
                        if (*q > tmp)
                            tmp = *q;

                        *p = tmp;
                    }

                    p++;
                }
            }
        }

        template<typename T>
        inline void holes_fill_nearest(T* image_data, size_t width, size_t height, size_t stride)
        {
            std::function<bool(T*)> fp_oper = [](T* ptr) { return !*((int *)ptr); };
            std::function<bool(T*)> uint_oper = [](T* ptr) { return !(*ptr); };
            auto empty = (std::is_floating_point<T>::value) ? fp_oper : uint_oper;

            T tmp = 0;
            T * p = image_data + width;
            T * q = nullptr;
            for (int j = 1; j < height - 1; ++j)
            {
                ++p;
                for (size_t i = 1; i < width; ++i)
                {
                    if (empty(p))
                    {
                        tmp = *(p - width);

                        q = p - width - 1;
                        if (!empty(q) && (*q < tmp))
                            tmp = *q;

                        q = p - 1;
                        if (!empty(q) && (*q < tmp))
                            tmp = *q;

                        q = p + width - 1;
                        if (!empty(q) && (*q < tmp))
                            tmp = *q;

                        q = p + width;
                        if (!empty(q) && (*q < tmp))
                            tmp = *q;

                        *p = tmp;
                    }

                    p++;
                }
            }
        }

        // Bounded farest-from-around: like hf_farest_from_around, but a fill may
        // spread at most MAX_SPREAD_PIXELS from a measured pixel, and measured
        // pixels before the first run of MIN_SOURCE_RUN_PIXELS consecutive valid
        // pixels in their row are kept but never used as a fill source (they are
        // typically left-edge noise where the other imager has no view). The
        // constants were tuned at 1280x720 and do not scale with resolution.
        // Filled values are estimates, not measurements: in laser ground-truth
        // testing about 1 in 5 filled pixels was still off by more than 20%.
        template<typename T>
        inline void holes_fill_farest_bounded(T* image_data, size_t width, size_t height, size_t stride)
        {
            const int MAX_SPREAD_PIXELS = 16;
            const size_t MIN_SOURCE_RUN_PIXELS = 16;

            if (!width || !height)
                return;

            const size_t count = width * height;
            std::vector<char> is_source(count, 0);
            std::vector<char> is_filled(count, 0);
            std::vector<int> distance(count, -1);
            std::vector<std::vector<size_t>> by_distance(MAX_SPREAD_PIXELS + 1);

            for (size_t j = 0; j < height; ++j)
            {
                size_t run = 0;
                size_t eligible_from = width;
                for (size_t i = 0; i < width; ++i)
                {
                    run = (image_data[j * width + i] > T(0)) ? run + 1 : 0;
                    if (run >= MIN_SOURCE_RUN_PIXELS)
                    {
                        eligible_from = i + 1 - MIN_SOURCE_RUN_PIXELS;
                        break;
                    }
                }
                for (size_t i = eligible_from; i < width; ++i)
                {
                    if (image_data[j * width + i] > T(0))
                    {
                        is_source[j * width + i] = 1;
                        distance[j * width + i] = 0;
                        by_distance[0].push_back(j * width + i);
                    }
                }
            }

            // Chebyshev distance from the nearest source pixel, capped at the spread limit
            for (int d = 0; d < MAX_SPREAD_PIXELS; ++d)
            {
                for (size_t idx : by_distance[d])
                {
                    const size_t x = idx % width;
                    const size_t y = idx / width;
                    for (int dy = -1; dy <= 1; ++dy)
                    {
                        for (int dx = -1; dx <= 1; ++dx)
                        {
                            const long nx = static_cast<long>(x) + dx;
                            const long ny = static_cast<long>(y) + dy;
                            if (nx < 0 || ny < 0 || nx >= static_cast<long>(width) || ny >= static_cast<long>(height))
                                continue;
                            const size_t nidx = static_cast<size_t>(ny) * width + static_cast<size_t>(nx);
                            if (distance[nidx] < 0)
                            {
                                distance[nidx] = d + 1;
                                by_distance[d + 1].push_back(nidx);
                            }
                        }
                    }
                }
            }

            // Fill in order of increasing distance so a filled pixel can only
            // propagate a value that came from a source within the spread limit.
            // Farthest wins: the largest depth, or the smallest disparity.
            const bool disparity = std::is_floating_point<T>::value;
            for (int d = 1; d <= MAX_SPREAD_PIXELS; ++d)
            {
                for (size_t idx : by_distance[d])
                {
                    if (image_data[idx] != T(0))
                        continue;
                    const size_t x = idx % width;
                    const size_t y = idx / width;
                    T best = T(0);
                    for (int dy = -1; dy <= 1; ++dy)
                    {
                        for (int dx = -1; dx <= 1; ++dx)
                        {
                            const long nx = static_cast<long>(x) + dx;
                            const long ny = static_cast<long>(y) + dy;
                            if (nx < 0 || ny < 0 || nx >= static_cast<long>(width) || ny >= static_cast<long>(height))
                                continue;
                            const size_t nidx = static_cast<size_t>(ny) * width + static_cast<size_t>(nx);
                            if (distance[nidx] < 0 || distance[nidx] >= d || (!is_source[nidx] && !is_filled[nidx]))
                                continue;
                            const T candidate = image_data[nidx];
                            if (candidate > T(0) && (best == T(0) || (disparity ? candidate < best : candidate > best)))
                                best = candidate;
                        }
                    }
                    if (best != T(0))
                    {
                        image_data[idx] = best;
                        is_filled[idx] = 1;
                    }
                }
            }
        }

    private:

        size_t                  _width, _height, _stride;
        size_t                  _bpp;
        rs2_extension           _extension_type;            // Strictly Depth/Disparity
        size_t                  _current_frm_size_pixels;
        rs2::stream_profile     _source_stream_profile;
        rs2::stream_profile     _target_stream_profile;
        uint8_t                 _hole_filling_mode;
    };
    MAP_EXTENSION(RS2_EXTENSION_HOLE_FILLING_FILTER, librealsense::hole_filling_filter);
}
