"""Release-shaped Shill, powerd, BlueZ and Floss service fixtures on a private bus."""
import asyncio
import os
import socket
import sys
import xml.etree.ElementTree
from dbus_next import Variant, Message, MessageType, PropertyAccess
from dbus_next.aio import MessageBus
from dbus_next.service import ServiceInterface, method, signal, dbus_property


def v(signature, value):
    return Variant(signature, value)


WIFI = '/device/wlan0'
NETWORK = '/service/wifi1'
ADDRESS = '11:22:33:44:55:66'
BLUEZ_DEVICE = '/org/bluez/hci0/dev_11_22_33_44_55_66'
CLASSIC_DEVICE = '/org/bluez/hci0/dev_AA_BB_CC_DD_EE_01'
SERVICE = BLUEZ_DEVICE + '/service0001'
CHAR = SERVICE + '/char0002'
UUID = '0000180d-0000-1000-8000-00805f9b34fb'
CHAR_UUID = '00002a37-0000-1000-8000-00805f9b34fb'
# The device of bluetooth_gatt_tests.c, which is there once its service is scanned for.
INSTANCES_UUID = '00001234-0000-1000-8000-00805f9b34fb'
INSTANCES_ADDRESS = '11:22:33:44:55:77'
INSTANCES_DEVICE = '/org/bluez/hci0/dev_11_22_33_44_55_77'


class ShillObject(ServiceInterface):
    def __init__(self, name, properties):
        super().__init__('org.chromium.flimflam.' + name)
        self.properties = properties

    @method()
    def GetProperties(self) -> 'a{sv}':
        return self.properties

    @signal()
    def PropertyChanged(self, name, value) -> 'sv':
        return [name, value]

    def update(self, key, value):
        self.properties[key] = value
        self.PropertyChanged(key, value)


class Device(ShillObject):
    def __init__(self):
        super().__init__('Device', {'Type': v('s', 'wifi'), 'Interface': v('s', 'wlan0'),
                                   'Address': v('s', '00:11:22:33:44:55'), 'Powered': v('b', True),
                                   'Scanning': v('b', False), 'SelectedService': v('o', '/')})


class Network(ShillObject):
    def __init__(self, device):
        super().__init__('Service', {'Type': v('s', 'wifi'), 'Name': v('s', 'TunkiTest'),
                                    'WiFi.HexSSID': v('s', '54756E6B6954657374'), 'WiFi.BSSID': v('s', ADDRESS),
                                    'WiFi.Frequency': v('q', 5955), 'WiFi.SignalStrengthRssi': v('i', -42),
                                    'Security': v('s', 'wpa2+wpa3'), 'SecurityClass': v('s', 'psk'),
                                    'State': v('s', 'idle'), 'Visible': v('b', True), 'Device': v('o', WIFI)})
        self.device = device

    @method()
    def SetProperty(self, name: 's', value: 'v'):
        self.update(name, value)

    @method()
    def Connect(self):
        self.device.update('SelectedService', v('o', NETWORK))
        self.update('State', v('s', 'association'))
        asyncio.get_running_loop().call_later(.1, self.update, 'State', v('s', 'online'))

    @method()
    def Disconnect(self):
        self.device.update('SelectedService', v('o', '/'))
        self.update('State', v('s', 'idle'))


class Manager(ShillObject):
    def __init__(self, device):
        super().__init__('Manager', {'Devices': v('ao', [WIFI]), 'Services': v('ao', [NETWORK])})
        self.device = device

    @method()
    def RequestScan(self, technology: 's'):
        assert technology == 'wifi'
        self.device.update('Scanning', v('b', True))
        asyncio.get_running_loop().call_later(.15, self.device.update, 'Scanning', v('b', False))

    @method()
    def EnableTechnology(self, technology: 's'):
        self.device.update('Powered', v('b', True))

    @method()
    def DisableTechnology(self, technology: 's'):
        self.device.update('Powered', v('b', False))


class AshURL(ServiceInterface):
    def __init__(self):
        super().__init__('org.chromium.UrlHandlerServiceInterface')

    @method()
    def OpenUrl(self, url: 's'):
        assert url == 'https://example.invalid/tunki-smoke'


class Power(ServiceInterface):
    def __init__(self):
        super().__init__('org.chromium.PowerManager')

    @method()
    def GetPowerSupplyProperties(self) -> 'ay':
        import struct
        return bytes([0x70, 2, 0x78, 2, 0x39]) + struct.pack('<d', 67.0)


class BlueZAdapter(ServiceInterface):
    def __init__(self, device, classic=None, bus=None):
        super().__init__('org.bluez.Adapter1')
        self.device, self.classic, self.bus = device, classic, bus
        self.transport, self.alias, self.discoverable = 'auto', 'Fixture', False

    @dbus_property(access=PropertyAccess.READ)
    def Address(self) -> 's':
        return '00:AA:01:00:00:23'

    @dbus_property(access=PropertyAccess.READ)
    def Class(self) -> 'u':
        return 0x6C010C

    @dbus_property()
    def Alias(self) -> 's':
        return self.alias

    @Alias.setter
    def Alias(self, value: 's'):
        self.alias = value
        self.emit_properties_changed({'Alias': value})

    @dbus_property()
    def Discoverable(self) -> 'b':
        return self.discoverable

    @Discoverable.setter
    def Discoverable(self, value: 'b'):
        self.discoverable = value
        self.emit_properties_changed({'Discoverable': value})

    @dbus_property(access=PropertyAccess.READ)
    def Powered(self) -> 'b':
        return True

    @method()
    def SetDiscoveryFilter(self, values: 'a{sv}'):
        self.transport = values['Transport'].value
        assert self.transport in ('le', 'bredr')
        if 'UUIDs' in values and values['UUIDs'].value == [INSTANCES_UUID]:
            BlueZInstances(self.bus)

    @method()
    def StartDiscovery(self):
        if self.transport == 'le':
            asyncio.get_running_loop().call_later(.1, self.device.emit_properties_changed, {'RSSI': -43})
        else:
            asyncio.get_running_loop().call_later(.1, self.classic.emit_properties_changed, {'RSSI': -51})

    @method()
    def RemoveDevice(self, path: 'o'):
        assert path == CLASSIC_DEVICE
        self.bus.unexport(path)

    @method()
    def StopDiscovery(self):
        pass


class BlueZDevice(ServiceInterface):
    def __init__(self):
        super().__init__('org.bluez.Device1')
        self.connected = False

    @dbus_property(access=PropertyAccess.READ)
    def Address(self) -> 's':
        return ADDRESS

    @dbus_property(access=PropertyAccess.READ)
    def Name(self) -> 's':
        return 'BlueZ fixture'

    @dbus_property(access=PropertyAccess.READ)
    def RSSI(self) -> 'n':
        return -43

    @dbus_property(access=PropertyAccess.READ)
    def UUIDs(self) -> 'as':
        return [UUID]

    @dbus_property(access=PropertyAccess.READ)
    def Connected(self) -> 'b':
        return self.connected

    @dbus_property(access=PropertyAccess.READ)
    def ServicesResolved(self) -> 'b':
        return self.connected

    @method()
    def Connect(self):
        self.connected = True
        self.emit_properties_changed({'Connected': True, 'ServicesResolved': True})

    @method()
    def Disconnect(self):
        self.connected = False
        self.emit_properties_changed({'Connected': False, 'ServicesResolved': False})


class Rejected(Exception):
    pass


class BlueZManagers:
    """The pairing agent and the service records that a program registered, and who it was."""
    def __init__(self, bus):
        self.bus, self.sender, self.agent = bus, None, None
        bus.add_message_handler(self.track)

    def track(self, message):
        if message.message_type == MessageType.METHOD_CALL and message.interface in ('org.bluez.AgentManager1', 'org.bluez.ProfileManager1'):
            self.sender = message.sender

    async def ask(self, member, signature='o', *values):
        reply = await self.bus.call(Message(destination=self.sender, path=self.agent, interface='org.bluez.Agent1', member=member,
                                            signature=signature, body=[CLASSIC_DEVICE, *values] if signature else []))
        if reply.message_type != MessageType.METHOD_RETURN:
            assert reply.error_name == 'org.bluez.Error.Rejected', reply.body
            raise Rejected
        return reply.body


