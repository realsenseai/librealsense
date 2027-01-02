---
name: cpp-coding
description: C++ coding standards for librealsense - language standard, naming, RAII, error handling, comments. Use before adding or modifying any C++ code.
---

# C++ Coding Standards & Practices Skill

Use this protocol to ensure all C++ code modifications align with the project's engineering standards.

## Protocol

### 1. Enforce Language Standard
*   **Standard**: The core library must compile with **C++14** compatibility (`cxx_std_14` — see `CMake/lrs_macros.cmake`). The public interface requires **C++11** (`cxx_std_11`). Examples and wrappers generally use **C++11**
*   **Safety**: Prefer strict Types over `auto` (unless type is obvious or iterator).
*   **No Macros**: Avoid C-style macros unless absolutely necessary.

### 2. Applied Naming Conventions
*   **General**: `snake_case` for variables, functions, classes and namespaces (e.g. `uvc_device`, `get_device_count()`).
*   **Files**: kebab-case (e.g. `backend-v4l2.h`, `device-model.cpp`).
*   **Constants**: `UPPER_CASE_WITH_UNDERSCORES`.
*   **Members**: Prefix with `_` (e.g., `_my_variable`).
*   **Templates**: `PascalCase` for type parameters (e.g., `template<typename T>`).
*   **Namespaces**: `librealsense` (core), `librealsense::platform` (platform layer); public C API types and enums use the `rs2_` prefix.
*   **Suffixes**: `*_interface` (abstract bases, e.g. `device_interface`), `*_factory`, `*_callback`, `*_model` (viewer UI classes).
*   **Meaning, not implementation**: name an object by what it is or what it is for, not by how it is currently produced (FW algorithm, sensor inputs). E.g. `segmentation_mask`, not `rgbd_mask`: the FW may change how it computes the mask, and the SDK name should still be right.

### 3. Resource Management (RAII)
*   **Pointers**: Use `std::unique_ptr` by default. Use `std::shared_ptr` *only* when ownership is truly shared.
*   **Allocation**: Avoid raw `new`/`delete`. Use `std::make_unique` / `std::make_shared`.
*   **Value Semantics**: Prefer stack allocation and value semantics where possible.

### 4. Error Handling
*   **Exceptions**: Inside `src/`, throw the library exception types from `src/librealsense-exception.h` (e.g. `invalid_value_exception`, `wrong_api_call_sequence_exception`, `not_implemented_exception`); the C API wrappers translate them into `rs2_error`. `rs2::error` is the public C++ wrapper's type, used only in `include/librealsense2/hpp/` and client code.
*   **Silence**: Never fail silently. Log errors or throw exceptions.
*   **Cleanup never throws**: `stop()`, `close()`, destructors and unregister paths log failures (`LOG_WARNING`) and finish the cleanup.
*   **Older FW**: a feature some FW lacks (e.g. IMU sensitivity) logs a warning instead of failing `open()`/`start()`.
*   **Partial state**: when a step can throw after state was written (file headers, ids, registrations), roll it back or defer the write until the step succeeds.
*   **Callbacks**: per-item work inside a frame callback (e.g. one filter) is caught and logged, so one failure doesn't drop the whole frame.

### 5. Design
*   **No per-SKU flows**: no SKU/PID lists or blocking waits inside `start()` in SDK logic; ask whether FW should fix it instead.
*   **Siblings**: when adding a format, option, SKU or device to one list or switch, update every other place holding the same set (V4L / RSUSB / MF backends, compressed-format lists, record/playback in `src/media/`, Python bindings, viewer, REST API).
*   **New virtuals**: a new method on a base interface needs a working default for every implementor (UVC/synthetic, `software_sensor`, DDS proxy, record, playback).
*   **Locks**: when changing locking or GIL release, check every other entry point that takes the same lock or touches the same state.
*   **Python callbacks**: a new binding for a Python callback that native threads call goes through `rsutils::py::gated()` or `FN_FWD` (`rsutils/py/callback-gate.h`), never a bare `gil_scoped_acquire`: once Python starts exiting, a thread asking for the GIL aborts or hangs the process. This covers copying and destroying the callback too, since pybind11 takes the GIL for both: a callback stored in an `rsutils::signal` is captured through `gated()`, because `raise()` copies each subscriber.
*   **Compressed formats** (MJPEG, H264, Z16H): frame size isn't width × height × bpp; use `get_data_size()`.
*   **Safety switches**: don't disable a feature (e.g. zero-copy) "to be safe" without a concrete failure path.
*   **Cached state**: fill a cached device/option value (FW value, watcher baseline) at open/subscribe, before the first query or change event, on every backend.
*   **FW gates**: a new feature gets its own minimum FW, even when it extends a feature that already has a gate.
*   **Layering**: platform backends (`src/linux`, `src/mf`, `src/uvc`, MIPI) don't include device-layer headers or special-case a device option; device-specific values are set where the option is registered.
*   **No FW rules in the SDK**: minimum-FW gates are fine; don't copy what the FW accepts (stream combinations, resolutions, open order, derived streams) into SDK or viewer code; the FW refuses what it can't run. Keep a guard only when the camera would be stuck until a reset, and open a FW ticket when the FW hangs instead of returning an error.
*   **Reuse definitions**: before adding a constant, struct or helper, grep for an existing one (e.g. `src/hid/hid-types.h`, `rsutils::string`).
*   **Named constants**: no bare numbers with a meaning (math constants, protocol bytes, a size used in several files).
*   **Own file**: a feature block of ~100+ lines goes in its own file/class, not into an already large shared file (`common/rendering.h`, `viewer.cpp`).
*   **No dead artifacts**: don't add a file nothing builds or reads (e.g. a `.proto` the code repeats by hand).
*   **EOL products**: no new mentions of T265, L515 or SR300 in comments and docs.
*   **Nested timeouts**: a wait that calls something with its own retry or timeout passes its deadline down, so the documented bound holds.
*   **Smallest design**: prefer a standard facility (e.g. `std::async`) over custom machinery, and no parameters or members for generality only one caller uses.

### 6. Modification Rules
*   **Style**: Do **NOT** reformat existing code solely for style. Only apply these rules to *new* or *refactored* lines.
*   **Consistency**: Match the surrounding code style if it deviates from the standard (local consistency wins for minor edits).

### 7. Performance Checks
*   **Hot Paths**: Check for hidden allocations in loops or streaming callbacks.
*   **Copying**: Minimize data copying; use const references (`const T&`) for non-primitive arguments.

### 8. Comments
*   **Comments should be sparse.** Keep to 1–2 lines unless the code is large and genuinely complex.
*   **Intention:** Don't restate what the code already says, comment should convey the reason for the code.
*   **Locality:** The comment should refer to the local code. e.g. class description should not mention inheritors or where other logic live.
*   **Length:** Comment lines can be as long as the surrounding code. If code lines usually trim at 120 characters comment lines don't have to be 80 characters long.
*   **Generality:** Don't reference internal session reasoning e.g. "as you instructed"
*   **SDK knowledge only:** Don't record FW or driver status in comments, names or strings: measured rates ("30 fps profile reaches only 22"), current FW bugs, what a FW version does today. It changes without an SDK change, so nobody keeps it correct. State the SDK's own reason, or drop the comment; the measurement belongs in the ticket or PR description.
