// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2018 RealSense, Inc. All Rights Reserved
// Enhancing the input video frame by filling missing data.
#pragma once

#include <rsutils/string/from.h>

#include <algorithm>
#include <array>
#include <cstdint>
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

        // Bounded farest-from-around (combined rule): a measured pixel is
        // only a fill source if at least MIN_SOURCE_DENSITY_PERCENT of the
        // SOURCE_DENSITY_WINDOW_PIXELS square window around it (clipped at
        // the image borders, computed from the original input) has valid
        // depth, so a noise patch in an otherwise empty area cannot seed a
        // fill; measured pixels that fail this keep their value but count
        // as invalid below and are never used as a source. Each row's start
        // is the first pixel of its first run of MIN_SOURCE_RUN_PIXELS
        // consecutive source pixels; measured pixels before the start are
        // kept but never used as a fill source (typically left-edge noise
        // where the other imager has no view). At and after the start, holes are filled in a
        // single top-to-bottom, left-to-right pass from the same five
        // neighbors as modes 1 and 2 (top-left, top, left, bottom-left,
        // bottom), farthest wins: a measured source has distance 0, a filled
        // pixel gets its chosen neighbor's distance + 1, and only neighbors
        // with distance below MAX_SPREAD_PIXELS can be used, so a fill spreads
        // at most MAX_SPREAD_PIXELS from a measured pixel. Holes still left
        // of their row's start are then filled from all eight directions,
        // computed from the original input (not from the pass above), within
        // the same spread limit; a row with no such run is filled this way
        // across its whole width. The left-edge rule is based on valid
        // pixels, not on camera geometry, and was tuned on a D415 at
        // 1280x720; the constants do not scale with resolution, so on other
        // cameras it may skip some good depth, and after decimation the
        // limits cover a larger part of the image. Some smearing near depth
        // edges remains, and this mode should not be combined with the
        // spatial filter's hole filling, because the two spread limits add
        // up. Filled values are estimates, not measurements, and can differ
        // significantly from the true depth.
        template<typename T>
        inline void holes_fill_farest_bounded(T* image_data, size_t width, size_t height, size_t stride)
        {
            const int MAX_SPREAD_PIXELS = 16;
            const size_t MIN_SOURCE_RUN_PIXELS = 16;
            const int SOURCE_DENSITY_WINDOW_PIXELS = 41;
            const int MIN_SOURCE_DENSITY_PERCENT = 40;

            if (!width || !height)
                return;

            const size_t count = width * height;
            const bool disparity = std::is_floating_point<T>::value;

            // Scratch buffers are members, reused across frames, so steady-state
            // frames do not allocate. Source eligibility is computed from the
            // original input, before anything is filled: column_sums[i] is the
            // valid count of column i over the current row's density window, and
            // the difference of two prefix sums gives each pixel's window count.
            // _bounded_distance is set to 0 for a source and -1 otherwise.
            // The loops are kept simple so that the compiler can vectorize them.
            const size_t radius = SOURCE_DENSITY_WINDOW_PIXELS / 2;
            _bounded_column_sums.assign(width, 0);
            _bounded_prefix.assign(width + 2 * radius + 2, 0);
            _bounded_need.resize(width);
            _bounded_distance.resize(count);
            _bounded_row_start.assign(height, width);
            uint16_t* column_sums = _bounded_column_sums.data();
            uint16_t* prefix = _bounded_prefix.data();
            uint16_t* need = _bounded_need.data();
            for (size_t j = 0; j < std::min(height, radius); ++j)
            {
                const T* row = image_data + j * width;
                for (size_t i = 0; i < width; ++i)
                    column_sums[i] = uint16_t(column_sums[i] + (row[i] > T(0) ? 1 : 0));
            }
            size_t max_start = 0;
            int last_window_height = 0;
            for (size_t j = 0; j < height; ++j)
            {
                if (j + radius < height)
                {
                    const T* entering = image_data + (j + radius) * width;
                    for (size_t i = 0; i < width; ++i)
                        column_sums[i] = uint16_t(column_sums[i] + (entering[i] > T(0) ? 1 : 0));
                }
                if (j > radius)
                {
                    const T* leaving = image_data + (j - radius - 1) * width;
                    for (size_t i = 0; i < width; ++i)
                        column_sums[i] = uint16_t(column_sums[i] - (leaving[i] > T(0) ? 1 : 0));
                }
                const int window_height = int(std::min(height, j + radius + 1) - (j > radius ? j - radius : 0));
                if (window_height != last_window_height)
                {
                    last_window_height = window_height;
                    for (size_t i = 0; i < width; ++i)
                    {
                        const int w = int(std::min(width, i + radius + 1) - (i > radius ? i - radius : 0));
                        // Rounded up, so exactly MIN_SOURCE_DENSITY_PERCENT still qualifies.
                        need[i] = uint16_t((w * window_height * MIN_SOURCE_DENSITY_PERCENT + 99) / 100);
                    }
                }
                // prefix[k + radius + 1] is the sum of columns 0..k, padded on both
                // sides. It may wrap, but the difference of two entries is exact.
                uint16_t total = 0;
                for (size_t i = 0; i < width; ++i)
                {
                    total = uint16_t(total + column_sums[i]);
                    prefix[i + radius + 1] = total;
                }
                for (size_t i = 0; i <= radius; ++i)
                    prefix[width + radius + 1 + i] = total;
                const T* row = image_data + j * width;
                int16_t* distance_row = _bounded_distance.data() + j * width;
                const uint16_t* right = prefix + 2 * radius + 1;
                for (size_t i = 0; i < width; ++i)
                {
                    const uint16_t valid = uint16_t(right[i] - prefix[i]);
                    distance_row[i] = int16_t(((row[i] > T(0)) & (valid >= need[i])) - 1);
                }
                size_t run = 0, start = width;
                for (size_t i = 0; i < width; ++i)
                {
                    run = distance_row[i] == 0 ? run + 1 : 0;
                    if (run >= MIN_SOURCE_RUN_PIXELS)
                    {
                        start = i + 1 - MIN_SOURCE_RUN_PIXELS;
                        break;
                    }
                }
                _bounded_row_start[j] = start;
                max_start = std::max(max_start, start);
            }

            // Farthest wins: the largest depth, or the smallest disparity.
            // On a tie the nearer source wins, leaving more spread budget.
            auto consider = [&](T candidate, int candidate_distance, T& best, int& best_distance)
            {
                if (candidate <= T(0) || candidate_distance >= MAX_SPREAD_PIXELS)
                    return;
                if (best == T(0) || (disparity ? candidate < best : candidate > best)
                    || (candidate == best && candidate_distance < best_distance))
                {
                    best = candidate;
                    best_distance = candidate_distance;
                }
            };

            // Single top-to-bottom, left-to-right pass at/after each row's
            // start. Distance is -1 for ineligible/unfilled, 0 for a measured
            // source, and the chosen neighbor's distance + 1 for a fill.
            for (size_t j = 0; j < height; ++j)
            {
                const size_t start = _bounded_row_start[j];
                T* row = image_data + j * width;
                int16_t* distance_row = _bounded_distance.data() + j * width;
                // Pixels left of the start are not used by this pass.
                std::fill(distance_row, distance_row + start, int16_t(-1));
                for (size_t i = start; i < width; ++i)
                {
                    if (row[i] > T(0))
                        continue;  // Measured: keep the value; distance is already set.
                    T best = T(0);
                    int best_distance = MAX_SPREAD_PIXELS;
                    if (j > 0)
                    {
                        const T* above = row - width;
                        const int16_t* distance_above = distance_row - width;
                        if (i > 0 && distance_above[i - 1] >= 0)
                            consider(above[i - 1], distance_above[i - 1], best, best_distance);
                        if (distance_above[i] >= 0)
                            consider(above[i], distance_above[i], best, best_distance);
                    }
                    if (i > 0 && distance_row[i - 1] >= 0)
                        consider(row[i - 1], distance_row[i - 1], best, best_distance);
                    if (j + 1 < height)
                    {
                        // The row below is not processed yet: its source
                        // pixels at/after its own start have distance 0.
                        const T* below = row + width;
                        const size_t below_start = _bounded_row_start[j + 1];
                        const int16_t* distance_below = distance_row + width;
                        if (i > 0 && i - 1 >= below_start && distance_below[i - 1] == 0)
                            consider(below[i - 1], 0, best, best_distance);
                        if (i >= below_start && distance_below[i] == 0)
                            consider(below[i], 0, best, best_distance);
                    }
                    if (best != T(0))
                    {
                        row[i] = best;
                        distance_row[i] = int16_t(best_distance + 1);
                    }
                }
            }

            if (!max_start)
                return;  // No left-edge area in any row.

            // Eight-direction fill of the holes left of each row's start,
            // from the original input: the pass above only wrote at/after
            // each row's start, and only measured sources (left distance 0)
            // or pixels filled here are used as neighbors, never pass fills.
            // Sources at column >= max_start + MAX_SPREAD_PIXELS cannot reach
            // a left-edge hole, so the search stays in those columns.
            const size_t region = std::min(width, max_start + MAX_SPREAD_PIXELS);
            if (_bounded_left_distance.size() != count)
            {
                _bounded_left_distance.assign(count, int16_t(-1));
                _bounded_left_filled.assign(count, char(0));
            }
            const int16_t beyond_spread = int16_t(MAX_SPREAD_PIXELS + 1);
            for (size_t j = 0; j < height; ++j)
            {
                int16_t* distance_row = _bounded_left_distance.data() + j * width;
                std::fill(distance_row, distance_row + region, beyond_spread);
                std::fill(_bounded_left_filled.data() + j * width,
                          _bounded_left_filled.data() + j * width + region, char(0));
                for (size_t i = _bounded_row_start[j]; i < region; ++i)
                    // Measured sources only: the pass above marked them 0,
                    // while its own fills are > 0 and must not seed this
                    // fill, which is computed from the original input.
                    if (_bounded_distance[j * width + i] == 0)
                        distance_row[i] = 0;
            }
            // Chebyshev distance from the nearest source, capped just past
            // the spread limit, by a forward/backward chamfer pass over the
            // region columns only.
            auto relax = [&](size_t idx, size_t neighbor)
            {
                const int candidate = _bounded_left_distance[neighbor] + 1;
                if (candidate < _bounded_left_distance[idx])
                    _bounded_left_distance[idx] = int16_t(std::min(candidate, int(beyond_spread)));
            };
            for (size_t j = 0; j < height; ++j)
            {
                for (size_t i = 0; i < region; ++i)
                {
                    const size_t idx = j * width + i;
                    if (!_bounded_left_distance[idx])
                        continue;
                    if (j > 0)
                    {
                        if (i > 0)
                            relax(idx, idx - width - 1);
                        relax(idx, idx - width);
                        if (i + 1 < region)
                            relax(idx, idx - width + 1);
                    }
                    if (i > 0)
                        relax(idx, idx - 1);
                }
            }
            for (size_t j = height; j-- > 0;)
            {
                for (size_t i = region; i-- > 0;)
                {
                    const size_t idx = j * width + i;
                    if (!_bounded_left_distance[idx])
                        continue;
                    if (j + 1 < height)
                    {
                        if (i + 1 < region)
                            relax(idx, idx + width + 1);
                        relax(idx, idx + width);
                        if (i > 0)
                            relax(idx, idx + width - 1);
                    }
                    if (i + 1 < region)
                        relax(idx, idx + 1);
                }
            }
            // Fill left-edge holes in order of increasing distance so a
            // filled pixel only propagates a value from a source within the
            // spread limit.
            for (auto& bucket : _bounded_buckets)
                bucket.clear();
            for (size_t j = 0; j < height; ++j)
            {
                const size_t start = _bounded_row_start[j];
                for (size_t i = 0; i < start && i < region; ++i)
                {
                    const size_t idx = j * width + i;
                    const int d = _bounded_left_distance[idx];
                    if (image_data[idx] == T(0) && d > 0 && d <= MAX_SPREAD_PIXELS)
                        _bounded_buckets[d].push_back(idx);
                }
            }
            for (int d = 1; d <= MAX_SPREAD_PIXELS; ++d)
            {
                for (size_t idx : _bounded_buckets[d])
                {
                    const size_t x = idx % width;
                    const size_t y = idx / width;
                    T best = T(0);
                    int best_distance = MAX_SPREAD_PIXELS;
                    for (int dy = -1; dy <= 1; ++dy)
                    {
                        const long ny = static_cast<long>(y) + dy;
                        if (ny < 0 || ny >= static_cast<long>(height))
                            continue;
                        for (int dx = -1; dx <= 1; ++dx)
                        {
                            const long nx = static_cast<long>(x) + dx;
                            if (nx < 0 || nx >= static_cast<long>(width))
                                continue;
                            const size_t nidx = static_cast<size_t>(ny) * width + static_cast<size_t>(nx);
                            const int nd = _bounded_left_distance[nidx];
                            if (nd == 0 || (_bounded_left_filled[nidx] && nd < d))
                                consider(image_data[nidx], nd, best, best_distance);
                        }
                    }
                    if (best != T(0))
                    {
                        image_data[idx] = best;
                        _bounded_left_filled[idx] = 1;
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
        // Scratch buffers for the bounded mode, reused across frames.
        std::vector<uint16_t>   _bounded_column_sums;
        std::vector<uint16_t>   _bounded_prefix;
        std::vector<uint16_t>   _bounded_need;
        std::vector<size_t>     _bounded_row_start;
        std::vector<int16_t>     _bounded_distance;
        std::vector<int16_t>     _bounded_left_distance;
        std::vector<char>       _bounded_left_filled;
        std::array<std::vector<size_t>, 17> _bounded_buckets;  // left-edge holes by distance 1..16
    };
    MAP_EXTENSION(RS2_EXTENSION_HOLE_FILLING_FILTER, librealsense::hole_filling_filter);
}