class BlueZAgentManager(ServiceInterface):
    def __init__(self, managers):
        super().__init__('org.bluez.AgentManager1')
        self.managers = managers

    @method()
    def RegisterAgent(self, path: 'o', capability: 's'):
        assert self.managers.agent is None and capability == 'KeyboardDisplay'
        self.managers.agent = path


class BlueZProfileManager(ServiceInterface):
    def __init__(self):
        super().__init__('org.bluez.ProfileManager1')
        self.profiles = {}

    @method()
    def RegisterProfile(self, path: 'o', uuid: 's', options: 'a{sv}'):
        # Nothing for BlueZ to listen on: that is the program's to do.
        assert path not in self.profiles and set(options) == {'ServiceRecord', 'Role'} and options['Role'].value == 'server'
        record = xml.etree.ElementTree.fromstring(options['ServiceRecord'].value.split('?>', 1)[1])
        values = {attribute.get('id'): attribute[0] for attribute in record}
        assert record.tag == 'record' and set(values) == {'0x0001', '0x0004', '0x0100'}
        assert [item.get('value') for item in values['0x0001'].iter('uuid')] == ['0x1101']
        assert [(item.tag, item.get('value')) for item in values['0x0004'].iter() if item.tag != 'sequence'] == [('uuid', '0x0100'), ('uuid', '0x0003'), ('uint8', '0x03')]
        assert values['0x0100'].get('encoding') == 'hex' and bytes.fromhex(values['0x0100'].get('value')) == b'A<&"> B'
        self.profiles[path] = uuid

    @method()
    def UnregisterProfile(self, path: 'o'):
        del self.profiles[path]


class BlueZClassicDevice(ServiceInterface):
    def __init__(self, managers):
        super().__init__('org.bluez.Device1')
        self.managers, self.connected, self.connects = managers, False, 0
        managers.bus.add_message_handler(self.answer)
        # What bluetooth_classic_tests.c pairs through, in order.
        self.steps = [self.confirm, self.pin, self.pin, self.passkey, self.passkey, self.authorize, self.display_passkey, self.display_pin,
                      self.withdraw, self.confirm, self.confirm]

    def answer(self, message):
        """Answers what may fail: the library logs an error that a method raises as if it were a fault."""
        if message.message_type != MessageType.METHOD_CALL or message.path != CLASSIC_DEVICE or message.interface != self.name:
            return None
        if message.member == 'Pair':
            asyncio.create_task(self.pair(message))
            return True
        if message.member == 'Connect':
            self.connects += 1
            if self.connects == 1:
                return Message.new_error(message, 'org.bluez.Error.NotAvailable', 'No profile')
        return None

    async def pair(self, message):
        try:
            await self.steps.pop(0)()
            reply = Message.new_method_return(message)
        except Rejected:
            reply = Message.new_error(message, 'org.bluez.Error.AuthenticationRejected', 'Rejected')
        await self.managers.bus.send(reply)

    async def confirm(self):
        await self.managers.ask('RequestConfirmation', 'ou', 123456)

    async def pin(self):
        assert await self.managers.ask('RequestPinCode') == ['0000']

    async def passkey(self):
        assert await self.managers.ask('RequestPasskey') == [4321]

    async def authorize(self):
        await self.managers.ask('RequestAuthorization')

    async def display_passkey(self):
        for entered in range(3):
            await self.managers.ask('DisplayPasskey', 'ouq', 42, entered)

    async def display_pin(self):
        await self.managers.ask('DisplayPinCode', 'os', '9876')

    async def withdraw(self):
        request = asyncio.create_task(self.managers.ask('RequestPinCode'))
        await asyncio.sleep(.3)
        assert not request.done()
        await self.managers.ask('Cancel', '')
        await request

    @dbus_property(access=PropertyAccess.READ)
    def Address(self) -> 's':
        return 'AA:BB:CC:DD:EE:01'

    @dbus_property(access=PropertyAccess.READ)
    def Name(self) -> 's':
        return 'Classic fixture'

    @dbus_property(access=PropertyAccess.READ)
    def Class(self) -> 'u':
        return 0x240404

    @dbus_property(access=PropertyAccess.READ)
    def RSSI(self) -> 'n':
        return -51

    @dbus_property(access=PropertyAccess.READ)
    def UUIDs(self) -> 'as':
        return ['00001101-0000-1000-8000-00805f9b34fb']

    @dbus_property(access=PropertyAccess.READ)
    def Paired(self) -> 'b':
        return False

    @dbus_property(access=PropertyAccess.READ)
    def Connected(self) -> 'b':
        return self.connected

    @method()
    def Pair(self):
        raise NotImplementedError  # answered above

    @method()
    def Connect(self):
        self.connected = True
        self.emit_properties_changed({'Connected': True})

    @method()
    def Disconnect(self):
        self.connected = False
        self.emit_properties_changed({'Connected': False})


class BlueZService(ServiceInterface):
    def __init__(self):
        super().__init__('org.bluez.GattService1')

    @dbus_property(access=PropertyAccess.READ)
    def UUID(self) -> 's':
        return UUID


class BlueZCharacteristic(ServiceInterface):
    def __init__(self):
        super().__init__('org.bluez.GattCharacteristic1')
        self.value = bytes([1, 2, 3])

    @dbus_property(access=PropertyAccess.READ)
    def UUID(self) -> 's':
        return CHAR_UUID

    @dbus_property(access=PropertyAccess.READ)
    def Flags(self) -> 'as':
        return ['read', 'write', 'write-without-response', 'notify']

    @dbus_property(access=PropertyAccess.READ)
    def MTU(self) -> 'q':
        return 128

    @dbus_property(access=PropertyAccess.READ)
    def Value(self) -> 'ay':
        return self.value

    @method()
    def ReadValue(self, options: 'a{sv}') -> 'ay':
        return self.value

    @method()
    def WriteValue(self, data: 'ay', options: 'a{sv}'):
        self.value = data

    @method()
    def StartNotify(self):
        asyncio.get_running_loop().call_later(.1, self.emit_properties_changed, {'Value': self.value})

    @method()
    def StopNotify(self):
        pass


class BlueZInstances:
    """A device with several attributes of one kind."""
    def __init__(self, bus):
        self.bus = bus
        self.device = BlueZInstancesDevice(self)
        first, second, battery = (INSTANCES_DEVICE + name for name in ('/service0001', '/service0010', '/service0020'))
        self.attributes = {
            first: BlueZInstanceService(INSTANCES_UUID, True, [battery]),
            first + '/char0002': BlueZInstance(first, ['read', 'notify']),
            first + '/char0002/desc0004': BlueZInstanceDescriptor(first + '/char0002', '2901'),
            first + '/char0002/desc0005': BlueZInstanceDescriptor(first + '/char0002', '2902'),
            first + '/char0006': BlueZInstance(first, ['read', 'write', 'write-without-response'], self.written),
            second: BlueZInstanceService(INSTANCES_UUID, True, []),
            battery: BlueZInstanceService('0000180f-0000-1000-8000-00805f9b34fb', False, []),
        }
        self.failing = first + '/char0006'
        bus.export(INSTANCES_DEVICE, self.device)
        for path, attribute in self.attributes.items():
            bus.export(path, attribute)
        bus.add_message_handler(self.answer)

    def answer(self, message):
        """Fails a read as BlueZ does: the library logs an error that a method raises as if it were a fault."""
        if message.message_type != MessageType.METHOD_CALL or message.path != self.failing or message.member != 'ReadValue':
            return None
        offset = message.body[0]['offset'].value if message.body[0] else 0
        if offset == 0:
            return Message.new_error(message, 'org.bluez.Error.NotAuthorized', 'Read not authorized')
        return Message.new_error(message, 'org.bluez.Error.Failed', 'Operation failed with ATT error: 0x81')

    def written(self, value, options):
        # The program's writes, in order. Then one that has the first characteristic notify, and one that changes the database.
        first = INSTANCES_DEVICE + '/service0001/char0002'
        if value == bytes([0xFE]):
            self.attributes[first].emit_properties_changed({'Value': bytes([5, 6])})
        elif value == bytes([0xFF]):
            self.bus.unexport(first + '/desc0004')
        elif options['type'].value == 'command':
            assert 'offset' not in options and value == bytes([self.attributes[self.failing].writes])
        else:
            assert options['offset'].value == 3 and value == bytes([7])

    async def gone(self):
        await asyncio.sleep(.05)
        self.bus.remove_message_handler(self.answer)
        for path in reversed([INSTANCES_DEVICE, *self.attributes]):
            self.bus.unexport(path)


