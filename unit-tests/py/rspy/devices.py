# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2024 RealSense, Inc. All Rights Reserved.

import sys, os, re, platform
from time import perf_counter as timestamp


def usage():
    ourname = os.path.basename( sys.argv[0] )
    print( 'Syntax: devices [actions|flags]' )
    print( '        Control the LibRS devices connected' )
    print( 'Actions (only one)' )
    print( '        --list         Enumerate devices (default action)' )
    print( '        --recycle      Recycle all' )
    print( 'Flags:' )
    print( '        --all          Enable all port [requires hub]' )
    print( '        --port <#>     Enable only this port [requires hub]' )
    print( '        --ports        Show physical port for each device (rather than the RS string)' )
    sys.exit(2)

try:
    from rspy import log
except ModuleNotFoundError:
    if __name__ != '__main__':
        raise
    #
    # We need to tell Python where to look for rspy
    rspy_dir = os.path.dirname( os.path.abspath( __file__ ))
    py_dir   = os.path.dirname( rspy_dir )
    sys.path.append( py_dir )
    from rspy import log
#
# And where to look for pyrealsense2
from rspy import repo
pyrs_dir = repo.find_pyrs_dir()
if not pyrs_dir:
    log.d( 'pyrealsense2 build dir not found; not adding it to sys.path' )
elif pyrs_dir not in sys.path:
    sys.path.insert( 1, pyrs_dir )

MAX_ENUMERATION_TIME = 20  # [sec]

# Worst-case device removal delay after port disable / hw_reset.
# DDS devices (e.g. D555 over PoE) are only declared gone after the participant
# lease (3s) expires past the last announcement (1.5s cycle), plus propagation
# latency in the device-changed callback. Observed on D555/PoE: ~8s after PoE cut.
PORTS_DISABLED_TIMEOUT = 10  # [sec]

POLL_INTERVAL = 0.1  # [sec] re-check interval of _wait_for / _wait_until_removed

# We need both pyrealsense2 and hub. We can work without hub, but
# without pyrealsense2 no devices at all will be returned.
from rspy import device_hub
try:
    import pyrealsense2 as rs
    log.d( rs )
except ModuleNotFoundError:
    log.w( 'No pyrealsense2 library is available! Running as if no cameras available...' )
    import sys
    log.d( 'sys.path=', sys.path )
    rs = None

hub = None
_hub_attempted = False

def init_hub():
    """Create the hub instance. Call after logging is configured so discovery prints are visible."""
    global hub, _hub_attempted
    if _hub_attempted:
        return
    _hub_attempted = True
    hub = device_hub.create()
    if pyrs_dir in sys.path:
        sys.path.remove( pyrs_dir )

import time

_device_by_sn = dict()
_context = None


class Device:
    def __init__( self, sn, dev ):
        self._sn = sn
        self._dev = dev
        self._name = None
        if dev.supports( rs.camera_info.name ):
            self._name = dev.get_info( rs.camera_info.name )
            if self._name.startswith( 'Intel RealSense ' ):
                self._name = self._name[16:]
            elif self._name.startswith( 'RealSense ' ):
                self._name = self._name[10:]
        self._product_line = None
        if dev.supports( rs.camera_info.product_line ):
            self._product_line = dev.get_info( rs.camera_info.product_line )
        self._physical_port = dev.supports( rs.camera_info.physical_port ) and dev.get_info( rs.camera_info.physical_port ) or None

        self._connection_type = None  # remains None if camera_info.connection_type is unsupported
        if dev.supports(rs.camera_info.connection_type):
            self._connection_type = dev.get_info(rs.camera_info.connection_type)
            self._is_dds = self._connection_type == "DDS"
        else:
            log.w("connection_type is not supported! Assuming not a dds device")
            self._is_dds = False

        self._location = None  # might be either usb location or mac address
        try:
            if self._is_dds:
                self._location = _get_mac_address(dev)
            elif self._connection_type == "USB":
                self._location = _get_usb_location(self._physical_port)
            elif self._connection_type == "GMSL":
                # GMSL device
                log.i("GMSL device detected, no location available")
            else:
                raise Exception(f"Unknown connection type: {self._connection_type}")
        except Exception as e:
            log.e('Failed to get usb location / mac address:', e)

        self._port = None
        if hub:
            try:
                self._port = hub.get_port_by_location(self._location)
            except Exception as e:
                log.e('Failed to get device port:', e)
                log.d('    physical port is', self._physical_port)
                log.d('    location is', self._location)

        self._removed = False

    @property
    def serial_number( self ):
        return self._sn

    @property
    def name( self ):
        return self._name

    @property
    def product_line( self ):
        return self._product_line

    @property
    def connection_type( self ):
        return self._connection_type

    @property
    def physical_port( self ):
        return self._physical_port

    @property
    def location( self ):
        return self._location

    @property
    def port( self ):
        return self._port

    @property
    def handle( self ):
        return self._dev

    @property
    def enabled( self ):
        return self._removed is False

    @property
    def is_dds(self):
        return self._is_dds


