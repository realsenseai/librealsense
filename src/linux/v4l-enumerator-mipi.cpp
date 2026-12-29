// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "v4l-enumerator-mipi.h"

#include "v4l-enumerator.h"  // get_identifier_from_v4l_video_path()
#include "v4l-ioctl.h"
#include "v4l-mipi-logic.h"
#include "types.h"
#include <src/librealsense-exception.h>
#include <rsutils/string/from.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

namespace librealsense
{
    namespace platform
    {
        namespace v4l_enum
        {
        // True if the string looks like a kernel i2c client id — digits, one
        // '-', then hex. Kernel uses snprintf("%d-%04x", adapter, addr).
        static bool is_i2c_id_shape(const std::string& s)
        {
            auto sep = s.find('-');
            if (sep == std::string::npos || sep == 0 || sep + 1 >= s.size())
                return false;
            auto is_digit = [](char c) { return c >= '0' && c <= '9'; };
            auto is_hex   = [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
            };
            return std::all_of(s.begin(), s.begin() + sep, is_digit)
                && std::all_of(s.begin() + sep + 1, s.end(), is_hex);
        }

        // Extract the i2c client id ("<adapter>-<addr>") from a DFU chardev name.
        // The driver names its CONFIG_OF chardev "d4xx-dfu-<adapter>-<addr>";
        // the rs-enum path uses the shorter "d4xx-dfu-<index>" form for which
        // per-i2c resolution is not possible. Returns "" on any non-conforming
        // name — callers fall back accordingly.
        static std::string dfu_devname_to_i2c_id(const std::string& dfu_devname)
        {
            static const std::string prefix = "d4xx-dfu-";
            if (dfu_devname.compare(0, prefix.size(), prefix) != 0)
                return {};
            std::string rest = dfu_devname.substr(prefix.size());
            return is_i2c_id_shape(rest) ? rest : std::string{};
        }

        // Extract the owning i2c client id ("<adapter>-<addr>") from a V4L2 card string.
        // On Jetson the video node is registered by the tegra VI host, so its sysfs parent
        // is tegra-capture-vi and carries no link back to the d4xx i2c client. The card
        // string is the d4xx subdev name and does carry it, as a trailing token:
        // "vi-output, DS5 mux 9-001a". Every video node of one camera reports the same id
        // (the camera base address), which is also what the DFU chardev is named after.
        // Metadata nodes ("tegra-capture-vi-metadata-0") and non-Jetson cards have no such
        // token and yield "" - callers fall back accordingly.
        static std::string mipi_card_to_i2c_id(const std::string& card)
        {
            auto last = card.find_last_of(" \t");
            std::string token = (last == std::string::npos) ? card : card.substr(last + 1);
            return is_i2c_id_shape(token) ? token : std::string{};
        }

        // Compare two i2c client ids. The kernel formats them with "%04x", so both sides
        // are lowercase in practice, but is_i2c_id_shape() accepts either case and a
        // mismatch here is silent - it falls back to first-opened, i.e. the very bug this
        // matching exists to prevent. ASCII by construction, so no locale involved.
        static bool i2c_id_equal(const std::string& lhs, const std::string& rhs)
        {
            auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; };
            return lhs.size() == rhs.size()
                && std::equal(lhs.begin(), lhs.end(), rhs.begin(),
                              [&lower](char a, char b) { return lower(a) == lower(b); });
        }

