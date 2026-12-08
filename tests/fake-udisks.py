# A pretend UDisks2 for screenshots in the sandbox (tests/mount-shots.sh): two
# NTFS partitions and an ext4 one, none mounted. Mount answers "not authorized"
# like a system with no password window, so nothing is ever mounted.
import dbus, dbus.service, dbus.mainloop.glib
from gi.repository import GLib

UD = "org.freedesktop.UDisks2"
def ay(s): return dbus.ByteArray(s.encode() + b"\0")
def block(dev, label, fstype, uuid, size, ptype, pname):
    return {
        UD + ".Block": {"Device": ay(dev), "IdUsage": "filesystem", "IdType": fstype, "IdLabel": label,
                        "IdUUID": uuid, "Size": dbus.UInt64(size), "HintIgnore": False, "HintName": "",
                        "Drive": dbus.ObjectPath("/org/freedesktop/UDisks2/drives/Disk"),
                        "Configuration": dbus.Array([], signature="(sa{sv})")},
        UD + ".Filesystem": {"MountPoints": dbus.Array([], signature="ay")},
        UD + ".Partition": {"Type": ptype, "Name": pname, "UUID": uuid + "-p"},
    }
BD = "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7"
OBJS = {
    "/org/freedesktop/UDisks2/drives/Disk": {UD + ".Drive": {"Removable": False, "ConnectionBus": ""}},
    "/org/freedesktop/UDisks2/block_devices/sdb1": block("/dev/sdb1", "Novo Volume", "ntfs", "141451CE2062E59D", 512 * 2**30, BD, "Basic data partition"),
    "/org/freedesktop/UDisks2/block_devices/sdb2": block("/dev/sdb2", "", "ntfs", "0A1B2C3D4E5F6071", 160 * 2**30, BD, "Basic data partition"),
    "/org/freedesktop/UDisks2/block_devices/sdc1": block("/dev/sdc1", "Dados Linux", "ext4", "ad6528f4-7731-4ee1-bfd5-b14bd3e3096a", 1000 * 2**30, "0fc63daf-8483-4772-8e79-3d69d8477de4", ""),
}

class Manager(dbus.service.Object):
    @dbus.service.method("org.freedesktop.DBus.ObjectManager", out_signature="a{oa{sa{sv}}}")
    def GetManagedObjects(self):
        return OBJS

class Fs(dbus.service.Object):
    @dbus.service.method(UD + ".Filesystem", in_signature="a{sv}", out_signature="s")
    def Mount(self, opts):
        raise dbus.exceptions.DBusException("Not authorized to perform operation", name=UD + ".Error.NotAuthorized")

    @dbus.service.method(UD + ".Block", in_signature="(sa{sv})a{sv}")
    def AddConfigurationItem(self, item, opts):
        raise dbus.exceptions.DBusException("Not authorized to perform operation", name=UD + ".Error.NotAuthorized")

dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.bus.BusConnection(__import__("os").environ["DBUS_SYSTEM_BUS_ADDRESS"])
name = dbus.service.BusName(UD, bus)
Manager(bus, "/org/freedesktop/UDisks2")
for p in OBJS:
    if "block_devices" in p:
        Fs(bus, p)
GLib.MainLoop().run()