def wait_until_all_ports_disabled( timeout = PORTS_DISABLED_TIMEOUT ):
    """
    Waits for all ports to be disabled.
    """
    for retry in range( timeout ):
        if len( enabled() ) == 0:
            return True
        time.sleep( 1 )
    if len( enabled() ) == 0:
        return True
    log.w( 'Timed out waiting for 0 devices' )
    return False


def map_unknown_ports():
    """
    Fill in unknown ports in devices by enabling one port at a time, finding out which device
    is there.
    """
    if not hub:
        return
    global _device_by_sn
    devices_with_unknown_ports = [device for device in _device_by_sn.values() if device.port is None]
    if not devices_with_unknown_ports:
        # All ports are known, but still enabled from query(). Disable all so unmapped ports
        # (e.g. loose cables) can't produce rogue devices mid-test.
        hub.disable_ports()
        wait_until_all_ports_disabled()
        return
    #
    ports = hub.ports()
    known_ports = [device.port for device in _device_by_sn.values() if device.port is not None]
    unknown_ports = [port for port in ports if port not in known_ports]
    try:
        log.d( 'mapping unknown ports', unknown_ports, '...' )
        log.debug_indent()
        #log.d( "active ports:", ports )
        #log.d( "- known ports:", known_ports )
        #log.d( "= unknown ports:", unknown_ports )
        #
        for known_port in known_ports:
            if known_port not in ports:
                log.e( "A device was found on port", known_port, "but the port is not reported as used by the hub!" )
        #
        if len( unknown_ports ) == 1:
            device = devices_with_unknown_ports[0]
            log.d( '... port', unknown_ports[0], 'has', device.handle )
            device._port = unknown_ports[0]
            return
        #
        hub.disable_ports( ports )
        wait_until_all_ports_disabled()
        #
        # Enable one port at a time to try and find what device is connected to it
        n_identified_ports = 0
        for port in unknown_ports:
            #
            log.d( 'enabling port', port )
            hub.enable_ports( [port], disable_other_ports=True )
            sn = None
            port_enable_time = timestamp()
            for retry in range( MAX_ENUMERATION_TIME ):
                if len( enabled() ) == 1:
                    sn = list( enabled() )[0]
                    detection_time = timestamp() - port_enable_time
                    log.d( f"Device {sn} detected on port {port} after {detection_time:.2f} seconds" )
                    break
                time.sleep( 1 )
            if not sn:
                log.d( 'could not recognize device in port', port )
            else:
                device = _device_by_sn.get( sn )
                if device:
                    log.d( '... port', port, 'has', device.handle )
                    device._port = port
                    n_identified_ports += 1
                    if len( devices_with_unknown_ports ) == n_identified_ports:
                        #log.d( 'no more devices; stopping' )
                        break
                else:
                    log.w( "Device with serial number", sn, "was found in port", port,
                            "but was not in context" )
            hub.disable_ports( [port] )
            wait_until_all_ports_disabled()
    finally:
        # Disable all ports so tests start from a clean state
        hub.disable_ports()
        wait_until_all_ports_disabled()
        log.debug_unindent()


def _create_devices( device_list ):
    """
    Indexing the device list is what creates each device object; a failure on one device must not hide the others.
    """
    devices = []
    for i in range( len( device_list ) ):
        try:
            devices.append( device_list[i] )
        except RuntimeError as e:
            log.e( f'Failed to create device #{i}: {e}' )
    return devices