        bool get_devname_from_mipi_dfu_path(const path_and_identifier& dfu_path, std::string& dev_name)
        {
            DIR * dev_dir = opendir("/dev");
            if (!dev_dir)
            {
                LOG_ERROR("Cannot access /dev");
                throw linux_backend_exception(rsutils::string::from() << "Cannot access /dev");
            }

            // searching for match in /dev, in means of major, minor.
            // One chardev can surface under several names: the driver node
            // ("d4xx-dfu-<adapter>-<addr>") and any rs-enum udev alias ("d4xx-dfu-<index>")
            // share a major/minor, so readdir order alone would pick between them
            // arbitrarily. Prefer the driver node: its i2c id is the only per-camera
            // identifier, and both per-camera DFU matching and D4xx/D5xx family detection
            // key off it. Fall back to whatever alias we found when no driver node exists.
            std::string alias_name;
            while (dirent * entry = readdir(dev_dir))
            {
                std::string name = entry->d_name;
                if (name.compare(0, 8, "d4xx-dfu") != 0)
                {
                    continue;
                }
                std::string dev_path = "/dev/" + name;

                struct stat st = {};
                if (stat(dev_path.c_str(), &st) < 0)
                {
                    continue;
                }
                identifier st_key {major(st.st_rdev), minor(st.st_rdev)};
                if (!(dfu_path.key == st_key))
                {
                    continue;
                }
                if (!dfu_devname_to_i2c_id(name).empty())
                {
                    dev_name = name;
                    closedir(dev_dir);
                    return true;
                }
                if (alias_name.empty())
                    alias_name = name;
            }
            closedir(dev_dir);
            if (!alias_name.empty())
            {
                dev_name = alias_name;
                return true;
            }
            return false;
        }

        std::vector<std::string> get_mipi_dfu_paths()
        {
            std::vector<std::string> dfu_paths;
            static const std::regex dfu_dev_pattern("./d4xx-dfu.");
            // Enumerate all d4xx dfu devices present on the system
            DIR * dir = opendir("/sys/class/d4xx-class");
            if(!dir)
            {
                LOG_INFO("Cannot access /sys/class/d4xx-class");
                return dfu_paths;
            }
            while (dirent * entry = readdir(dir))
            {
                std::string name = entry->d_name;
                if(name == "." || name == "..") continue;
                std::string path = "/sys/class/d4xx-class/" + name;
                std::string real_path{};
                char buff[PATH_MAX] = {0};
                if (realpath(path.c_str(), buff) != nullptr)
                {
                    real_path = std::string(buff);
                    if (real_path.find("virtual") == std::string::npos)
                        continue;
                    if (!std::regex_search(real_path, dfu_dev_pattern))
                    {
                        continue;
                    }
                    identifier key{0, 0};
                    if (!get_identifier_from_v4l_video_path(real_path, key))
                    {
                        continue;
                    }

                    path_and_identifier dfu_path {real_path, key};
                    std::string devname;
                    if (get_devname_from_mipi_dfu_path(dfu_path, devname))
                    {
                        if (devname.empty())
                        {
                            LOG_ERROR("No DEVNAME found for " + real_path);
                            continue;
                        }
                        if ( std::find(dfu_paths.begin(), dfu_paths.end(), devname) == dfu_paths.end() )
                        {
                            dfu_paths.push_back(devname);
                        }
                    }
                    else
                    {
                        continue;
                    }
                }
            }
            closedir(dir);
            return dfu_paths;
        }

        // Read the DT `compatible` of a DFU chardev's owning i2c client via
        // /sys/bus/i2c/devices/<adapter>-<addr>/of_node/compatible. Returns
        // true when any entry equals "realsense,d5xx". `compatible` is a
        // concatenation of NUL-terminated strings, so we walk tokens rather
        // than substring-search (avoids matching "realsense,d5xxfoo").
        // Returns false for rs-enum-style short chardev names that cannot be
        // resolved to an i2c address.
        static bool mipi_dfu_devname_is_d5xx(const std::string& dfu_devname)
        {
            std::string i2c_id = dfu_devname_to_i2c_id(dfu_devname);
            if (i2c_id.empty())
            {
                LOG_DEBUG("MIPI DFU family detection: cannot parse i2c id from "
                          << dfu_devname << ", defaulting to D4xx");
                return false;
            }
            std::string compat_path = "/sys/bus/i2c/devices/" + i2c_id + "/of_node/compatible";
            std::ifstream compat_in(compat_path, std::ios::binary);
            if (!compat_in)
            {
                LOG_DEBUG("MIPI DFU family detection: cannot open " << compat_path
                          << ", defaulting to D4xx");
                return false;
            }
            std::string compat((std::istreambuf_iterator<char>(compat_in)), std::istreambuf_iterator<char>());
            static const std::string target = "realsense,d5xx";
            for (size_t pos = 0; pos < compat.size(); )
            {
                size_t end = compat.find('\0', pos);
                if (end == std::string::npos)
                    end = compat.size();
                if (compat.compare(pos, end - pos, target) == 0)
                    return true;
                pos = end + 1;
            }
            return false;
        }

