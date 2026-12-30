# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2025 RealSense, Inc. All Rights Reserved.

import os
import sys
parent_dir = os.path.dirname(os.path.dirname(os.path.abspath(__file__))) # to allow running this script directly
sys.path.append(parent_dir)
from rspy import log
import time
import platform, re
from rspy import device_hub

if __name__ == '__main__':
    import os, sys, getopt
    def usage():
        ourname = os.path.basename( sys.argv[0] )
        print( 'Syntax: unifi [options]' )
        print( '        Control the Unifi Ubiquiti hub' )
        print( 'Options:' )
        print( '        --reset        Reset the Unifi' )
        print( '        --status       Get the status of all ports' )
        print( '        --enable=<ports>       Enable <ports>' )
        print( '        --disable=<ports>      Disable <ports>' )
        print( '        --recycle=<ports>      Recycle <ports>' )
        print( ' <ports> is a comma-separated list of port numbers, or empty for all ports' )
        sys.exit(2)
    try:
        opts,args = getopt.getopt( sys.argv[1:], '',
            longopts = [ 'help', 'recycle=', 'enable=', 'disable=', 'reset', 'status' ])
    except getopt.GetoptError as err:
        print( '-F-', err )   # something like "option -a not recognized"
        usage()
    if args or not opts:
        usage()
    # See the end of the file for all the option handling

# we assume that if paramiko is not installed, unifi is not in use
try:
    import paramiko
    import socket
    log.d( f'paramiko {paramiko.__version__} loaded from {paramiko.__file__}' )
except ModuleNotFoundError:
    log.d( 'no paramiko library is available' )
    raise


if "UNIFI_SSH_PASSWORD" not in os.environ:
    log.d("no unifi credentials set")
    raise EnvironmentError("Environment variable UNIFI_SSH_PASSWORD not set")
SWITCH_IP = "192.168.11.20"
SWITCH_SSH_USER = "admin"
SWITCH_SSH_PASS = os.environ["UNIFI_SSH_PASSWORD"]


# channel_timeout protects against hangs during SSH channel establishment,
# which paramiko's exec_command(timeout=) does NOT cover.
CHANNEL_TIMEOUT = 30
REBOOT_WAIT = 30     # let the switch's SSH accept auth again after a reboot
REBOOT_RETRIES = 8   # discover() attempts while the switch is booting

def discover(ip=SWITCH_IP, ssh_username=SWITCH_SSH_USER, ssh_password=SWITCH_SSH_PASS, retries = 0):
    """
    Return a UniFi device and connect to it via SSH
    """
    log.d("discovering UniFi devices...")
    client = paramiko.SSHClient()
    client.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    for i in range(retries+1):
        try:
           # channel_timeout protects SSH channel establishment from hanging
           client.connect(hostname=ip, username=ssh_username,
                                password=ssh_password, timeout=10,
                                channel_timeout=CHANNEL_TIMEOUT)
           # Bound a send stalled under TCP retransmit (Linux); paramiko's timeouts
           # guard the reply read, not the send, so a wedged switch would hang ~15min.
           if hasattr(socket, "TCP_USER_TIMEOUT"):
               try:
                   client.get_transport().sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_USER_TIMEOUT, CHANNEL_TIMEOUT * 1000)
               except OSError as e:
                   log.d(f"TCP_USER_TIMEOUT setsockopt failed: {e}")
           log.debug_indent()
           log.d("...", f"connected to {ip} via SSH")
           log.debug_unindent()
           return client
        except Exception as e:
            log.w(f"Failed connecting in SSH to UniFi! {e}{', retrying...' if i != retries else ''}")
            time.sleep(2)

    log.w(f"Failed connecting in SSH to UniFi!")
    return None


class NoneFoundError( RuntimeError ):
    def __init__( self, message = None ):
        super().__init__( message  or  'no UniFi device found' )