def query( monitor_changes=True, hub_reset=False, recycle_ports=True, disable_dds=True, rslog=False ):
    """
    Start a new LRS context, and collect all devices
    :param monitor_changes: If True, devices will update dynamically as they are removed/added
    :param recycle_ports: True to recycle all ports before querying devices; False to leave as-is
    :param hub_reset: Whether we want to reset the hub - this might be a better way to
        recycle the ports in certain cases that leave the ports in a bad state
    :param disable_dds: Whether we want to see dds devices or not
    """
    global rs
    if not rs:
        return
    init_hub()
    #
    # Before we can start a context and query devices, we need to enable all the ports
    # on the hub, if any:
    if hub:
        if not hub.is_connected():
            hub.connect(hub_reset)
        if recycle_ports:
            hub.disable_ports( sleep_on_change = 5 )
            hub.enable_ports()  # Enable without sleeping - we'll poll ourselves
    #
    # Get all devices, and store by serial-number
    global _device_by_sn, _context, _port_to_sn
    settings = {'dds' : { 'enabled' : True }}  # explicitly enable dds in case there's an issue with the config file
    if disable_dds:
        settings['dds']['enabled'] = False
    
    if rslog:
        rs.log_to_console(rs.log_severity.debug) # Enable context debug logging to see device removal/addition
        
    _context = rs.context( settings )
    _device_by_sn = dict()
    detected_sns = set()

    log.debug_indent()

    # Wait for devices appearing to enumerate
    wait_time = MAX_ENUMERATION_TIME if hub else 1 # When no hub connected we can assume the device is connected and powered
    time.sleep( wait_time )

    d555_found = False
    try:
        devices = _create_devices( _context.query_devices() )
    except RuntimeError as e:
        log.e( f'FAILED to query devices: {e}' )
        devices = []
    for dev in devices:
        try:
            sn = dev.get_info( rs.camera_info.serial_number ) if dev.supports( rs.camera_info.serial_number ) \
                 else dev.get_info( rs.camera_info.firmware_update_id )
        except RuntimeError as e:
            log.e( f'Found device but failed to get serial number: {e}' )
            continue

        if sn in detected_sns:
            name = dev.get_info( rs.camera_info.name ) if dev.supports( rs.camera_info.name ) else 'Unknown'
            log.w( f'Duplicate serial number detected: {sn} ({name}) — skipping' )
            continue
        detected_sns.add( sn )
        device = Device( sn, dev )
        _device_by_sn[sn] = device
        port_str = f'port {device.port}: ' if device.port is not None else ''
        log.d( f'...{port_str}{sn} {dev}' )

        name = dev.get_info(rs.camera_info.name) if dev.supports(rs.camera_info.name) else ""
        d555_found = "D555" in name

    if hub and not d555_found:
        # All CI machines with a D555 connected have a hub. Detect camera even in case domain have reset to 0 so applicable tests will run.
        ctx = rs.context( { "dds" : { "enabled" : True, "domain" : 0 } } )
        devices = _create_devices( ctx.query_devices(int(rs.product_line.sw_only) | int(rs.product_line.any)) )
        for dev in devices:
            name = dev.get_info(rs.camera_info.name) if dev.supports(rs.camera_info.name) else ""
            if "D555" in name:
                log.i("Found D555 device with domain 0, not same as in configuration file")
                sn = dev.get_info( rs.camera_info.serial_number ) if dev.supports( rs.camera_info.serial_number ) \
                     else dev.get_info( rs.camera_info.firmware_update_id )
                device = Device( sn, dev )
                _device_by_sn[sn] = device

    if rslog:
        rs.log_to_console(rs.log_severity.none) # disable debug logging

    log.debug_unindent()
    #
    if monitor_changes:
        _context.set_devices_changed_callback( _device_change_callback )


def _device_change_callback( info ):
    """
    Called when librealsense detects a device change (see query())
    """
    global _device_by_sn
    for device in _device_by_sn.values():
        if device.enabled  and  info.was_removed( device.handle ):
            device._removed = True
            log.d( 'device removed:', device.serial_number )
    for handle in info.get_new_devices():
        sn = handle.get_info( rs.camera_info.serial_number ) if handle.supports( rs.camera_info.serial_number ) \
             else handle.get_info( rs.camera_info.firmware_update_id )
        log.d( 'device added:', sn, handle )
        if sn in _device_by_sn:
            device = _device_by_sn[sn]
            # Check if connection type changed (e.g., USB -> DDS)
            old_connection_type = device._connection_type
            new_connection_type = handle.supports(rs.camera_info.connection_type) and handle.get_info(rs.camera_info.connection_type) or None
            if new_connection_type and new_connection_type != old_connection_type:
                # Device reappeared with different connection type (e.g., USB camera now exposed via DDS adapter)
                # This is likely a test artifact - don't replace the physical device with the virtual one
                log.d( f'ignoring device {sn} with changed connection type: {old_connection_type} -> {new_connection_type}' )
            else:
                # Same connection type, just update the handle (device was recycled/reset)
                device._dev = handle
                device._removed = False
        else:
            # New device not in initial map - ignore it
            # Could be DDS simulated devices created during tests
            continue

