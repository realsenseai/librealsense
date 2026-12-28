---
name: add-api
description: Add new public API to the librealsense SDK (C/C++ headers, Windows exports, Python bindings, examples) without breaking existing API. Use before adding any function, struct, enum, option or metadata field to include/librealsense2.
---

# Adding New API to librealsense

## Rules

- **Add, don't change.** Never remove or change the signature, struct layout or enum values of existing public API without explicit user approval — the C API keeps ABI compatibility within a minor version (`2.X`, which is also the library SOVERSION).
- **A break bumps the minor version.** Such a change may ship only in a new minor release (`2.X` → `2.X+1`), never in a patch release (`2.X.Y` → `2.X.Y+1`). Run `python scripts/abi-check.py` (after fetching tags): it compares HEAD with the previous release and fails on a break while `RS2_API_MINOR_VERSION` in `include/librealsense2/rs.h` still equals that release's minor. Then bump it in the same PR, reset `RS2_API_PATCH_VERSION` to 0, update `<version>` in `package.xml` to match, and state the break in the PR description. The `ABI_Check` CI job runs the same check on every PR; for an API of an unreleased camera, a maintainer can approve the break with the `api-break-approved` label instead.
- **Enums**: add new values just before the `*_COUNT` entry; never renumber existing ones.
- Add only what was asked. No summary/design files; use an example instead of a doc unless one is really needed (`doc/<feature>.md`).
- New files get the copyright header with the current year (see the `file-creation` skill).

## Checklist — new C function

1. **Declare** in the matching C header `include/librealsense2/h/rs_*.h`, with a doc comment and a trailing `rs2_error** error` parameter.
2. **Implement** in `src/rs.cpp` using the API-call wrappers, which turn exceptions into `rs2_error`:
   ```cpp
   rs2_processing_block* rs2_create_mjpeg_decoder(rs2_error** error) BEGIN_API_CALL
   {
       return new rs2_processing_block{ std::make_shared<mjpeg_converter>(RS2_FORMAT_RGB8) };
   }
   NOARGS_HANDLE_EXCEPTIONS_AND_RETURN(nullptr)
   ```
   Use `HANDLE_EXCEPTIONS_AND_RETURN(<default>, <args>...)` when the function takes arguments, and `VALIDATE_NOT_NULL` / `VALIDATE_RANGE` for inputs.
3. **Export** the symbol in `src/realsense.def` next to related functions. Windows exports only what is listed there — a missing entry builds fine but fails to link for users.
4. **C++ wrapper**: add the method/class in `include/librealsense2/hpp/rs_*.hpp`, calling the C function and `error::handle(e)`.
5. **Python**: bind it in the matching `wrappers/python/pyrs_*.cpp` (e.g. `pyrs_processing.cpp`, `pyrs_device.cpp`, `pyrs_sensor.cpp`, `pyrs_frame.cpp`) with snake_case names and a docstring.
   Name every argument (`"x"_a`), and bind methods that return a class (e.g. `as_*` downcasts) after that class's `py::class_` is registered — otherwise the generated stubs show `arg0` and raw C++ names, and the CI stubgen check (`--exit-code`) fails on the latter.
6. **Example / test**: a short C++ example in `examples/<feature>/` (with `CMakeLists.txt`) when the feature is user-facing, and/or a pytest test (see the `pytest-infra` skill).
7. **Build** the library and `pyrealsense2`, and try the new API from Python.

## Checklist — new enum value (option, metadata, stream, format...)

1. Add the value in the header before `*_COUNT` (e.g. `RS2_OPTION_*` in `rs_option.h`, `RS2_FRAME_METADATA_*` in `rs_frame.h`).
2. Add its string in `src/to-string.cpp` (`CASE( NAME )` in the matching `*_to_string` switch).
3. Implement it where it applies (e.g. the device/sensor option registration under `src/ds/...`, or the metadata parser).
   On a device that declares an Intent (`intent_device_interface`), a new stream type usually needs an entry in the Intent's `branches` table (`src/ds/d500/d500-intent.cpp`); an option needs one in `bound_controls` only if the Intent binds it. No build or test catches a missing entry: check the IDs in `src/intent/contract/rs_intent_tlv.h`, and ask the user if it isn't clear. A new ID needs `src/intent/contract/` re-exported from the Constraint Library first.
4. Update every other place that lists the same set; see `cpp-coding` → Design → Siblings.
5. **Record / playback**: a new stream, format, metadata field or option must survive `src/media/` (ROS bag writer and reader); test it per `pytest-infra` → Test Design Rules → Record / playback.
6. A **new enum type** also needs `src/core/enum-helpers.h`, its `rs2_<type>_to_string` declared, exported in `src/realsense.def`, and a Python binding in `wrappers/python/c_files.cpp`.

## Checklist — new device option

1. **Copy the closest existing option** of the same kind and register it the same way (e.g. an XU enum option: `uvc_xu_option< T >` with a value-to-label map, like `RS2_OPTION_INTER_CAM_SYNC_MODE` in `d500-device.cpp`). No custom option class or `set()` override that re-checks what `rs2_set_option` already validates against the FW range.
2. **Gate by family and capability**, not a PID list: the family set in the device's `*-private.h` (e.g. `ds::d5x5_family_pids`) plus a capability check such as `is_xu_published`.
3. **Transport differences go in registration** (e.g. `_is_mipi_device` picks the GMSL or USB value map). Backends only map generically (e.g. XU to V4L2 CID) and never include device headers or special-case one option.
4. **Don't widen a fix**: a backend change for one control (e.g. the range-request width for every XU) affects every option; if FW deviates from the protocol, fix FW.
5. **Public doc** in `rs_option.h` names the modes and when they apply, not raw transport-specific values.
6. **Live test**: a pytest that sets each value, reads it back and restores the original in teardown, run on every transport the option is registered on.

## Before Finishing

- `python scripts/abi-check.py` passes: no break, or the same PR bumps the minor version.
- Every new C function is in `src/realsense.def`.
- Library and Python bindings build; the new API was exercised.