class BlueZInstancesDevice(ServiceInterface):
    def __init__(self, instances):
        super().__init__('org.bluez.Device1')
        self.instances, self.connected = instances, False

    @dbus_property(access=PropertyAccess.READ)
    def Address(self) -> 's':
        return INSTANCES_ADDRESS

    @dbus_property(access=PropertyAccess.READ)
    def AddressType(self) -> 's':
        return 'random'

    @dbus_property(access=PropertyAccess.READ)
    def Connected(self) -> 'b':
        return self.connected

    @dbus_property(access=PropertyAccess.READ)
    def ServicesResolved(self) -> 'b':
        return self.connected

    @method()
    def Connect(self):
        self.connected = True
        self.emit_properties_changed({'Connected': True, 'ServicesResolved': True})

    @method()
    def Disconnect(self):
        self.connected = False
        self.emit_properties_changed({'Connected': False, 'ServicesResolved': False})
        asyncio.create_task(self.instances.gone())


class BlueZInstanceService(ServiceInterface):
    def __init__(self, uuid, primary, includes):
        super().__init__('org.bluez.GattService1')
        self.uuid, self.primary, self.includes = uuid, primary, includes

    @dbus_property(access=PropertyAccess.READ)
    def UUID(self) -> 's':
        return self.uuid

    @dbus_property(access=PropertyAccess.READ)
    def Primary(self) -> 'b':
        return self.primary

    @dbus_property(access=PropertyAccess.READ)
    def Includes(self) -> 'ao':
        return self.includes


class BlueZInstance(ServiceInterface):
    def __init__(self, service, flags, written=None):
        super().__init__('org.bluez.GattCharacteristic1')
        self.service, self.flags, self.written, self.writes, self.notifying = service, flags, written, 0, False

    @dbus_property(access=PropertyAccess.READ)
    def UUID(self) -> 's':
        return CHAR_UUID

    @dbus_property(access=PropertyAccess.READ)
    def Service(self) -> 'o':
        return self.service

    @dbus_property(access=PropertyAccess.READ)
    def Flags(self) -> 'as':
        return self.flags

    @dbus_property(access=PropertyAccess.READ)
    def Value(self) -> 'ay':
        return bytes([1, 2, 3])

    @method()
    def ReadValue(self, options: 'a{sv}') -> 'ay':
        value = bytes([1, 2, 3])[options['offset'].value if 'offset' in options else 0:]
        # Announced as a notification is.
        self.emit_properties_changed({'Value': value})
        return value

    @method()
    def WriteValue(self, data: 'ay', options: 'a{sv}'):
        self.written(data, options)
        self.writes += 1

    @method()
    def StartNotify(self):
        assert not self.notifying
        self.notifying = True

    @method()
    def StopNotify(self):
        assert self.notifying
        self.notifying = False


class BlueZInstanceDescriptor(ServiceInterface):
    def __init__(self, characteristic, uuid):
        super().__init__('org.bluez.GattDescriptor1')
        self.characteristic, self.uuid = characteristic, f'0000{uuid}-0000-1000-8000-00805f9b34fb'

    @dbus_property(access=PropertyAccess.READ)
    def UUID(self) -> 's':
        return self.uuid

    @dbus_property(access=PropertyAccess.READ)
    def Characteristic(self) -> 'o':
        return self.characteristic

    @method()
    def ReadValue(self, options: 'a{sv}') -> 'ay':
        return b'Name'


class BlueZCentral:
    """What bluetooth_gatt_tests.c is asked by a central, once it has published a service that includes another."""
    def __init__(self, bus, device, sender, root):
        self.bus, self.device, self.sender, self.root = bus, device, sender, root
        self.values = asyncio.Queue()

    async def call(self, path, interface, member, signature='', *body):
        return await self.bus.call(Message(destination=self.sender, path=path, interface=interface, member=member, signature=signature, body=list(body)))

    async def ask(self, path, member, *body, kind='Characteristic', signature=None):
        signature = signature if signature is not None else 'a{sv}' if len(body) == 1 else 'aya{sv}' if body else ''
        return await self.call(path, f'org.bluez.Gatt{kind}1', member, signature, *body)

    def heard(self, message):
        if message.message_type == MessageType.SIGNAL and message.sender == self.sender and message.member == 'PropertiesChanged':
            self.values.put_nowait((message.path, message.body[1]['Value'].value))

    async def objects(self):
        reply = await self.call(self.root, 'org.freedesktop.DBus.ObjectManager', 'GetManagedObjects')
        assert reply.message_type == MessageType.METHOD_RETURN, reply.body
        return {path: {name: {key: value.value for key, value in values.items()} for name, values in interfaces.items()} for path, interfaces in reply.body[0].items()}

    async def run(self, objects):
        assert all(path.startswith(self.root + '/') for path in objects)
        services = [self.root + '/service0', self.root + '/service1']
        assert objects[services[0]]['org.bluez.GattService1'] == {'UUID': '0000180f-0000-1000-8000-00805f9b34fb', 'Primary': False}
        assert objects[services[1]]['org.bluez.GattService1'] == {'UUID': INSTANCES_UUID, 'Primary': True, 'Includes': [services[0]]}
        one, two, secret = (services[1] + f'/char{index}' for index in range(3))
        for path, flags in ((one, {'read', 'write', 'notify'}), (two, {'indicate'}), (secret, {'encrypt-read', 'encrypt-authenticated-write', 'authorize'})):
            values = objects[path]['org.bluez.GattCharacteristic1']
            assert values['UUID'] == CHAR_UUID and values['Service'] == services[1] and set(values['Flags']) == flags, values
            assert ('NotifyAcquired' in values) == (path != secret)
        described = objects[one + '/desc0']['org.bluez.GattDescriptor1']
        assert described == {'UUID': '00002901-0000-1000-8000-00805f9b34fb', 'Characteristic': one, 'Flags': ['read']}

        options = {'device': v('o', BLUEZ_DEVICE), 'link': v('s', 'LE'), 'mtu': v('q', 100)}
        reply = await self.ask(one, 'ReadValue', {**options, 'offset': v('q', 1)})
        assert reply.message_type == MessageType.METHOD_RETURN and reply.body == [bytes([2, 3])], reply.body
        reply = await self.ask(one + '/desc0', 'ReadValue', options, kind='Descriptor')
        assert reply.message_type == MessageType.METHOD_RETURN and reply.body == [b'Rate'], reply.body
        # Not asked of the program.
        reply = await self.ask(one, 'WriteValue', bytes(), {**options, 'prepare-authorize': v('b', True)})
        assert reply.message_type == MessageType.METHOD_RETURN, reply.body
        reply = await self.ask(one, 'WriteValue', bytes([1]), {**options, 'offset': v('q', 1)})
        assert reply.error_name == 'org.bluez.Error.InvalidOffset', reply.body
        reply = await self.ask(one, 'WriteValue', bytes([4]), {**options, 'type': v('s', 'reliable')})
        assert reply.message_type == MessageType.METHOD_RETURN, reply.body
        reply = await self.ask(one, 'WriteValue', bytes([5]), {**options, 'type': v('s', 'request')})
        assert reply.error_name == 'org.bluez.Error.Failed' and reply.body == ['0x82'], reply.body
        reply = await self.ask(two, 'ReadValue', options)
        assert reply.error_name == 'org.bluez.Error.NotPermitted', reply.body

        rule = f"type='signal',sender='{self.sender}'"
        reply = await self.bus.call(Message(destination='org.freedesktop.DBus', path='/org/freedesktop/DBus', interface='org.freedesktop.DBus', member='AddMatch', signature='s', body=[rule]))
        assert reply.message_type == MessageType.METHOD_RETURN, reply.body
        self.bus.add_message_handler(self.heard)
        # BlueZ names a central as it asks for a socket, and does without one.
        reply = await self.ask(one, 'AcquireNotify', options)
        assert reply.error_name == 'org.bluez.Error.NotSupported', reply.body
        await self.ask(one, 'StartNotify')
        assert await asyncio.wait_for(self.values.get(), 5) == (one, bytes(range(97)))
        await self.ask(one, 'StopNotify')
        # Without that, it is the device that is connected.
        self.device.connected = True
        await self.ask(two, 'StartNotify')
        assert await asyncio.wait_for(self.values.get(), 5) == (two, bytes([1]))
        self.bus.remove_message_handler(self.heard)
        self.device.connected = False
        self.device.emit_properties_changed({'Connected': False})