def all():
    """
    :return: A set of all device serial-numbers at the time of query()
    """
    global _device_by_sn
    return _device_by_sn.keys()


def enabled():
    """
    :return: A set of all device serial-numbers that are currently enabled
    """
    global _device_by_sn
    return { device.serial_number for device in _device_by_sn.values() if device.enabled }


def by_product_line( product_line, ignored_products ):
    """
    :param product_line: The product line we're interested in, as a string ("L500", etc.)
    :param ignored_products: List of products we want to ignore. e.g. ['D455', 'D457', etc.]
    :return: The matching serial-numbers, sorted so a device() marker picks the same camera on every run
    """
    global _device_by_sn
    result = set()
    for device in _device_by_sn.values():
        if device.product_line.upper() == product_line.upper():
            for ignored_product in ignored_products:
                if ignored_product.upper() in device.name.upper():
                    break
            else:
                result.add(device.serial_number)
    return sorted(result)


def by_name( name, ignored_products ):
    """
    :param name: Part of the product name to search for ("L515" would match "Intel RealSense L515")
    :param ignored_products: List of products we want to ignore. e.g. ['D455', 'D457', etc.]
    :return: The matching serial-numbers, sorted so a device() marker picks the same camera on every run
    """
    global _device_by_sn
    result = set()
    ignored_list_as_str = " ".join(ignored_products)
    if name.upper() not in ignored_list_as_str.upper():
        for device in _device_by_sn.values():
            if device.name and device.name.upper().find( name.upper() ) >= 0:
                result.add(device.serial_number)
    return sorted(result)

def by_spec( spec, ignored_products ):
    """
    Helper function for by_configuration. Yields all serial-numbers matching the given spec
    :param spec: A product name/line (as a string) we want to get serial number of, or an actual s/n
    :param ignored_products: List of products we want to ignore. e.g. ['D455', 'D457', etc.]
    :return: A set of device serial-numbers
    """
    if spec.endswith( '*' ):
        for sn in by_product_line( spec[:-1], ignored_products ):
            yield sn
    elif get( spec ):
        yield spec   # the device serial number
    else:
        for sn in by_name( spec, ignored_products ):
            yield sn


def expand_specs( specs ):
    """
    Given a collection of configuration specs, expand them into actual serial numbers.
    Specs can be loaded from a file: see load_specs_from_file()
    :param specs: a collection of specs
    :return: a set of serial-numbers
    """
    expanded = set()
    for spec in specs:
        sns = {sn for sn in by_spec( spec )}
        if sns:
            expanded.update( sns )
        else:
            # maybe the spec is a specific serial-number?
            if get(spec):
                expanded.add( spec )
            else:
                log.d( 'unknown spec:', spec )
    return expanded


def load_specs_from_file( filename ):
    """
    Loads a set of specs from a file:
        - Comments (#) are removed
        - Each word in the file is a spec
    :param filename: the path to the text file we want to load
    :return: a set of specs that can then be expanded to a set of serial-numbers (see expand_specs())
    """
    from rspy import file
    exceptions = set()
    for line, comment in file.split_comments( filename ):
        specs = line.split()
        if specs:
            log.d( '...', specs, comment and ('  # ' + comment) or '', )
            exceptions.update( specs )
    return exceptions