        void foreach_mipi_device(
                std::function<void(const mipi_device_info&,
                                   const std::string&)> action)
        {
            typedef std::pair<mipi_device_info,std::string> node_info;
            std::vector<node_info> mipi_devices;

            std::vector<std::string> mipi_dfu_paths = get_mipi_dfu_paths();
            for(auto it = mipi_dfu_paths.begin(); mipi_dfu_paths.size() && it != mipi_dfu_paths.end(); ++it)
            {
                auto mipi_dfu_path = "/dev/" + *it;
                std::string dfu_ver;
                for (int retry = 10; retry; retry--) {
                    std::ifstream fw_path_in_device(mipi_dfu_path);
                    std::getline(fw_path_in_device, dfu_ver);
                    // a read error means no live camera behind the node, retrying only adds delay
                    if (dfu_ver.size() || fw_path_in_device.bad()) {
                        fw_path_in_device.close();
                        break;
                    }
                    fw_path_in_device.close();
                }
                // look for "recovery" string, if no - skip.
                if (dfu_ver.find("recovery") == std::string::npos)
                    continue;
                mipi_device_info info{};
                // The DFU chardev read format is identical for D4xx and D5xx in recovery
                // ("DFU info: recovery: <serial>"); derive the family from the DT compatible.
                const bool is_d5xx = mipi_dfu_devname_is_d5xx(*it);
                info.pid = is_d5xx ? 0xbbdd : 0xbbcd;   // D500_MIPI_RECOVERY_PID / RS400_MIPI_RECOVERY_PID
                info.vid = is_d5xx ? 0x38e5 : 0x8086;   // VID_REALSENSE_CAMERA (D5xx) / VID_INTEL_CAMERA (D4xx)
                info.id = *it;
                info.device_path = mipi_dfu_path;
                info.unique_id = *it;
                info.dfu_device_path = mipi_dfu_path;
                // The expected string is  "DFU info:  recovery:  209443110028"
                std::string delimiter = ":";
                dfu_ver.erase(0, dfu_ver.find(delimiter) + delimiter.length());
                dfu_ver.erase(0, dfu_ver.find(delimiter) + delimiter.length());
                // Trim leading whitespace
                dfu_ver.erase(0, dfu_ver.find_first_not_of(' '));
                info.serial_number = dfu_ver;
                mipi_devices.emplace_back(info, *it);
            }
            try
            {
                // Dispatch registration for enumerated MIPI Recovery devices
                for (auto&& dev : mipi_devices)
                    action(dev.first, dev.second);
            }
            catch(const std::exception & e)
            {
                LOG_ERROR("Registration of MIPI recovery device failed: " << e.what());
            }
        }