class BlueZGattManager(ServiceInterface):
    def __init__(self, bus, device):
        super().__init__('org.bluez.GattManager1')
        self.bus, self.device, self.sender = bus, device, None
        self.applications = set()
        bus.add_message_handler(self.track)

    def track(self, message):
        if message.message_type == MessageType.METHOD_CALL and message.interface == self.name:
            self.sender = message.sender

    @method()
    async def RegisterApplication(self, path: 'o', options: 'a{sv}'):
        assert path.startswith('/org/tunki/pal/') and path not in self.applications
        self.applications.add(path)
        sender = self.sender
        if path.startswith('/org/tunki/pal/server'):
            central = BlueZCentral(self.bus, self.device, sender, path)
            objects = await central.objects()
            if any('Includes' in interfaces.get('org.bluez.GattService1', {}) for interfaces in objects.values()):
                assert self.applications == {path}
                asyncio.create_task(central.run(objects))
            return
        reply = await self.bus.call(Message(destination=sender, path=path,
                                             interface='org.freedesktop.DBus.ObjectManager', member='GetManagedObjects'))
        assert reply.message_type == MessageType.METHOD_RETURN, reply.body
        objects = reply.body[0]
        characteristic = next(path for path, interfaces in objects.items() if 'org.bluez.GattCharacteristic1' in interfaces)
        options = {'device': v('o', BLUEZ_DEVICE), 'offset': v('q', 0)}
        async def peer():
            await asyncio.sleep(.1)
            reply = await self.bus.call(Message(destination=sender, path=characteristic, interface='org.bluez.GattCharacteristic1',
                                                member='ReadValue', signature='a{sv}', body=[options]))
            assert reply.message_type == MessageType.METHOD_RETURN and reply.body == [bytes([7, 8])], reply.body
            reply = await self.bus.call(Message(destination=sender, path=characteristic, interface='org.bluez.GattCharacteristic1',
                                                member='WriteValue', signature='aya{sv}', body=[bytes([9]), options]))
            assert reply.message_type == MessageType.METHOD_RETURN, reply.body
        asyncio.create_task(peer())

    @method()
    def UnregisterApplication(self, path: 'o'):
        self.applications.discard(path)


class BlueZAdvertisingManager(ServiceInterface):
    def __init__(self):
        super().__init__('org.bluez.LEAdvertisingManager1')

    @method()
    def RegisterAdvertisement(self, path: 'o', options: 'a{sv}'):
        assert path.startswith('/org/tunki/pal/')

    @method()
    def UnregisterAdvertisement(self, path: 'o'):
        pass


class FlossManager(ServiceInterface):
    def __init__(self, enabled):
        super().__init__('org.chromium.bluetooth.Manager')
        self.enabled, self.powered = enabled, True

    @method()
    def GetFlossEnabled(self) -> 'b':
        return self.enabled

    @method()
    def GetDefaultAdapter(self) -> 'i':
        return 0

    @method()
    def GetAdapterEnabled(self, adapter: 'i') -> 'b':
        return self.powered

    @method()
    def Start(self, adapter: 'i'):
        self.powered = True

    @method()
    def Stop(self, adapter: 'i'):
        self.powered = False


HEADSET = 'AA:BB:CC:DD:EE:01'
SERIAL = bytes.fromhex('0000110100001000800000805f9b34fb')


class FlossAdapter(ServiceInterface):
    """Floss's classic part, with the device and the pairings of BlueZClassicDevice."""
    def __init__(self, bus):
        super().__init__('org.chromium.bluetooth.Bluetooth')
        self.bus, self.sender, self.path = bus, None, None
        self.name_, self.discoverable, self.connected, self.connects = 'Fixture', False, False, 0
        self.known, self.bond, self.answers, self.record, self.pairing = True, 0, None, None, None
        # As in BlueZClassicDevice: what is told of each pairing, and the answer that it needs.
        ssp = lambda variant, number: ('OnSspRequest', 'a{sv}uuu', [self.device(), 0, variant, number])
        pin = ('OnPinRequest', 'a{sv}ub', [self.device(), 0, False])
        self.steps = [(ssp(0, 123456), ('confirm', True)), (pin, ('pin', b'0000')), (pin, ('pin', b'0000')),
                      (ssp(1, 0), ('passkey', 4321)), (ssp(1, 0), ('passkey', 4321)), (ssp(2, 0), ('confirm', True)),
                      (ssp(3, 42), None), (('OnPinDisplay', 'a{sv}s', [self.device(), '9876']), None),
                      (pin, 'withdraw'), (ssp(0, 123456), ('confirm', True)), (ssp(0, 123456), ('confirm', True))]
        bus.add_message_handler(self.track)

    def track(self, message):
        if message.message_type == MessageType.METHOD_CALL and message.path == '/org/chromium/bluetooth/hci0/adapter':
            self.sender = message.sender

    def device(self):
        return {'address': v('s', HEADSET), 'name': v('s', '')}

    async def tell(self, member, signature, body, interface='BluetoothCallback', descriptors=()):
        reply = await self.bus.call(Message(destination=self.sender, path=self.path, interface='org.chromium.bluetooth.' + interface,
                                            member=member, signature=signature, body=body, unix_fds=list(descriptors)))
        assert reply.message_type == MessageType.METHOD_RETURN, reply.body

    def later(self, *arguments):
        asyncio.create_task(self.tell(*arguments))

    @method()
    def RegisterCallback(self, path: 'o') -> 'u':
        self.path = path
        return 1

    @method()
    def RegisterConnectionCallback(self, path: 'o') -> 'u':
        return 2

    @method()
    def GetAddress(self) -> 's':
        return '00:AA:01:00:00:23'

    @method()
    def GetName(self) -> 's':
        return self.name_

    @method()
    def SetName(self, name: 's') -> 'b':
        self.name_ = name
        self.later('OnNameChanged', 's', [name])
        return True

    @method()
    def GetBluetoothClass(self) -> 'u':
        return 0x6C010C

    @method()
    def GetDiscoverable(self) -> 'b':
        return self.discoverable

    @method()
    def SetDiscoverable(self, mode: 'u', duration: 'u') -> 'b':
        assert duration == 0
        self.discoverable = mode == 2
        self.later('OnDiscoverableChanged', 'b', [self.discoverable])
        return True

    @method()
    def StartDiscovery(self) -> 'b':
        async def discover():
            await self.tell('OnDiscoveringChanged', 'b', [True])
            await self.tell('OnDeviceFound', 'a{sv}', [{'address': v('s', ADDRESS), 'name': v('s', 'LE')}])
            await self.tell('OnDeviceFound', 'a{sv}', [self.device()])
        asyncio.create_task(discover())
        return True

    @method()
    def CancelDiscovery(self) -> 'b':
        self.later('OnDiscoveringChanged', 'b', [False])
        return True

    @method()
    def GetBondedDevices(self) -> 'aa{sv}':
        return [self.device()] if self.known else []

    @method()
    def GetConnectedDevices(self) -> 'aa{sv}':
        return [self.device()] if self.connected else [{'address': v('s', ADDRESS), 'name': v('s', 'LE')}]

    @method()
    def GetRemoteType(self, device: 'a{sv}') -> 'u':
        return 1 if device['address'].value == HEADSET else 2

    @method()
    def GetRemoteName(self, device: 'a{sv}') -> 's':
        return 'Classic fixture'

    @method()
    def GetRemoteClass(self, device: 'a{sv}') -> 'u':
        return 0x240404

    @method()
    def GetRemoteRSSI(self, device: 'a{sv}') -> 'n':
        return -51

    @method()
    def GetRemoteUuids(self, device: 'a{sv}') -> 'aay':
        return [SERIAL]

    @method()
    def GetRemoteConnected(self, device: 'a{sv}') -> 'b':
        return self.connected

    @method()
    def ConnectAllEnabledProfiles(self, device: 'a{sv}') -> 'u':
        self.connects += 1
        if self.connects == 1:
            self.later('OnDeviceConnectionFailed', 'a{sv}u', [self.device(), 1], 'BluetoothConnectionCallback')
        else:
            self.connected = True
            self.later('OnDeviceConnected', 'a{sv}', [self.device()], 'BluetoothConnectionCallback')
        return 0

    @method()
    def DisconnectAllEnabledProfiles(self, device: 'a{sv}') -> 'b':
        self.connected = False
        self.later('OnDeviceDisconnected', 'a{sv}', [self.device()], 'BluetoothConnectionCallback')
        return True

    @method()
    def GetBondState(self, device: 'a{sv}') -> 'u':
        return self.bond

    @method()
    def CreateBond(self, device: 'a{sv}', transport: 'u') -> 'u':
        assert transport == 1 and device['address'].value == HEADSET and self.pairing is None
        self.pairing = asyncio.create_task(self.pair(*self.steps.pop(0)))
        return 0

    async def pair(self, request, expected):
        self.answers = asyncio.Queue()
        await self.tell('OnBondStateChanged', 'usu', [0, HEADSET, 1])
        await self.tell(*request)
        if expected == 'withdraw':
            await asyncio.sleep(.3)
            assert self.answers.empty()
            paired = False
        elif expected is None:
            await asyncio.sleep(.1)
            paired = True
        else:
            answer = await self.answers.get()
            paired = answer is not None
            assert not paired or answer == expected, answer
        self.pairing = None
        # Each step pairs anew, so the device isn't left bonded.
        await self.tell('OnBondStateChanged', 'usu', [0 if paired else 9, HEADSET, 2 if paired else 0])

    @method()
    def SetPairingConfirmation(self, device: 'a{sv}', accept: 'b') -> 'b':
        self.answers.put_nowait(('confirm', True) if accept else None)
        return True

    @method()
    def SetPin(self, device: 'a{sv}', accept: 'b', pin: 'ay') -> 'b':
        self.answers.put_nowait(('pin', pin) if accept else None)
        return True

    @method()
    def SetPasskey(self, device: 'a{sv}', accept: 'b', passkey: 'ay') -> 'b':
        assert len(passkey) == 4
        self.answers.put_nowait(('passkey', int.from_bytes(passkey, sys.byteorder)) if accept else None)
        return True

    @method()
    def RemoveBond(self, device: 'a{sv}') -> 'b':
        self.known = False
        self.later('OnDeviceCleared', 'a{sv}', [self.device()])
        return True

    def header(self, uuid, name, channel):
        return {'type': v('u', 0), '0': v('a{sv}', {'sdp_type': v('u', 0), 'uuid': v('ay', uuid), 'service_name': v('s', name),
                                                    'rfcomm_channel_number': v('i', channel), 'l2cap_psm': v('i', -1)})}

    @method()
    def SdpSearch(self, device: 'a{sv}', uuid: 'ay') -> 'b':
        assert uuid == SERIAL
        self.later('OnSdpSearchComplete', 'a{sv}ayaa{sv}', [self.device(), uuid, [self.header(uuid, 'Port', 3)]])
        return True

    @method()
    def CreateSdpRecord(self, record: 'a{sv}') -> 'b':
        header = record['0'].value
        assert record['type'].value == 0 and header['uuid'].value == SERIAL
        # All of these have to be there.
        assert {key: value.signature for key, value in header.items()} == {
            'sdp_type': 'u', 'uuid': 'ay', 'service_name_length': 'u', 'service_name': 's', 'rfcomm_channel_number': 'i', 'l2cap_psm': 'i',
            'profile_version': 'i', 'user1_len': 'i', 'user1_data': 'ay', 'user2_len': 'i', 'user2_data': 'ay'}
        assert (header['service_name'].value, header['service_name_length'].value) == ('A<&"> B', 7)
        # Every program hears of every record.
        self.later('OnSdpRecordCreated', 'a{sv}i', [self.header(SERIAL, 'Other', 9), 76])
        self.later('OnSdpRecordCreated', 'a{sv}i', [self.header(SERIAL, 'A', header['rfcomm_channel_number'].value), 77])
        return True

    @method()
    def RemoveSdpRecord(self, handle: 'i') -> 'b':
        assert handle == 77
        return True