def by_configuration( config, exceptions=None, inclusions=None ):
    """
    Yields the serial numbers fitting the given configuration. If configuration includes an 'each' directive
    will yield all fitting serial numbers one at a time. Otherwise yields one set of serial numbers fitting the configuration

    :param config: A test:device line collection of arguments (e.g., [L515 D400*]) or serial numbers
    :param exceptions: A collection of serial-numbers that serve as exceptions that will never get matched
    :param inclusions: A collection of serial-numbers from which to match - nothing else will get matched

    If no device matches the configuration devices specified, a RuntimeError will be raised unless
    'inclusions' is provided and the configuration is simple, and an empty set yielded to signify.
    """
    exceptions = exceptions or set()
    # split the current config to two lists:
    #     1) new_config (the wanted products)
    #     2) ignored_products (strings starting with !)
    # For example: "each(D400*) !D457" ---> new_config = ['each(D400*)'], ignored_products = ['D457']
    new_config = []
    ignored_products = []
    for p in config:
        if p[0] == '!':
            ignored_products.append(p[1:])  # remove the '!'
        else:
            new_config.append(p)

    nothing_matched = True
    if len( new_config ) > 0 and re.fullmatch( r'each\(.+\)', new_config[0], re.IGNORECASE ):
        spec = new_config[0][5:-1]
        for sn in by_spec( spec, ignored_products ):
            if sn in exceptions:
                continue
            if inclusions and sn not in inclusions:
                continue
            nothing_matched = False
            yield { sn }
    else:
        sns = set()
        for spec in new_config:
            old_len = len(sns)
            for sn in by_spec( spec, ignored_products ):
                if sn in exceptions:
                    continue
                if inclusions and sn not in inclusions:
                    continue
                if sn not in sns:
                    sns.add( sn )
                    break
            new_len = len(sns)
            if new_len == old_len:
                # No new device matches the spec:
                #   - if no inclusions were specified, this is always an error
                #   - with inclusions, it's not an error only if it's the only spec
                if not inclusions or len(new_config) > 1:
                    error = 'no device matches configuration "' + spec + '"'
                    if old_len:
                        error += ' (after already matching ' + str(sns) + ')'
                    if ignored_products:
                        error += ' (!' + str(ignored_products) + ')'
                    if exceptions:
                        error += ' (-' + str(exceptions) + ')'
                    if inclusions:
                        error += ' (+' + str(inclusions) + ')'
                    raise RuntimeError( error )
        if sns:
            nothing_matched = False
            yield sns
    if nothing_matched and inclusions:
        yield set()  # let the caller decide how to deal with it


def get_first( sns ):
    """
    Throws if no serial-numbers are available!
    :param sns: An iterable list of serial-numbers. If None, defaults to all enabled() devices
    :return: The first Device in the given serial-numbers
    """
    return get( next( iter( sns or enabled() )))


def get( sn ):
    """
    :param sn: The serial-number of the requested device
    :return: The Device object with the given SN, or None
    """
    global _device_by_sn
    return _device_by_sn.get(sn)


def get_by_port( port ):
    """
    Return the Device at the given port number. Note that the device may not be enabled!
    :param sn: The port of the requested device
    :return: The Device object, or None
    """
    global _device_by_sn
    for sn in all():
        device = get( sn )
        if device.port == port:
            return device
    return None


def recovery():
    """
    :return: A set of all device serial-numbers that are in recovery mode
    """
    global _device_by_sn
    return { device.serial_number for device in _device_by_sn.values() if device.handle.is_in_recovery_mode() }


def enable_only( serial_numbers, recycle = False, timeout = MAX_ENUMERATION_TIME, disable_other_ports = False ):
    """
    Enable the devices corresponding to the given serial-numbers and wait until they are online.
    Works with or without a hub: without one the devices are simply HW-reset (recycle) and other
    devices remain present.

    NOTE: will raise an exception if any SN is unknown!

    Port state is intentionally NOT tracked here -- callers own it via their own lifecycle:
    the pytest harness disables its device on fixture teardown; the legacy harness passes
    disable_other_ports=True so each setup isolates statelessly.

    Note: leak recovery is per-session -- query() disables all ports at session start, but a
    within-session crash that skips a fixture teardown will leave that device powered until the
    next session (the previous recycle=True path used to disable all enabled ports here, which
    acted as a within-session net; that net is gone). Callers needing stronger isolation against
    a leaked port should pass disable_other_ports=True.

    :param serial_numbers: serial-numbers to enable.
    :param recycle: If True, power-cycle the requested device(s) -- disable the port, wait for
                    removal, then re-enable -- to reset them to a clean state.
    :param disable_other_ports: If True, disable every other hub port so only the requested
                    device(s) remain powered (stateless isolation).
    :param timeout: The maximum seconds to wait to make sure the devices are indeed online
    """
    if recycle:
        # let the driver/device settle before we disrupt it; helps the MIPI driver in particular
        # recover cleanly when a preceding test left it in a bad state
        time.sleep(1)
    if hub:
        #
        ports = [ get( sn ).port for sn in serial_numbers ]
        # DDS (and other non-hub) devices have port=None; filter them out of hub operations
        wanted_ports = sorted( p for p in ports if p is not None )
        #
        if not wanted_ports:
            log.d( 'no hub ports to enable; leaving hub as-is' )
        elif recycle:
            log.d( 'recycling ports', wanted_ports, '+ disabling others' if disable_other_ports else '' )
            recycled_sns = { sn for sn in serial_numbers if get( sn ) and get( sn ).port is not None }
            hub.disable_ports( wanted_ports )
            _wait_until_removed( recycled_sns, timeout = timeout )
            hub.enable_ports( wanted_ports, disable_other_ports = disable_other_ports )
        else:
            log.d( 'enabling ports', wanted_ports, '+ disabling others' if disable_other_ports else '' )
            hub.enable_ports( wanted_ports, disable_other_ports = disable_other_ports )
        #
        if not _wait_for( serial_numbers, timeout = timeout ):
            _log_enumeration_timeout( serial_numbers, wanted_ports )
            raise TimeoutError( f'devices did not enumerate within {timeout}s after hub enable: {serial_numbers}' )
        #
    elif recycle:
        #
        if not hw_reset( serial_numbers, timeout = timeout ):
            raise RuntimeError( f'hw_reset failed for: {serial_numbers}' )
        #
    else:
        log.d( 'no hub; ports left as-is' )
        # even without reset, enable_only should wait for the devices to be available again
        if not _wait_for( serial_numbers, timeout = timeout ):
            raise TimeoutError( f'devices did not enumerate within {timeout}s: {serial_numbers}' )