        uvc_device_info get_info_from_mipi_device_path(const std::string& video_path, const std::string& name,
                                                                       camera_identifier_v4l_mipi& mipi_id,
                                                                       const std::string& fallback_dfu_path)
        {
            auto dev_name = "/dev/" + name;

            std::string bus_info, card;
            v4l_mipi_logic::get_device_info(dev_name, bus_info, card);

            // Resolve PID/VID from the depth node; sibling color/IR/IMU nodes inherit it via mipi_id
            try
            {
                if (v4l_mipi_logic::is_device_depth_node(dev_name))
                    mipi_id.resolve(dev_name);
            }
            catch(const std::exception & e)
            {
                LOG_WARNING("MIPI device product id detection issue, device will be skipped: " << e.what());
                mipi_id.reset();
            }
            if (!mipi_id.get_pid()) // not identified (e.g. stale node), skip the slow DFU probing
                return {};

            uint16_t mi{};
            int cam_id{};
            v4l_mipi_logic::derive_mi_and_cam_id(v4l_mipi_logic::parse_video_index(name), mi, cam_id);

            uvc_device_info info{};
            info.pid = mipi_id.get_pid();
            info.vid = mipi_id.get_vid();
            info.mi = mi;
            info.id = dev_name;
            info.device_path = video_path;
            // unique id for MIPI: This will assign sensor set for each camera. It cannot be generated as in usb,
            // because the params busnum, devpath and devnum are not available via mipi.
            // Assign unique id for mipi by appending camera id to bus_info (bus_info is same for each mipi port)
            // Note - jetson can use only bus_info, as card is different for each sensor and metadata node.
            info.unique_id = bus_info + "-" + std::to_string(cam_id);

            // Get DFU node for MIPI camera.
            // Prefer the chardev owned by this camera's i2c client: on a multi-camera GMSL
            // rig every camera exposes its own /dev/d4xx-dfu-<adapter>-<addr>, so taking
            // whichever one opens first would initiate DFU against the wrong camera.
            auto can_open = [](const std::string& path)
            {
                int vfd = open(path.c_str(), O_RDONLY | O_NONBLOCK);
                if (vfd < 0)
                    return false;
                ::close(vfd);
                return true;
            };
            const std::string cam_i2c_id = mipi_card_to_i2c_id(card);
            std::string first_available_dfu;
            unsigned openable_dfu_count = 0;
            bool dfu_has_i2c_id = false;
            // No i2c id (metadata nodes): take the camera's own rs-enum chardev and don't probe the others
            if (cam_i2c_id.empty() && !fallback_dfu_path.empty() && can_open(fallback_dfu_path))
                info.dfu_device_path = fallback_dfu_path;
            const auto dfu_paths = info.dfu_device_path.empty() ? get_mipi_dfu_paths() : std::vector< std::string >{};
            // The camera is identifiable: with several chardevs, never use one whose i2c id is another camera's
            const bool own_dfu_only = !cam_i2c_id.empty() && dfu_paths.size() > 1;
            for (const auto& dfu_device_path : dfu_paths)
            {
                const std::string dfu_i2c_id = dfu_devname_to_i2c_id(dfu_device_path);
                dfu_has_i2c_id |= !dfu_i2c_id.empty();
                // Another camera's chardev is never used here (see the fallback below); don't open it:
                // closing one whose camera does not answer blocks ~0.4s in the driver
                if (own_dfu_only && !dfu_i2c_id.empty() && !i2c_id_equal(dfu_i2c_id, cam_i2c_id))
                    continue;
                auto mipi_dfu_chardev = "/dev/" + dfu_device_path;
                if (!can_open(mipi_dfu_chardev))
                    continue;
                ++openable_dfu_count;
                if (!cam_i2c_id.empty() && i2c_id_equal(dfu_i2c_id, cam_i2c_id))
                {
                    // Use legacy DFU device node used in firmware_update_manager
                    info.dfu_device_path = mipi_dfu_chardev;
                    LOG_DEBUG("MIPI DFU: matched " << mipi_dfu_chardev << " to camera "
                              << dev_name << " by i2c id " << cam_i2c_id);
                    break;
                }
                if (first_available_dfu.empty())
                    first_available_dfu = mipi_dfu_chardev;
            }
            if (info.dfu_device_path.empty())
            {
                if (own_dfu_only && dfu_has_i2c_id)
                {
                    // The camera is identifiable and so are the chardevs, so a fallback could only
                    // pick another camera's chardev - leave DFU unavailable instead.
                    // With a single chardev it can't be the wrong camera, so that case takes the fallback.
                    LOG_WARNING("MIPI DFU: no openable chardev owned by i2c id " << cam_i2c_id
                                << " for camera " << dev_name << ", DFU not available for it");
                }
                else if (!cam_i2c_id.empty() && !fallback_dfu_path.empty() && can_open(fallback_dfu_path))
                {
                    // Without an i2c id it was already tried above
                    info.dfu_device_path = fallback_dfu_path;
                }
                else if (!first_available_dfu.empty())
                {
                    // Ids cannot be derived (single-camera rigs, short-form chardev names, non-Jetson cards)
                    if (openable_dfu_count > 1)
                        LOG_DEBUG("Cannot match a DFU chardev to MIPI camera " << dev_name
                                  << " (card \"" << card << "\"), using first available " << first_available_dfu);
                    info.dfu_device_path = first_available_dfu;
                }
            }
            info.usb_conn_spec = usb_undefined;
            info.is_mipi = true;
            info.uvc_capabilities = get_dev_capabilities(dev_name).device_caps;

            return info;
        }