class FlossSockets(ServiceInterface):
    def __init__(self, adapter):
        super().__init__('org.chromium.bluetooth.SocketManager')
        self.adapter, self.accepts = adapter, 0

    def tell(self, *arguments, **options):
        return self.adapter.tell(*arguments, 'SocketManagerCallback', **options)

    @method()
    def RegisterCallback(self, path: 'o') -> 'u':
        if path == '/org/tunki/pal/floss':
            self.low = (self.adapter.sender, path)
            return 6
        return 5

    async def low_tell(self, member, signature, body, descriptors=()):
        sender, path = self.low
        reply = await self.adapter.bus.call(Message(destination=sender, path=path, interface='org.chromium.bluetooth.SocketManagerCallback',
                                                    member=member, signature=signature, body=body, unix_fds=list(descriptors)))
        assert reply.message_type == MessageType.METHOD_RETURN, reply.body

    async def low_channel(self, member, signature, body, identifier, port, kind):
        """A Low Energy channel that greets. Its socket keeps packets apart or doesn't, as Floss's own may."""
        ours, theirs = socket.socketpair(socket.AF_UNIX, kind)
        properties = {'id': v('t', identifier), 'remote_device': v('a{sv}', {'address': v('s', INSTANCES_ADDRESS), 'name': v('s', '')}),
                      'sock_type': v('u', 4), 'flags': v('i', 0), 'fd': v('a{sv}', {'optional_value': v('h', 0)}), 'port': v('i', port),
                      'uuid': v('a{sv}', {}), 'max_rx_size': v('i', 990), 'max_tx_size': v('i', 330)}
        if member == 'OnOutgoingConnectionResult':
            properties = {'optional_value': v('a{sv}', properties)}
        ours.send(b'low')
        await self.low_tell(member, signature, body + [properties], descriptors=[theirs.fileno()])
        theirs.close()
        ours.close()

    def low_ready(self, identifier, psm, status):
        return self.low_tell('OnIncomingSocketReady', 'a{sv}u', [{'id': v('t', identifier), 'sock_type': v('u', 4), 'flags': v('i', 0),
                                                                  'psm': v('a{sv}', {'optional_value': v('i', psm)})}, status])

    @method()
    def ListenUsingInsecureL2capLeChannel(self, callback: 'u') -> 'a{sv}':
        assert callback == 6
        asyncio.create_task(self.low_ready(21, 0x85, 0))
        return {'status': v('u', 0), 'id': v('t', 21)}

    @method()
    def ListenUsingL2capLeChannel(self, callback: 'u') -> 'a{sv}':
        assert callback == 6
        asyncio.create_task(self.low_ready(22, 0, 1))
        return {'status': v('u', 0), 'id': v('t', 22)}

    @method()
    def CreateInsecureL2capLeChannel(self, callback: 'u', device: 'a{sv}', psm: 'i') -> 'a{sv}':
        assert callback == 6 and device['address'].value == INSTANCES_ADDRESS
        if psm == 0x80:
            asyncio.create_task(self.low_channel('OnOutgoingConnectionResult', 'tua{sv}', [23, 0], 23, psm, socket.SOCK_STREAM))
            return {'status': v('u', 0), 'id': v('t', 23)}
        asyncio.create_task(self.low_tell('OnOutgoingConnectionResult', 'tua{sv}', [24, 1, {}]))
        return {'status': v('u', 0), 'id': v('t', 24)}

    async def connected(self, member, signature, body, identifier, port):
        """A channel that greets, and then gives back what it gets."""
        ours, theirs = socket.socketpair()
        ours.setblocking(False)
        properties = {'id': v('t', identifier), 'remote_device': v('a{sv}', self.adapter.device()), 'sock_type': v('u', 1), 'flags': v('i', 0),
                      'fd': v('a{sv}', {'optional_value': v('h', 0)}), 'port': v('i', port), 'uuid': v('a{sv}', {}),
                      'max_rx_size': v('i', 990), 'max_tx_size': v('i', 330)}
        if member == 'OnOutgoingConnectionResult':
            properties = {'optional_value': v('a{sv}', properties)}
        await self.tell(member, signature, body + [properties], descriptors=[theirs.fileno()])
        theirs.close()
        loop = asyncio.get_running_loop()
        await loop.sock_sendall(ours, b'hi')
        while data := await loop.sock_recv(ours, 100):
            await loop.sock_sendall(ours, data)
        ours.close()

    @method()
    def CreateRfcommSocketToServiceRecord(self, callback: 'u', device: 'a{sv}', uuid: 'ay') -> 'a{sv}':
        assert callback == 5 and uuid == SERIAL
        asyncio.create_task(self.connected('OnOutgoingConnectionResult', 'tua{sv}', [11, 0], 11, 3))
        return {'status': v('u', 0), 'id': v('t', 11)}

    @method()
    def CreateInsecureRfcommSocketToServiceRecord(self, callback: 'u', device: 'a{sv}', uuid: 'ay') -> 'a{sv}':
        asyncio.create_task(self.tell('OnOutgoingConnectionResult', 'tua{sv}', [12, 1, {}]))
        return {'status': v('u', 0), 'id': v('t', 12)}

    async def ready(self):
        await self.tell('OnIncomingSocketReady', 'a{sv}u', [{'id': v('t', 13), 'sock_type': v('u', 1), 'flags': v('i', 7),
                                                             'channel': v('a{sv}', {'optional_value': v('i', 6)})}, 0])

    @method()
    def ListenUsingRfcomm(self, callback: 'u', channel: 'a{sv}', uuid: 'a{sv}', name: 'a{sv}', flags: 'a{sv}') -> 'a{sv}':
        assert callback == 5 and not channel and not uuid and not name and flags['optional_value'].value == 7
        asyncio.create_task(self.ready())
        return {'status': v('u', 0), 'id': v('t', 13)}

    @method()
    def Accept(self, callback: 'u', identifier: 't', timeout: 'a{sv}') -> 'u':
        if callback == 6:
            assert identifier == 21 and not timeout
            async def arrive():
                # A device first has to be told the number.
                await asyncio.sleep(.3)
                await self.low_channel('OnHandleIncomingConnection', 'ta{sv}', [21], 21, 0x85, socket.SOCK_SEQPACKET)
            asyncio.create_task(arrive())
            return 0
        assert callback == 5 and identifier == 13 and not timeout
        self.accepts += 1
        if self.accepts == 1:
            # A wait that is over without a channel is told as the first was.
            asyncio.create_task(self.ready())
        elif self.accepts == 2:
            asyncio.create_task(self.connected('OnHandleIncomingConnection', 'ta{sv}', [13], 13, 6))
        return 0

    @method()
    def Close(self, callback: 'u', identifier: 't') -> 'u':
        if callback == 6:
            assert identifier in (21, 22)
            return 0
        assert identifier == 13
        asyncio.create_task(self.tell('OnIncomingSocketClosed', 'tu', [13, 0]))
        return 0