def enable_all():
    """
    Enables all ports on the hub -- without a hub, this does nothing!
    """
    hub.enable_ports()


def any_port_powered( serial_numbers ):
    """
    True if any of the given serials maps to a hub port that is currently powered on.

    Uses the hub's hardware port state (hub.is_port_enabled), NOT the SDK enabled() -- so it is
    reliable even when a device hasn't (re-)enumerated. Lets a setup detect a device left powered
    by a skipped/crashed teardown so it can recycle it clean rather than reuse a stale state.
    Returns False without a hub or for serials with no hub port (e.g. non-hub DDS devices).

    A powered port here is unexpected (setup expects the device OFF -- prev teardown or query()'s
    disable-all should have cleared it), so we log a warning naming the offender before returning.
    """
    if not hub:
        return False
    for sn in serial_numbers:
        dev = get( sn )
        if dev and dev.port is not None and hub.is_port_enabled( dev.port ):
            log.w( f'{sn} port {dev.port} still powered at setup -- a prior teardown was likely '
                   f'skipped (crash/kill); recycling to a clean state' )
            return True
    return False


def disable( serial_numbers, wait = True ):
    """
    Disable the hub ports for the given serial-numbers and, by default, wait until the devices
    are actually removed. No-op without a hub or for devices with no hub port (e.g. non-hub DDS
    devices). Used by the pytest harness to power off a device on fixture teardown -- the
    counterpart to enable_only() at setup.

    Waiting matters for slow-dropping DDS/PoE devices (participant-lease latency, ~8s): without
    it the removal can land during the *next* module's test and race its device discovery
    (observed as a flaky 'Advanced mode expects camera to have a depth sensor' at setup). This
    mirrors the _wait_until_removed() that enable_only(recycle=True) does on the enable path.

    A timed-out wait is non-fatal BY DESIGN: failing a teardown mis-attributes the error to the
    test that just passed, and a transient hub blip would redden an otherwise-green suite. We log
    loudly instead so a downstream flake can be traced back here -- do not "fix" this by raising.
    """
    if not hub:
        return
    sns = [ sn for sn in serial_numbers if get( sn ) and get( sn ).port is not None ]
    ports = sorted( get( sn ).port for sn in sns )
    if not ports:
        return
    # let the last command to the device/FW settle before we cut power, so we don't yank power
    # mid-transaction (mirrors the pre-recycle settle in enable_only)
    time.sleep( 1 )
    hub.disable_ports( ports )
    if wait:
        if not _wait_until_removed( set( sns ) ):
            # non-fatal by design (see docstring): surface loudly so a downstream flake is traceable
            log.w( f'disable: {sns} still enumerated after {PORTS_DISABLED_TIMEOUT}s; '
                   f'next module setup may race their removal' )


def _wait_until_removed( serial_numbers, timeout = PORTS_DISABLED_TIMEOUT ):
    """
    Wait until the given serial numbers are all offline

    :param serial_numbers: A collection of serial-numbers to wait until removed
    :param timeout: Number of seconds of maximum wait time
    :return: True if all have come offline; False if timeout was reached
    """
    while True:
        have_devices = False
        enabled_sns = enabled()
        for sn in serial_numbers:
            if sn in enabled_sns:
                have_devices = True
                break
        if not have_devices:
            return True
        #
        if timeout <= 0:
            log.e( "timed out waiting for devices to be removed" )
            return False
        timeout -= POLL_INTERVAL
        time.sleep( POLL_INTERVAL )