        std::vector<node_info> get_mipi_rs_enum_nodes()
        {
            std::vector<node_info> mipi_rs_enum_nodes;

            // Enumerate mipi nodes by links with usage of rs-enum script
            std::vector<std::string> video_sensors = {"depth", "color", "ir", "imu"};
            const int MAX_V4L2_DEVICES = 8; // assume maximum 8 mipi devices

            // Carries a camera's PID/VID from its depth node to its sibling nodes
            camera_identifier_v4l_mipi mipi_id;
            for (int i = 0; i < MAX_V4L2_DEVICES; i++)
            {
                mipi_id.reset(); // reset per camera; depth node sets it, siblings inherit
                for (const auto& vs : video_sensors)
                {
                    int vfd = -1;
                    std::string device_path = v4l_mipi_logic::rs_enum_video_node_name(vs, i, false);
                    std::string device_md_path = v4l_mipi_logic::rs_enum_video_node_name(vs, i, true);
                    std::string video_path = "/dev/" + device_path;
                    std::string video_md_path = "/dev/" + device_md_path;
                    std::string dfu_device_path = v4l_mipi_logic::rs_enum_dfu_node_path(i);
                    uvc_device_info info{};

                    // Get Video node
                    // Check if file on video_path is exists
                    vfd = open(video_path.c_str(), O_RDONLY | O_NONBLOCK);

                    if (vfd < 0) // file does not exists, continue to the next one
                        continue;
                    else
                        ::close(vfd); // file exists, close file and continue to assign it
                    try
                    {
                        info = get_info_from_mipi_device_path(video_path, device_path, mipi_id, dfu_device_path);
                    }
                    catch(const std::exception & e)
                    {
                        LOG_WARNING("MIPI video device issue: " << e.what());
                        continue;
                    }
                    if (!info.pid) // camera could not be identified, e.g. stale node
                        continue;

                    info.mi = vs.compare("imu") ? 0 : 4;
                    info.unique_id += "-" + std::to_string(i);
                    info.uvc_capabilities &= ~(V4L2_CAP_META_CAPTURE); // clean caps
                    mipi_rs_enum_nodes.emplace_back(info, video_path);

                    // Get metadata node
                    // Check if file on video_md_path is exists
                    vfd = open(video_md_path.c_str(), O_RDONLY | O_NONBLOCK);

                    if (vfd < 0) // file does not exists, continue to the next one
                        continue;
                    else
                        ::close(vfd); // file exists, close file and continue to assign it

                    try
                    {
                        info = get_info_from_mipi_device_path(video_md_path, device_md_path, mipi_id, dfu_device_path);
                    }
                    catch(const std::exception & e)
                    {
                        LOG_WARNING("MIPI video metadata device issue: " << e.what());
                        continue;
                    }
                    info.mi = 3;
                    info.unique_id += "-" + std::to_string(i);
                    mipi_rs_enum_nodes.emplace_back(info, video_md_path);
                }
            }
            return mipi_rs_enum_nodes;
        }
        }  // namespace v4l_enum
    }  // namespace platform
}  // namespace librealsense