def floss_uuid(uuid):
    return v('ay', bytes.fromhex(uuid.replace('-', '')))


class FlossInstances:
    """The device of BlueZInstances."""
    def __init__(self, floss):
        self.floss, self.reads, self.writes, self.registered, self.described = floss, 0, 0, False, True

    def services(self):
        def descriptor(uuid, handle):
            return {'uuid': floss_uuid(f'0000{uuid}-0000-1000-8000-00805f9b34fb'), 'instance_id': v('i', handle), 'permissions': v('i', 0)}
        def characteristic(handle, properties, descriptors):
            return {'uuid': floss_uuid(CHAR_UUID), 'instance_id': v('i', handle), 'properties': v('i', properties), 'permissions': v('i', 0),
                    'key_size': v('i', 16), 'write_type': v('u', 2), 'descriptors': v('aa{sv}', descriptors)}
        def service(uuid, handle, kind, characteristics, included):
            return {'uuid': floss_uuid(uuid), 'instance_id': v('i', handle), 'service_type': v('i', kind),
                    'characteristics': v('aa{sv}', characteristics), 'included_services': v('aa{sv}', included)}
        battery = service('0000180f-0000-1000-8000-00805f9b34fb', 32, 1, [], [])
        descriptors = ([descriptor('2901', 4)] if self.described else []) + [descriptor('2902', 5)]
        return [service(INSTANCES_UUID, 1, 0, [characteristic(2, 0x12, descriptors), characteristic(6, 0x0E, [])], [battery]),
                service(INSTANCES_UUID, 16, 0, [], []), battery]

    def read(self, handle):
        if handle == 2:
            return [0, handle, bytes([1, 2, 3])]
        assert handle == 6
        self.reads += 1
        return [8 if self.reads == 1 else 0x81, handle, b'']

    def register(self, handle, enabled):
        assert handle == 2 and enabled != self.registered
        self.registered = enabled

    def configure(self, address, handle, value):
        assert address == INSTANCES_ADDRESS and handle == 5 and value == bytes([self.registered, 0])

    def write(self, handle, mode, value):
        # As BlueZInstances.written has it.
        assert handle == 6
        if mode == 1:
            assert value == bytes([self.writes])
            self.writes += 1
            return
        assert mode == 2
        self.floss.emit('BluetoothGattCallback', 'OnCharacteristicWrite', 'sui', [INSTANCES_ADDRESS, 0, handle])
        if value == bytes([0xFE]):
            self.floss.emit('BluetoothGattCallback', 'OnNotify', 'siay', [INSTANCES_ADDRESS, 2, bytes([5, 6])])
        else:
            assert value == bytes([0xFF])
            self.described = False
            self.floss.emit('BluetoothGattCallback', 'OnServiceChanged', 's', [INSTANCES_ADDRESS])


class FlossCentral:
    """What BlueZCentral asks of the program, and what Floss leaves to the program itself."""
    def __init__(self, floss):
        self.floss, self.responses, self.values, self.request = floss, asyncio.Queue(), asyncio.Queue(), 100

    def takes(self, service):
        uuid, kind = service['uuid'].value, service['service_type'].value
        included = [(one['uuid'].value, one['instance_id'].value) for one in service['included_services'].value]
        if uuid == floss_uuid('0000180f-0000-1000-8000-00805f9b34fb').value:
            assert kind == 1 and not included
            service['instance_id'] = v('i', 100)
        elif uuid == floss_uuid(INSTANCES_UUID).value:
            assert kind == 0 and included == [(floss_uuid('0000180f-0000-1000-8000-00805f9b34fb').value, 100)], included
            service['instance_id'] = v('i', 101)
            handle, seen = 102, []
            for characteristic in service['characteristics'].value:
                seen.append((characteristic['properties'].value, characteristic['permissions'].value, len(characteristic['descriptors'].value)))
                for attribute in [characteristic, *characteristic['descriptors'].value]:
                    attribute['instance_id'] = v('i', handle)
                    handle += 1
            assert seen == [(0x1A, 0x11, 2), (0x20, 0, 1), (0x0A, 0x42, 0)], seen
            asyncio.create_task(self.run())
        else:
            return False
        self.floss.emit('BluetoothGattServerCallback', 'OnServiceAdded', 'ua{sv}', [0, service])
        return True

    async def tell(self, member, signature, body):
        self.floss.emit('BluetoothGattServerCallback', member, signature, body)

    async def answered(self, member, signature, body):
        self.request += 1
        await self.tell(member, signature, [ADDRESS, self.request, *body])
        request, status, offset, data = await asyncio.wait_for(self.responses.get(), 5)
        assert request == self.request
        return status, offset, data

    def read(self, handle, offset=0, kind='Characteristic'):
        return self.answered(f'On{kind}ReadRequest', 'siibi', [offset, offset > 0, handle])

    def write(self, handle, value, offset=0, prepared=False, kind='Characteristic'):
        return self.answered(f'On{kind}WriteRequest', 'siiibbiay', [offset, len(value), prepared, True, handle, bytes(value)])

    async def run(self):
        await asyncio.sleep(.15)
        one, name, first, two, second = 102, 103, 104, 105, 106
        await self.tell('OnServerConnectionState', 'ibs', [2, True, ADDRESS])
        await asyncio.sleep(.05)
        await self.tell('OnMtuChanged', 'si', [ADDRESS, 100])
        await asyncio.sleep(.05)
        assert await self.read(one, 1) == (0, 1, bytes([2, 3]))
        assert await self.read(name, kind='Descriptor') == (0, 0, b'Rate')
        assert (await self.read(two))[0] == 2
        # Parts are given back, and written together or not at all.
        assert await self.write(one, [9], prepared=True) == (0, 0, bytes([9]))
        assert (await self.answered('OnExecuteWrite', 'sib', [False]))[0] == 0
        assert (await self.write(one, [9], 1, prepared=True))[0] == 0
        assert (await self.answered('OnExecuteWrite', 'sib', [True]))[0] == 7
        assert (await self.write(one, [4], prepared=True))[0] == 0
        assert (await self.answered('OnExecuteWrite', 'sib', [True]))[0] == 0
        assert (await self.write(one, [1], 1))[0] == 7
        assert (await self.write(one, [5]))[0] == 0x82
        assert (await self.write(name, [1], kind='Descriptor'))[0] == 3
        # What each central wants is told of it.
        assert (await self.write(second, [1, 0], kind='Descriptor'))[0] == 0xFD
        assert (await self.write(first, [1], kind='Descriptor'))[0] == 13
        assert (await self.write(first, [1, 0], kind='Descriptor'))[0] == 0
        assert await self.read(first, kind='Descriptor') == (0, 0, bytes([1, 0]))
        assert await asyncio.wait_for(self.values.get(), 5) == (one, False, bytes(range(97)))
        assert (await self.write(first, [0, 0], kind='Descriptor'))[0] == 0
        assert (await self.write(second, [2, 0], kind='Descriptor'))[0] == 0
        assert await asyncio.wait_for(self.values.get(), 5) == (two, True, bytes([1]))
        await asyncio.sleep(.2)
        await self.tell('OnServerConnectionState', 'ibs', [2, False, ADDRESS])