def _log_enumeration_timeout( serial_numbers, ports ):
    """
    Log what a fresh process sees (stale session context vs. a camera that is really gone), then the
    DDS discovery lines of one more power cycle (why this context does not see the camera)
    """
    import subprocess
    try:
        log.w( 'a fresh context sees:', subprocess.run( [sys.executable, '-c', 'import pyrealsense2 as rs; print([d.get_info(rs.camera_info.serial_number) for d in rs.context({"dds":{"enabled":True}}).devices])'],
            capture_output = True, text = True, timeout = 60, env = dict( os.environ, PYTHONPATH = os.pathsep.join( sys.path ) ) ).stdout.strip() )
        lines = []  # the callback stays installed (inert once we're done): reset_logger() would drop --rslog's
        rs.log_to_callback( rs.log_severity.debug, lambda severity, msg: lines is not None and any(
            k in str( msg ) for k in ( 'DDS device', 'device (from', 'Device connected', 'Device disconnected' ) ) and lines.append( str( msg ) ),
            asynchronous = True )
        hub.disable_ports( ports )
        _wait_until_removed( serial_numbers, timeout = 15 )
        hub.enable_ports( ports )
        log.w( 'after one more power cycle, enumerated:', _wait_for( serial_numbers, timeout = MAX_ENUMERATION_TIME ), '; DDS discovery:\n' + '\n'.join( lines ) )
        lines = None
    except Exception as e:
        log.w( 'enumeration timeout diagnostics failed:', e )


def _wait_for( serial_numbers, timeout = MAX_ENUMERATION_TIME ):
    """
    Wait until the given serial numbers are all online

    :param serial_numbers: A collection of serial-numbers to wait for
    :param timeout: Number of seconds of maximum wait time
    :return: True if all have come online; False if timeout was reached
    """
    did_some_waiting = False

    while True:
        #
        have_all_devices = True
        enabled_sns = enabled()
        for sn in serial_numbers:
            if sn not in enabled_sns:
                have_all_devices = False
                break
        #
        if have_all_devices:
            if did_some_waiting:
                # Wait an extra second, just in case -- let the devices properly power up
                #log.d( 'all devices powered up' )
                time.sleep( 1 )
            return True
        #
        if timeout <= 0:
            if did_some_waiting:
                log.d( 'timed out waiting for a device connection' )
            return False
        timeout -= POLL_INTERVAL
        time.sleep( POLL_INTERVAL )
        did_some_waiting = True

def hw_reset( serial_numbers, timeout = MAX_ENUMERATION_TIME ):
    """
    Recycles the given devices manually, using a hardware-reset (rather than any hub port
    reset). The devices are sent a HW-reset command and then we'll wait until they come back
    online.

    NOTE: will raise an exception if any SN is unknown!

    :param serial_numbers: A collection of serial-numbers to reset
    :param timeout: Maximum # of seconds to wait for the devices to come back online
    :return: True if all devices have come back online before timeout
    """
    _wait_for(serial_numbers, timeout=timeout) # make sure devices are added before doing hw reset
    for sn in serial_numbers:
        dev = get( sn ).handle
        try:
            dev.hardware_reset()
        except Exception as e:
            # swallow so one failing SN doesn't skip reset on the others and, more importantly,
            # doesn't skip the post-reset wait that lets the driver re-enumerate
            log.w( f'hardware_reset() failed for {sn}: {e}' )
    #
    # USB/DDS devices really drop off; for MIPI the SDK simulates the removal and, after its
    # restart delay, the re-add -- so waiting on both events covers every connection type
    _wait_until_removed( serial_numbers )
    return _wait_for( serial_numbers, timeout = timeout )



