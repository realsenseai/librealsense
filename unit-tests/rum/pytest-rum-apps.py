# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import os
import sys
import json
import time
import subprocess
import contextlib
import pytest
import pyrealsense2 as rs


MAX_APPS = 64   # mirrors max_apps in the SDK collector


def start_child( code ):
    # A run is counted once per process, so cross-session behavior needs a fresh process.
    # Hand the child the very module this process loaded (see pytest-rum-config.py).
    env = dict( os.environ, PYTHONPATH=os.path.dirname( rs.__file__ ) + os.pathsep + os.environ.get( "PYTHONPATH", "" ) )
    return subprocess.Popen( [ sys.executable, "-c", "import pyrealsense2 as rs\n" + code ], env=env )


def run_child( code ):
    assert start_child( code ).wait() == 0


def saved_report():
    # Read the file as the child left it, without saving from this process
    with open( rs.rum.get_report_path(), encoding="utf-8" ) as f:
        return json.load( f )


def saved_apps():
    return saved_report().get( "apps", {} )


def test_last_app_name_wins( rum_report ):
    # Also when the run was already saved under an earlier name
    run_child( "rs.rum.set_app_name( 'pytest-rum-lower' ); c = rs.context(); del c\n"
               "rs.rum.set_app_name( 'pytest-rum-upper' ); c = rs.context(); del c" )
    apps = saved_apps()
    assert apps.get( "pytest-rum-upper" ) == 1
    assert "pytest-rum-lower" not in apps


def test_python_default_app_name( rum_report ):
    rum_report()
    before = saved_apps().get( "pyrealsense2", 0 )
    run_child( "c = rs.context(); del c" )
    assert saved_apps().get( "pyrealsense2" ) == before + 1


def test_app_runs_accumulate_across_sessions( rum_report ):
    rum_report()
    for _ in range( 2 ):
        run_child( "rs.rum.set_app_name( 'pytest-rum-child-lower' ); rs.rum.set_app_name( 'pytest-rum-child' ); "
                   "c = rs.context(); del c" )
    apps = saved_apps()
    assert apps.get( "pytest-rum-child" ) == 2
    assert "pytest-rum-child-lower" not in apps


@pytest.mark.device_each( "D400*" )
@pytest.mark.device_each( "D500*" )
def test_pipeline_device_appears_in_report( test_device, rum_report ):
    # Only a fresh process can catch it: here the test_device fixture already registered the device.
    dev, _ = test_device
    rum_report()
    os.remove( rs.rum.get_report_path() )   # an entry from earlier runs would hide the bug
    serial = dev.get_info( rs.camera_info.serial_number )
    run_child( f"cfg = rs.config(); cfg.enable_device( '{serial}' ); cfg.enable_stream( rs.stream.depth )\n"
               "pipe = rs.pipeline(); pipe.start( cfg )\n"
               "for _ in range( 10 ): pipe.wait_for_frames()\n"
               "pipe.stop()" )
    name = dev.get_info( rs.camera_info.name )
    conn = dev.get_info( rs.camera_info.connection_type ) if dev.supports( rs.camera_info.connection_type ) else ""
    entry = saved_report().get( "devices", {} ).get( f"{name}-{conn}" )
    assert entry is not None
    assert any( lbl.startswith( "Depth-" ) for lbl in entry.get( "streams", {} ) )


@pytest.mark.parametrize( "name", [ "", "x" * 33, "has space", "slash/name", "ünicode" ] )
def test_invalid_app_name_rejected( name ):
    with pytest.raises( RuntimeError ):
        rs.rum.set_app_name( name )


def test_longest_valid_app_name_accepted():
    rs.rum.set_app_name( "A-z_0.9" + "x" * 25 )


def test_distinct_app_names_capped( rum_report ):
    rum_report()
    report = saved_report()
    report["apps"] = { f"cap-{i}": 1 for i in range( MAX_APPS ) }
    with open( rs.rum.get_report_path(), "w", encoding="utf-8" ) as f:
        json.dump( report, f )
    run_child( "rs.rum.set_app_name( 'cap-new' ); c = rs.context(); del c" )
    assert "cap-new" not in saved_apps()   # a new name does not fit
    run_child( "rs.rum.set_app_name( 'cap-0' ); c = rs.context(); del c" )
    apps = saved_apps()
    assert len( apps ) == MAX_APPS and apps["cap-0"] == 2   # a saved name still counts


@contextlib.contextmanager
def report_lock():
    # The lock the SDK takes around every access to the report
    with open( os.path.join( os.path.dirname( rs.rum.get_report_path() ), "rum.lock" ), "ab" ) as f:
        if sys.platform == "win32":
            import msvcrt
            f.seek( 0 )
            msvcrt.locking( f.fileno(), msvcrt.LK_LOCK, 1 )
        else:
            import fcntl
            fcntl.flock( f, fcntl.LOCK_EX )
        try:
            yield
        finally:
            if sys.platform == "win32":
                f.seek( 0 )
                msvcrt.locking( f.fileno(), msvcrt.LK_UNLCK, 1 )


def take_for_upload():
    # Move the report aside like an uploader does, and return it
    with report_lock():
        report = saved_report()
        with open( rs.rum.get_report_path(), "w", encoding="utf-8" ) as f:
            json.dump( { "source_id": report["source_id"] }, f )
        return report


def test_failed_save_is_kept_for_the_next( rum_report ):
    def notifications( report ):
        return sum( n["count"] for n in report.get( "notifications", [] ) )
    before = notifications( rum_report() )
    sensor = rs.software_device().add_sensor( "S" )
    n = rs.software_notification()
    n.category = rs.notification_category.hardware_event
    with report_lock():
        sensor.on_notification( n )
        c = rs.context(); del c   # gives up on the lock
        assert notifications( saved_report() ) == before
    assert notifications( rum_report() ) == before + 1


def test_two_apps_with_uploads_in_the_middle( rum_report ):
    source_id = rum_report()["source_id"]
    take_for_upload()   # start from an empty report
    # Each app keeps raising notifications and saving, as separate contexts of one long run
    rounds = 100
    code = ( "import time\n"
             "rs.rum.set_app_name( '{}' )\n"
             "sensor = rs.software_device().add_sensor( 'S' )\n"
             "n = rs.software_notification(); n.category = rs.notification_category.hardware_event\n"
             f"for _ in range( {rounds} ):\n"
             "    sensor.on_notification( n )\n"
             "    c = rs.context(); del c\n"
             "    time.sleep( 0.02 )" )
    children = [ start_child( code.format( name ) ) for name in ( "multi-a", "multi-b" ) ]
    reports = []
    while any( child.poll() is None for child in children ):
        reports.append( take_for_upload() )
        time.sleep( 0.05 )
    assert all( child.returncode == 0 for child in children )
    reports.append( take_for_upload() )

    used = [ r for r in reports if r.get( "notifications" ) ]
    assert len( used ) > 1   # uploads did start in the middle
    assert sum( n["count"] for r in used for n in r["notifications"] ) == 2 * rounds
    for name in ( "multi-a", "multi-b" ):
        assert sum( r.get( "apps", {} ).get( name, 0 ) for r in reports ) == 1   # one run, however many reports
    assert { r["source_id"] for r in reports } == { source_id }
    assert len( { r["session_id"] for r in used } ) == len( used )