class Floss(ServiceInterface):
    def __init__(self, bus):
        super().__init__('org.chromium.bluetooth.BluetoothGatt')
        self.bus = bus
        self.sender = None
        self.callback = None
        self.value = bytes([1, 2, 3])
        self.instances = FlossInstances(self)
        self.central = FlossCentral(self)
        bus.add_message_handler(self.track)

    def track(self, message):
        if message.message_type == MessageType.METHOD_CALL and message.interface == self.name:
            self.sender = message.sender

    def emit(self, interface, member, signature, body):
        sender, path = self.sender, self.callback
        async def invoke():
            await asyncio.sleep(.025)
            reply = await self.bus.call(Message(destination=sender, path=path, interface='org.chromium.bluetooth.' + interface,
                                                member=member, signature=signature, body=body))
            assert reply.message_type == MessageType.METHOD_RETURN, reply.body
        asyncio.create_task(invoke())

    @method()
    def RegisterScannerCallback(self, path: 'o') -> 'u':
        self.callback = path
        return 1

    @method()
    def RegisterScanner(self, callback: 'u') -> 'ay':
        self.emit('ScannerCallback', 'OnScannerRegistered', 'ayyu', [bytes(16), 1, 0])
        return bytes(16)

    @method()
    def StartScan(self, scanner: 'y', settings: 'a{sv}', filter: 'a{sv}') -> 'u':
        self.emit('ScannerCallback', 'OnScanResult', 'a{sv}', [{'address': v('s', ADDRESS), 'name': v('s', 'Floss fixture'),
                                                              'rssi': v('y', 213), 'service_uuids': v('aay', [bytes.fromhex(UUID.replace('-', ''))]),
                                                              'adv_data': v('ay', bytes([3, 3, 0x0d, 0x18]))}])
        return 0

    @method()
    def StopScan(self, scanner: 'y') -> 'u':
        return 0

    @method()
    def UnregisterScanner(self, scanner: 'y') -> 'b':
        return True

    @method()
    def UnregisterScannerCallback(self, callback: 'u') -> 'b':
        return True

    @method()
    def RegisterClient(self, uuid: 's', path: 'o', eatt: 'b'):
        self.callback = path
        self.emit('BluetoothGattCallback', 'OnClientRegistered', 'ui', [0, 1])

    @method()
    def UnregisterClient(self, client: 'i'):
        pass

    @method()
    def ClientConnect(self, client: 'i', address: 's', direct: 'b', transport: 'u', opportunistic: 'b', phy: 'u'):
        self.emit('BluetoothGattCallback', 'OnClientConnectionState', 'uibs', [0, client, True, address])

    @method()
    def ClientDisconnect(self, client: 'i', address: 's'):
        self.emit('BluetoothGattCallback', 'OnClientConnectionState', 'uibs', [0, client, False, address])

    @method()
    def ConfigureMtu(self, client: 'i', address: 's', mtu: 'i'):
        self.emit('BluetoothGattCallback', 'OnConfigureMtu', 'siu', [address, 128, 0])

    @method()
    def DiscoverServices(self, client: 'i', address: 's'):
        if address == INSTANCES_ADDRESS:
            self.emit('BluetoothGattCallback', 'OnSearchComplete', 'saa{sv}u', [address, self.instances.services(), 0])
            return
        characteristic = {'uuid': v('ay', bytes.fromhex(CHAR_UUID.replace('-', ''))), 'instance_id': v('i', 2), 'properties': v('i', 30), 'descriptors': v('aa{sv}', [])}
        service = {'uuid': v('ay', bytes.fromhex(UUID.replace('-', ''))), 'characteristics': v('aa{sv}', [characteristic])}
        self.emit('BluetoothGattCallback', 'OnSearchComplete', 'saa{sv}u', [address, [service], 0])

    @method()
    def ReadCharacteristic(self, client: 'i', address: 's', handle: 'i', auth: 'i'):
        if address == INSTANCES_ADDRESS:
            self.emit('BluetoothGattCallback', 'OnCharacteristicRead', 'suiay', [address, *self.instances.read(handle)])
            return
        self.emit('BluetoothGattCallback', 'OnCharacteristicRead', 'suiay', [address, 0, handle, self.value])

    @method()
    def ReadDescriptor(self, client: 'i', address: 's', handle: 'i', auth: 'i'):
        assert address == INSTANCES_ADDRESS and handle == 4
        self.emit('BluetoothGattCallback', 'OnDescriptorRead', 'suiay', [address, 0, handle, b'Name'])

    @method()
    def WriteDescriptor(self, client: 'i', address: 's', handle: 'i', auth: 'i', value: 'ay'):
        self.instances.configure(address, handle, value)
        self.emit('BluetoothGattCallback', 'OnDescriptorWrite', 'sui', [address, 0, handle])

    @method()
    def ReadRemoteRssi(self, client: 'i', address: 's'):
        self.emit('BluetoothGattCallback', 'OnReadRemoteRssi', 'siu', [address, -47, 0])

    @method()
    def WriteCharacteristic(self, client: 'i', address: 's', handle: 'i', mode: 'u', auth: 'i', value: 'ay') -> 'u':
        if address == INSTANCES_ADDRESS:
            self.instances.write(handle, mode, value)
            return 0
        self.value = value
        self.emit('BluetoothGattCallback', 'OnCharacteristicWrite', 'sui', [address, 0, handle])
        return 0

    @method()
    def RegisterForNotification(self, client: 'i', address: 's', handle: 'i', enabled: 'b'):
        if address == INSTANCES_ADDRESS:
            self.instances.register(handle, enabled)
            return
        if enabled:
            self.emit('BluetoothGattCallback', 'OnNotify', 'siay', [address, handle, self.value])

    @method()
    def RegisterServer(self, uuid: 's', path: 'o', eatt: 'b'):
        self.callback = path
        self.emit('BluetoothGattServerCallback', 'OnServerRegistered', 'ui', [0, 2])

    @method()
    def AddService(self, server: 'i', service: 'a{sv}'):
        if self.central.takes(service):
            return
        for i, char in enumerate(service['characteristics'].value):
            char['instance_id'] = v('i', i + 10)
            for descriptor in char['descriptors'].value:
                descriptor['instance_id'] = v('i', i + 20)
        self.emit('BluetoothGattServerCallback', 'OnServiceAdded', 'ua{sv}', [0, service])
        async def remote():
            await asyncio.sleep(.15)
            self.emit('BluetoothGattServerCallback', 'OnCharacteristicReadRequest', 'siibi', [ADDRESS, 1, 0, False, 10])
            self.emit('BluetoothGattServerCallback', 'OnCharacteristicWriteRequest', 'siiibbiay', [ADDRESS, 2, 0, 1, False, True, 10, bytes([9])])
            self.emit('BluetoothGattServerCallback', 'OnDescriptorWriteRequest', 'siiibbiay', [ADDRESS, 3, 0, 2, False, True, 20, bytes([1, 0])])
        asyncio.create_task(remote())

    @method()
    def SendResponse(self, server: 'i', address: 's', request: 'i', status: 'u', offset: 'i', data: 'ay') -> 'b':
        if request >= 100:
            self.central.responses.put_nowait((request, status, offset, data))
            return True
        assert status == 0
        if request == 1:
            assert data == bytes([7, 8])
        return True

    @method()
    def SendNotification(self, server: 'i', address: 's', handle: 'i', confirm: 'b', data: 'ay') -> 'b':
        if handle >= 100:
            self.central.values.put_nowait((handle, confirm, data))
        else:
            assert handle == 10 and data == bytes([8, 9])
        self.emit('BluetoothGattServerCallback', 'OnNotificationSent', 'su', [address, 0])
        return True

    @method()
    def RemoveService(self, server: 'i', handle: 'i'):
        assert handle == 101
        self.emit('BluetoothGattServerCallback', 'OnServiceRemoved', 'ui', [0, handle])

    @method()
    def ClearServices(self, server: 'i'):
        pass

    @method()
    def UnregisterServer(self, server: 'i'):
        pass

    @method()
    def RegisterAdvertiserCallback(self, path: 'o') -> 'u':
        self.callback = path
        return 3

    @method()
    def StartAdvertisingSet(self, params: 'a{sv}', data: 'a{sv}', scan: 'a{sv}', periodic: 'a{sv}', periodic_data: 'a{sv}', duration: 'i', events: 'i', callback: 'u') -> 'i':
        self.emit('AdvertisingSetCallback', 'OnAdvertisingSetStarted', 'iiiu', [1, 1, 0, 0])
        return 1

    @method()
    def StopAdvertisingSet(self, advertiser: 'i'):
        pass

    @method()
    def UnregisterAdvertiserCallback(self, callback: 'u') -> 'b':
        return True



