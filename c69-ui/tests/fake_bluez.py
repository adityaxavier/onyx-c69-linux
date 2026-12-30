# SPDX-License-Identifier: GPL-2.0-only
"""A stand-in for bluetoothd on a private D-Bus. Needs dbus-next.
Prints the calls it gets, one per line."""
import asyncio, sys
from dbus_next import Message
from dbus_next.aio import MessageBus
from dbus_next.constants import PropertyAccess
from dbus_next.service import ServiceInterface, dbus_property, method

BASE = "/org/bluez/hci0"
agent = None


def log(*a):
    print(*a, flush=True)


class Device(ServiceInterface):
    def __init__(self, bus, name, address, icon, rssi, ask=None, fail=None):
        super().__init__("org.bluez.Device1")
        self.bus, self.v = bus, dict(Alias=name, Address=address, Icon=icon,
                                     Paired=False, Connected=False,
                                     Trusted=False, RSSI=rssi)
        self.ask, self.fail = ask, fail
        self.path = BASE + "/dev_" + address.replace(":", "_")

    def set(self, **kw):
        self.v.update(kw)
        self.emit_properties_changed(kw)

    @dbus_property(PropertyAccess.READ)
    def Alias(self) -> "s": return self.v["Alias"]
    @dbus_property(PropertyAccess.READ)
    def Address(self) -> "s": return self.v["Address"]
    @dbus_property(PropertyAccess.READ)
    def Icon(self) -> "s": return self.v["Icon"]
    @dbus_property(PropertyAccess.READ)
    def Paired(self) -> "b": return self.v["Paired"]
    @dbus_property(PropertyAccess.READ)
    def Connected(self) -> "b": return self.v["Connected"]
    @dbus_property(PropertyAccess.READ)
    def RSSI(self) -> "n": return self.v["RSSI"]
    @dbus_property()
    def Trusted(self) -> "b": return self.v["Trusted"]
    @Trusted.setter
    def Trusted(self, on: "b"):
        log("trusted", self.v["Alias"], on)
        self.v["Trusted"] = on

    async def pair(self):
        """Returns the name of an error, or None."""
        log("pair", self.v["Alias"])
        if self.fail:
            await asyncio.sleep(.3)
            return self.fail
        what, sig, args = self.ask
        r = await self.bus.call(Message(
            destination=agent[0], path=agent[1], interface="org.bluez.Agent1",
            member=what, signature="o" + sig, body=[self.path, *args]))
        log("answer", what, r.error_name or "yes")
        if r.error_name:
            return "AuthenticationCanceled"
        if what == "DisplayPasskey":
            await asyncio.sleep(1.5)  # someone types the code
            await self.bus.call(Message(
                destination=agent[0], path=agent[1],
                interface="org.bluez.Agent1", member="Cancel"))
        self.set(Paired=True)

    @method()
    async def Connect(self):
        log("connect", self.v["Alias"])
        await asyncio.sleep(.2)
        self.set(Connected=True)

    @method()
    def Disconnect(self):
        log("disconnect", self.v["Alias"])
        self.set(Connected=False)


class Adapter(ServiceInterface):
    def __init__(self, bus):
        super().__init__("org.bluez.Adapter1")
        self.bus, self.on, self.scan, self.seen = bus, False, False, False
        self.shown, self.devices = False, {}

    @dbus_property(PropertyAccess.READ)
    def Alias(self) -> "s": return "c69"
    @dbus_property(PropertyAccess.READ)
    def Address(self) -> "s": return "02:00:69:12:34:56"
    @dbus_property()
    def Powered(self) -> "b": return self.on
    @Powered.setter
    def Powered(self, v: "b"):
        log("powered", v)
        self.on = v
        self.emit_properties_changed({"Powered": v})
    @dbus_property()
    def Discoverable(self) -> "b": return self.shown
    @Discoverable.setter
    def Discoverable(self, v: "b"):
        log("discoverable", v)
        self.shown = v
        self.emit_properties_changed({"Discoverable": v})
    @dbus_property()
    def DiscoverableTimeout(self) -> "u": return 180
    @DiscoverableTimeout.setter
    def DiscoverableTimeout(self, v: "u"): pass
    @dbus_property(PropertyAccess.READ)
    def Discovering(self) -> "b": return self.scan

    @method()
    def StartDiscovery(self):
        log("search on")
        self.scan = True
        self.emit_properties_changed({"Discovering": True})
        if self.seen:
            return
        self.seen = True
        for d in (Device(self.bus, "Page turner", "11:11:11:11:11:01",
                         "input-keyboard", -50,
                         ("DisplayPasskey", "uq", [42317, 0])),
                  Device(self.bus, "Kim\u2019s phone", "11:11:11:11:11:02",
                         "phone", -70, ("RequestConfirmation", "u", [908])),
                  Device(self.bus, "Far speaker", "11:11:11:11:11:03",
                         "audio-card", -95, fail="ConnectionAttemptFailed")):
            self.devices[d.path] = d
            self.bus.export(d.path, d)

    @method()
    def StopDiscovery(self):
        log("search off")
        self.scan = False
        self.emit_properties_changed({"Discovering": False})

    @method()
    def RemoveDevice(self, path: "o"):
        log("forget", self.devices[path].v["Alias"])
        self.bus.unexport(path)


class Agents(ServiceInterface):
    def __init__(self, bus, devices):
        super().__init__("org.bluez.AgentManager1")
        self.bus, self.devices = bus, devices
        bus.add_message_handler(self.sender)

    def sender(self, m):
        global agent
        if m.member == "RegisterAgent":
            agent = (m.sender, m.body[0])
            log("agent", m.body[1])
        if m.member == "Pair":
            asyncio.ensure_future(self.pair(m))
            return True

    async def pair(self, m):
        # By hand: dbus-next never answers when a method that waits fails.
        e = await self.devices[m.path].pair()
        await self.bus.send(
            Message.new_error(m, "org.bluez.Error." + e, "Page Timeout") if e
            else Message.new_method_return(m))

    @method()
    def RegisterAgent(self, path: "o", can: "s"): pass


async def main(address):
    bus = await MessageBus(bus_address=address).connect()
    adapter = Adapter(bus)
    bus.export("/org/bluez", Agents(bus, adapter.devices))
    bus.export(BASE, adapter)
    await bus.request_name("org.bluez")
    log("ready")
    try:
        await bus.wait_for_disconnect()
    except EOFError:  # the bus went away, as the test wants
        pass


asyncio.run(main(sys.argv[1]))
