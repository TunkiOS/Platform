"""XDG FileChooser mock on a private session bus."""
import asyncio
import pathlib
import sys
from dbus_next import Message, MessageType, Variant
from dbus_next.aio import MessageBus


async def main():
    root = pathlib.Path(sys.argv[1]).resolve().as_uri()
    bus = await MessageBus().connect()
    await bus.request_name("org.freedesktop.portal.Desktop")

    def handle(message):
        if message.message_type != MessageType.METHOD_CALL:
            return False
        if message.path != "/org/freedesktop/portal/desktop":
            return False
        if message.interface == "org.freedesktop.portal.FileChooser" and message.member in ("OpenFile", "SaveFile"):
            _, title, options = message.body
            token = options["handle_token"].value
            sender = message.sender.lstrip(":").replace(".", "_")
            path = f"/org/freedesktop/portal/desktop/request/{sender}/{token}"
            status = 1 if title == "cancel" else 2 if title == "deny" else 0
            result = {} if status else {"uris": Variant("as", [root])}
            response = Message.new_signal(path, "org.freedesktop.portal.Request", "Response", "ua{sv}", [status, result])
            asyncio.get_running_loop().call_later(0.03, bus.send, response)
            return Message.new_method_return(message, "o", [path])
        if message.interface == "org.freedesktop.portal.OpenURI" and message.member == "OpenURI":
            return Message.new_method_return(message, "o", ["/org/freedesktop/portal/desktop/request/mock/open"])
        return False

    bus.add_message_handler(handle)
    print("ready", flush=True)
    await asyncio.Event().wait()


asyncio.run(main())