class SecretService(ServiceInterface):
    def __init__(self):
        super().__init__('org.freedesktop.Secret.Service')

    @method()
    def ReadAlias(self, name: 's') -> 'o':
        return '/secrets/collection'

    @method()
    def OpenSession(self, algorithm: 's', argument: 'v') -> 'vo':
        assert algorithm == 'plain'
        return [v('s', ''), '/secrets/session']


class SecretSession(ServiceInterface):
    def __init__(self):
        super().__init__('org.freedesktop.Secret.Session')

    @method()
    def Close(self):
        pass


class SecretItem(ServiceInterface):
    def __init__(self):
        super().__init__('org.freedesktop.Secret.Item')
        self.value = None

    @method()
    def GetSecret(self, session: 'o') -> '(oayays)':
        return [session, bytes(), self.value, 'application/octet-stream']

    @method()
    def Delete(self) -> 'o':
        self.value = None
        return '/'


class SecretCollection(ServiceInterface):
    def __init__(self, item):
        super().__init__('org.freedesktop.Secret.Collection')
        self.item = item

    @method()
    def SearchItems(self, attributes: 'a{ss}') -> 'ao':
        assert attributes['application'] == 'org.tunki.test'
        return ['/secrets/item'] if self.item.value is not None else []

    @method()
    def CreateItem(self, properties: 'a{sv}', secret: '(oayays)', replace: 'b') -> 'oo':
        assert replace and properties['org.freedesktop.Secret.Item.Attributes'].value['application'] == 'org.tunki.test'
        self.item.value = secret[2]
        return ['/secrets/item', '/']


class GeoManager(ServiceInterface):
    def __init__(self):
        super().__init__('org.freedesktop.GeoClue2.Manager')

    @method()
    def GetClient(self) -> 'o':
        return '/org/freedesktop/GeoClue2/Client/1'


class GeoClient(ServiceInterface):
    def __init__(self):
        super().__init__('org.freedesktop.GeoClue2.Client')
        self.desktop = ''
        self.accuracy = 0

    @dbus_property(access=PropertyAccess.READWRITE)
    def DesktopId(self) -> 's':
        return self.desktop

    @DesktopId.setter
    def DesktopId(self, value: 's'):
        self.desktop = value

    @dbus_property(access=PropertyAccess.READWRITE)
    def RequestedAccuracyLevel(self) -> 'u':
        return self.accuracy

    @RequestedAccuracyLevel.setter
    def RequestedAccuracyLevel(self, value: 'u'):
        self.accuracy = value

    @dbus_property(access=PropertyAccess.READ)
    def Location(self) -> 'o':
        return '/org/freedesktop/GeoClue2/Location/1'

    @signal()
    def LocationUpdated(self, old, new) -> 'oo':
        return [old, new]

    @method()
    def Start(self):
        assert self.desktop == 'org.tunki.test'
        asyncio.get_running_loop().call_later(.15, self.LocationUpdated, '/', '/org/freedesktop/GeoClue2/Location/1')

    @method()
    def Stop(self):
        pass


class GeoLocation(ServiceInterface):
    def __init__(self):
        super().__init__('org.freedesktop.GeoClue2.Location')

    @dbus_property(access=PropertyAccess.READ)
    def Latitude(self) -> 'd':
        return 37.25

    @dbus_property(access=PropertyAccess.READ)
    def Longitude(self) -> 'd':
        return -122.25

    @dbus_property(access=PropertyAccess.READ)
    def Accuracy(self) -> 'd':
        return 15.0

    @dbus_property(access=PropertyAccess.READ)
    def Timestamp(self) -> '(tt)':
        return [100000, 0]


async def main():
    bus = await MessageBus(bus_address=os.environ['DBUS_SYSTEM_BUS_ADDRESS'], negotiate_unix_fd=True).connect()
    device = Device()
    bus.export('/', Manager(device))
    bus.export(WIFI, device)
    bus.export(NETWORK, Network(device))
    bus.export('/org/chromium/PowerManager', Power())
    bus.export('/org/chromium/UrlHandlerService', AshURL())
    bluez = BlueZDevice()
    managers = BlueZManagers(bus)
    classic = BlueZClassicDevice(managers)
    bus.export('/org/bluez', BlueZAgentManager(managers))
    bus.export('/org/bluez', BlueZProfileManager())
    bus.export('/org/bluez/hci0', BlueZAdapter(bluez, classic, bus))
    bus.export(CLASSIC_DEVICE, classic)
    bus.export('/org/bluez/hci0', BlueZGattManager(bus, bluez))
    bus.export('/org/bluez/hci0', BlueZAdvertisingManager())
    bus.export(BLUEZ_DEVICE, bluez)
    bus.export(SERVICE, BlueZService())
    bus.export(CHAR, BlueZCharacteristic())
    bus.export('/org/chromium/bluetooth/Manager', FlossManager(sys.argv[1] == 'floss'))
    bus.export('/org/chromium/bluetooth/hci0/gatt', Floss(bus))
    adapter = FlossAdapter(bus)
    bus.export('/org/chromium/bluetooth/hci0/adapter', adapter)
    bus.export('/org/chromium/bluetooth/hci0/adapter', FlossSockets(adapter))
    item = SecretItem()
    bus.export('/org/freedesktop/secrets', SecretService())
    bus.export('/secrets/session', SecretSession())
    bus.export('/secrets/collection', SecretCollection(item))
    bus.export('/secrets/item', item)
    bus.export('/org/freedesktop/GeoClue2/Manager', GeoManager())
    bus.export('/org/freedesktop/GeoClue2/Client/1', GeoClient())
    bus.export('/org/freedesktop/GeoClue2/Location/1', GeoLocation())
    for name in ('org.tunki.TestSecrets', 'org.freedesktop.GeoClue2', 'org.chromium.flimflam', 'org.chromium.PowerManager', 'org.chromium.UrlHandlerService', 'org.bluez', 'org.chromium.bluetooth.Manager', 'org.chromium.bluetooth'):
        await bus.request_name(name)
    print('ready', flush=True)
    await bus.wait_for_disconnect()


if __name__ == '__main__':
    asyncio.run(main())