###############################################################################################
if 'windows' in platform.system().lower():
    def _get_usb_location( physical_port ):
        """
        Helper method to get Windows USB location from registry
        """
        if not physical_port:
            return None
        # physical port example:
        #   \\?\usb#vid_8086&pid_0b07&mi_00#6&8bfcab3&0&0000#{e5323777-f976-4f5b-9b55-b94699c46e44}\global
        #
        re_result = re.match( r'.*\\(.*)#vid_(.*)&pid_(.*)(?:&mi_(.*))?#(.*)#', physical_port, flags = re.IGNORECASE )
        if not re_result:
            return None
        dev_type = re_result.group(1)
        vid = re_result.group(2)
        pid = re_result.group(3)
        mi = re_result.group(4)
        unique_identifier = re_result.group(5)
        #
        import winreg
        if mi:
            registry_path = r"SYSTEM\CurrentControlSet\Enum\{}\VID_{}&PID_{}&MI_{}\{}".format(
                dev_type, vid, pid, mi, unique_identifier
                )
        else:
            registry_path = r"SYSTEM\CurrentControlSet\Enum\{}\VID_{}&PID_{}\{}".format(
                dev_type, vid, pid, unique_identifier
                )
        try:
            reg_key = winreg.OpenKey( winreg.HKEY_LOCAL_MACHINE, registry_path )
        except FileNotFoundError:
            log.e( 'Could not find registry key for port:', registry_path )
            log.e( '    usb location:', physical_port )
            return None
        result = winreg.QueryValueEx( reg_key, "LocationInformation" )
        # location example: 0000.0014.0000.016.003.004.003.000.000
        # and, for T265: Port_#0002.Hub_#0006
        return result[0]
else:
    def _get_usb_location( physical_port ):
        """
        """
        if not physical_port:
            return None
        # physical port example:
        # u'/sys/devices/pci0000:00/0000:00:14.0/usb2/2-3/2-3.3/2-3.3.1/2-3.3.1:1.0/video4linux/video0'
        #
        split_location = physical_port.split( '/' )
        if len(split_location) > 4:
            port_location = split_location[-4]
        elif len(split_location) == 1:
            # Recovery devices may have only the relevant port: e.g., L515 Recovery has "2-2.4.4-84"
            port_location = physical_port
        else:
            raise RuntimeError( f"invalid physical port '{physical_port}'" )
        # location example: 2-3.3.1
        return port_location


def _get_mac_address(dev):
    GET_ETH_CONFIG_OPCODE = 187
    raw_command = rs.debug_protocol(dev).build_command(GET_ETH_CONFIG_OPCODE,1)
    raw_result = rs.debug_protocol(dev).send_and_receive_raw_data(raw_command)
    if raw_result[0] == GET_ETH_CONFIG_OPCODE: # success
        return ":".join([f"{num:02x}" for num in raw_result[52:58]]) # bytes for the MAC address

    return None

###############################################################################################
if __name__ == '__main__':
    import os, sys, getopt

    try:
        opts,args = getopt.getopt( sys.argv[1:], '',
            longopts = [ 'help', 'recycle', 'all', 'none', 'list', 'port=', 'PORT=', 'ports' ])
    except getopt.GetoptError as err:
        print( '-F-', err )   # something like "option -a not recognized"
        usage()
    if args:
        usage()
    try:
        init_hub()
        if hub:
            if not hub.is_connected():
                hub.connect()

        action = 'list'
        def get_handle(dev):
            return dev.handle
        def get_phys_port(dev):
            return dev.physical_port or "???"
        printer = get_handle
        for opt,arg in opts:
            if opt in ('--list'):
                action = 'list'
            elif opt in ('--port','--PORT'):
                if not hub:
                    log.f( 'No hub available' )
                all_ports = hub.all_ports()
                str_ports = arg.split(',')
                ports = [int(port) for port in str_ports if port.isnumeric() and int(port) in all_ports]
                if len(ports) != len(str_ports):
                    log.f( 'Invalid ports', str_ports )
                # With --port, leave other ports alone
                # With --PORT, disable other ports
                #       This would otherwise require --none, wait, --port)
                #       Note that it does not recycle the port if it was already enabled
                hub.enable_ports( ports, disable_other_ports=(opt == '--PORT') )
                action = 'none'
            elif opt in ('--ports'):
                printer = get_phys_port
            elif opt in ('--all'):
                if not hub:
                    log.f( 'No hub available' )
                hub.enable_ports()
                action = 'none'
            elif opt in ('--none'):
                if not hub:
                    log.f( 'No hub available' )
                hub.disable_ports()
                action = 'none'
            elif opt in ('--recycle'):
                action = 'recycle'
            else:
                usage()
        #
        if action == 'list':
            query( monitor_changes=False, recycle_ports=False, hub_reset=False, disable_dds=False )
            map_unknown_ports()
            for sn in all():
                device = get( sn )
                print( '{port} {name:30} {sn:20} {handle}'.format(
                    sn = sn,
                    name = device.name,
                    port = device.port is None and '?' or device.port,
                    handle = printer(device)
                    ))
        elif action == 'recycle':
            hub.recycle_ports()
    finally:
        # Disconnect from the hub -- if we don't it might crash on Linux...
        if hub:
            hub.disconnect()