class UniFiSwitch(device_hub.device_hub):
    def __init__(self, ip=SWITCH_IP, ssh_username=SWITCH_SSH_USER, ssh_password=SWITCH_SSH_PASS):
        """
        :param ip: IP address of the switch.
        :param ssh_username: SSH username.
        :param ssh_password: SSH password.
        """
        self.ip = ip
        self.username = ssh_username
        self.password = ssh_password

        self.client = discover(self.ip, self.username, self.password)
        if self.client is None:
            raise NoneFoundError()

        # ports 1-4 are PoE, 5-8 are regular ports
        self.POE_PORTS = [1, 2, 3, 4]
        self.REGULAR_PORTS = [5, 6, 7, 8]

        self.mac_port_dict = None

        self.slow_links = {}  # port -> Mbps below 1 Gbps after a --hub-reset reboot; read by the device-map health check
        self._log_port_link_speeds()

    def _init_mac_port_dict(self):
        """
        Initialize mac_port_dict which maps MAC addresses to port numbers
        """
        cmd_out = self._run_command("swctrl mac show")
        self.mac_port_dict = {}

        for line in cmd_out.splitlines()[2:-1]:
            port, vlan, mac, ip = line.split()[:4] # ip is missing sometimes, best to use MAC address
            self.mac_port_dict[mac] = port


    def _get_port_stats(self):
        """
        Get the status of all ports on the switch
        return: a dictionary of port numbers to whether they are up or down
        """
        cmd_out = self._run_command("swctrl poe show")
        port_stats = {}
        for line in cmd_out.splitlines()[5:]:
            port_num = int(line.split()[0])
            is_port_up = line.split()[1]!="Off" # status will be "Auto" if it's enabled
            port_stats[port_num] = is_port_up

        return port_stats

    # Rate column in 'swctrl port show' looks like "1000F" (1000 Mbps full duplex) or "0H" when down
    GIGABIT_MBPS = 1000

    def _get_port_link_info(self):
        """
        Parse 'swctrl port show' into per-port link state and negotiated speed.
        :return: {port_num: {'up': bool, 'speed_mbps': int, 'duplex': str}}
        """
        cmd_out = self._run_command("swctrl port show")
        info = {}
        for line in cmd_out.splitlines():
            parts = line.split()
            if len(parts) < 3 or not parts[0].isdigit():
                continue  # skip headers/separators
            port = int(parts[0])
            link = parts[1]  # admin/phys, e.g. "U/U" (up/up) or "U/D" (up/down)
            rate = parts[2]  # e.g. "1000F", "100F", "0H"
            up = link.split('/')[-1].upper() == 'U'
            m = re.match(r'(\d+)([FH])', rate)
            if m is None:
                log.w(f"UniFi port {port}: unrecognised rate field {rate!r}, skipping")
                continue
            speed = int(m.group(1))
            duplex = {'F': 'full', 'H': 'half'}.get(m.group(2), '')
            info[port] = {'up': up, 'speed_mbps': speed, 'duplex': duplex}
        return info

    def _log_port_link_speeds(self):
        """
        Log the negotiated link speed of every linked port, and flag (as an error) any port
        that came up below 1 Gbps (a common symptom of a bad cable, crimp, or port
        that silently starves the D555 video path of jumbo frames). Returns {port: Mbps} of those slow links.
        """
        try:
            info = self._get_port_link_info()
        except Exception as e:
            log.w(f"could not read UniFi port link speeds: {e}")
            return {}
        slow = {}
        for port, i in sorted(info.items()):
            if not i['up']:
                continue
            msg = f"UniFi port {port} link: {i['speed_mbps']} Mbps {i['duplex']}".rstrip()
            if i['speed_mbps'] < self.GIGABIT_MBPS:
                log.e(f"{msg} -- below 1 Gbps! suspect cable/port/crimp on this link")
                slow[port] = i['speed_mbps']
            else:
                log.d(msg)
        return slow

    def get_name(self):
        """
        :return: name of the switch
        """
        return "UniFi Switch"

    def connect(self, reset=False, retries=0):
        if self.client is None:
            self.client = discover(self.ip, self.username, self.password, retries=retries)

        if reset and self.client is not None:
            # --hub-reset: reboot the switch (like the Acroname) to clear a wedged CLI
            self._reboot()

    def _reboot(self):
        """
        Reboot the switch and wait for its SSH to accept connections again.
        """
        log.d("rebooting UniFi switch...")
        try:
            self.client.exec_command("reboot", timeout=10)
        except Exception:
            pass  # the connection drops as the switch goes down
        self.disconnect()
        time.sleep(REBOOT_WAIT)
        self.client = discover(self.ip, self.username, self.password, retries=REBOOT_RETRIES)
        if self.client is None:
            raise RuntimeError("UniFi switch did not come back after reboot")
        self.slow_links = self._log_port_link_speeds()  # the links the tests will run on

    def is_connected(self):
        if self.client is None:
            return False
        # if the client exists, make sure the connection is open
        transport = self.client.get_transport()
        return transport is not None and transport.is_active()

    def disconnect(self):
        if self.client:
            self.client.close()
            self.client = None

    def all_ports(self):
        """
        :return: a list of all PoE ports on the switch
        """
        return self.POE_PORTS

    def ports(self):
        """
        :return: a list of all PoE ports that are currently enabled
        """
        return [port for port, is_on in self._get_port_stats().items() if is_on and port in self.all_ports()]

    def is_port_enabled(self, port):
        return port in self.ports()

    def port_state(self, port):
        """
        Get the state of a port
        :param port: port number
        :return: "enabled" if the port is enabled, "disabled" otherwise
        """
        return "enabled" if self.is_port_enabled(port) else "disabled"

    def _run_command(self, command, timeout=CHANNEL_TIMEOUT, retries=1):
        """
        Run a command on the switch.
        exec_command(timeout=) + settimeout protect the read/write phase.
        :param command: the command to run
        :param timeout: seconds to wait for a response before retrying
        :param retries: number of times to retry on timeout before raising TimeoutError
        :return: the output of the command
        """
        for attempt in range(retries + 1):
            if not self.is_connected():
                log.w( f"SSH not connected, reconnecting (attempt {attempt + 1}/{retries + 1})..." )
                self._reconnect()
            stdin = stdout = stderr = None
            try:
                stdin, stdout, stderr = self.client.exec_command(command, timeout=timeout)
                stdout.channel.settimeout(timeout)
                stderr.channel.settimeout(timeout)
                out = stdout.read().decode().strip()
                err = stderr.read().decode().strip()
            except (socket.timeout, socket.error, EOFError, paramiko.SSHException, OSError) as e:
                log.w(f"Command '{command}' failed: {e}")
                try:
                    for s in (stdin, stdout, stderr):
                        if s is not None:
                            s.close()
                except Exception:
                    pass
                self._reconnect()
                if attempt < retries:
                    log.w(f"Retrying ({attempt + 1}/{retries})...")
                    continue
                # Raise TimeoutError only for actual timeouts; use RuntimeError for other SSH/socket failures
                if isinstance(e, socket.timeout):
                    raise TimeoutError(f"Command '{command}' timed out after {retries + 1} attempts") from e
                raise RuntimeError(f"Command '{command}' failed after {retries + 1} attempts: {e}") from e
            if err:
                log.f(f"Error running command '{command}': {err}")
            return out

    def _reconnect(self):
        """
        Close existing SSH connection and establish a new one.
        """
        self.disconnect()
        self.connect(retries=2)
        if self.client is None:
            raise RuntimeError("Failed to reconnect to UniFi switch")

    def enable_ports(self, ports=None, disable_other_ports=False, sleep_on_change=0):
        log.d(f"Enabling ports {ports if ports is not None else 'all'} on Unifi Switch"
              f"{', disabling other ports' if disable_other_ports else ''}")
        if ports is None:
            ports = self.all_ports()

        if disable_other_ports:
            other_ports = set(self.all_ports()) - set([int(p) for p in ports])
            self.disable_ports(list(other_ports), sleep_on_change)

        if not ports:  # ports is []
            return True
        ports_str = ','.join(map(str, ports))
        cmd = f"swctrl poe set auto id {ports_str}"  # cmd should be able to get multiple ports at once
        self._run_command(cmd)

        if sleep_on_change:
            time.sleep(sleep_on_change)
        return True

    def disable_ports(self, ports=None, sleep_on_change=0):
        log.d(f"Disabling ports {ports if ports is not None else 'all'} on Unifi Switch")
        if ports is None:
            ports = self.all_ports()

        if any(port not in self.POE_PORTS for port in ports):
            log.w("Attempted to disable a non-poe port! ignoring.")
            ports = [port for port in ports if port in self.POE_PORTS]

        if not ports:  # ports is []
            return True
        ports_str = ','.join(map(str, ports))
        cmd = f"swctrl poe set off id {ports_str}"
        self._run_command(cmd)

        if sleep_on_change:
            time.sleep(sleep_on_change)
        return True

    def get_port_by_location(self, mac_address):
        """
        Get the port number of a device connected to the switch
        Since this isn't usb, we use MAC address ("network location")
        :param mac_address: MAC address of the device
        :return: port number
        """
        if self.mac_port_dict is None:
            self._init_mac_port_dict()
        return self.mac_port_dict[mac_address]


# Example usage:
if __name__ == '__main__':
    unifi = UniFiSwitch()

    for opt,arg in opts:
        ports = None if not arg else [int(x) for x in arg.split(",")]
        if opt in ('--enable'):
            unifi.connect()
            unifi.enable_ports(ports)   # so ports() will return all
        elif opt in ('--disable'):
            unifi.connect()
            unifi.disable_ports(ports)
        elif opt in ('--recycle'):
            unifi.connect()
            unifi.enable_ports(ports)   # so ports() will return all
            unifi.recycle_ports(ports)
        elif opt in ('--reset'):
            unifi.connect( reset = True )
        elif opt in ('--status'):
            unifi.connect()
            port_status = unifi._get_port_stats()
            for port, status in port_status.items():
                print(f"Port {port}: {'enabled' if status else 'disabled'}")