"""Release-shaped Shill, powerd, BlueZ and Floss service fixtures on a private bus."""
import asyncio
import os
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


class BlueZGattManager(ServiceInterface):
    def __init__(self, bus):
        super().__init__('org.bluez.GattManager1')
        self.bus, self.sender = bus, None
        bus.add_message_handler(self.track)

    def track(self, message):
        if message.message_type == MessageType.METHOD_CALL and message.interface == self.name:
            self.sender = message.sender

    @method()
    async def RegisterApplication(self, path: 'o', options: 'a{sv}'):
        assert path.startswith('/org/tunki/pal/')
        sender = self.sender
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
        pass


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
        self.enabled = enabled

    @method()
    def GetFlossEnabled(self) -> 'b':
        return self.enabled

    @method()
    def GetDefaultAdapter(self) -> 'i':
        return 0

    @method()
    def GetAdapterEnabled(self, adapter: 'i') -> 'b':
        return True


class Floss(ServiceInterface):
    def __init__(self, bus):
        super().__init__('org.chromium.bluetooth.BluetoothGatt')
        self.bus = bus
        self.sender = None
        self.callback = None
        self.value = bytes([1, 2, 3])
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
        characteristic = {'uuid': v('ay', bytes.fromhex(CHAR_UUID.replace('-', ''))), 'instance_id': v('i', 2), 'properties': v('i', 30), 'descriptors': v('aa{sv}', [])}
        service = {'uuid': v('ay', bytes.fromhex(UUID.replace('-', ''))), 'characteristics': v('aa{sv}', [characteristic])}
        self.emit('BluetoothGattCallback', 'OnSearchComplete', 'saa{sv}u', [address, [service], 0])

    @method()
    def ReadCharacteristic(self, client: 'i', address: 's', handle: 'i', auth: 'i'):
        self.emit('BluetoothGattCallback', 'OnCharacteristicRead', 'suiay', [address, 0, handle, self.value])

    @method()
    def WriteCharacteristic(self, client: 'i', address: 's', handle: 'i', mode: 'u', auth: 'i', value: 'ay') -> 'u':
        self.value = value
        self.emit('BluetoothGattCallback', 'OnCharacteristicWrite', 'sui', [address, 0, handle])
        return 0

    @method()
    def RegisterForNotification(self, client: 'i', address: 's', handle: 'i', enabled: 'b'):
        if enabled:
            self.emit('BluetoothGattCallback', 'OnNotify', 'siay', [address, handle, self.value])

    @method()
    def RegisterServer(self, uuid: 's', path: 'o', eatt: 'b'):
        self.callback = path
        self.emit('BluetoothGattServerCallback', 'OnServerRegistered', 'ui', [0, 2])

    @method()
    def AddService(self, server: 'i', service: 'a{sv}'):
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
    def SendResponse(self, server: 'i', address: 's', request: 'i', status: 'u', offset: 'i', data: 'ay'):
        assert status == 0
        if request == 1:
            assert data == bytes([7, 8])

    @method()
    def ServerSendNotification(self, server: 'i', address: 's', handle: 'i', confirm: 'b', data: 'ay'):
        assert handle == 10 and data == bytes([8, 9])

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
    bus = await MessageBus(bus_address=os.environ['DBUS_SYSTEM_BUS_ADDRESS']).connect()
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
    bus.export('/org/bluez/hci0', BlueZGattManager(bus))
    bus.export('/org/bluez/hci0', BlueZAdvertisingManager())
    bus.export(BLUEZ_DEVICE, bluez)
    bus.export(SERVICE, BlueZService())
    bus.export(CHAR, BlueZCharacteristic())
    bus.export('/org/chromium/bluetooth/Manager', FlossManager(sys.argv[1] == 'floss'))
    bus.export('/org/chromium/bluetooth/hci0/gatt', Floss(bus))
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
