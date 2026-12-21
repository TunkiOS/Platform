"""A launcher on a private session bus: it follows LauncherEntry updates,
opens the dock menu over dbusmenu, chooses an item, and exits 0 once the
entry has been cleared."""
import asyncio
import sys
from dbus_next import Message, MessageType, Variant
from dbus_next.aio import MessageBus

URI = "application://org.tunki.DockTest.desktop"
ENTRY = "com.canonical.Unity.LauncherEntry"
MENU = "com.canonical.dbusmenu"


def fail(text):
    print(f"FAIL {text}", flush=True)
    sys.exit(1)


async def call(bus, destination, path, interface, member, signature="", body=()):
    reply = await bus.call(Message(destination=destination, path=path, interface=interface,
                                   member=member, signature=signature, body=list(body)))
    if reply.message_type == MessageType.ERROR:
        fail(f"{member}: {reply.error_name} {reply.body}")
    return reply.body


def flatten(item, depth=0):
    identifier, properties, children = item
    values = {key: value.value for key, value in properties.items()}
    yield identifier, depth, values
    for child in children:
        yield from flatten(child.value, depth + 1)


async def open_menu(bus, sender, path, entry_path):
    uri, properties = await call(bus, sender, entry_path, ENTRY, "Query")
    if uri != URI or properties["count"].value != 7 or properties["quicklist"].value != path:
        fail(f"Query answered {uri} {properties}")
    version = await call(bus, sender, path, "org.freedesktop.DBus.Properties", "Get", "ss", [MENU, "Version"])
    if version[0].value != 3:
        fail(f"dbusmenu version {version}")
    needs_update, = await call(bus, sender, path, MENU, "AboutToShow", "i", [0])
    if not needs_update:
        fail("the menu was not refreshed before it opened")
    revision, layout = await call(bus, sender, path, MENU, "GetLayout", "iias", [0, -1, []])
    items = list(flatten(layout))
    labels = [(depth, values.get("label", values.get("type"))) for _, depth, values in items[1:]]
    expected = [(1, "New Window"), (1, "Pause__All"), (1, "separator"), (1, "Speed"), (2, "Fast"), (2, "Slow"), (1, "Refreshed")]
    if labels != expected:
        fail(f"layout {labels}")
    by_label = {values.get("label"): (identifier, values) for identifier, _, values in items}
    fast = by_label["Fast"][1]
    if fast.get("toggle-type") != "checkmark" or fast.get("toggle-state") != 1 or by_label["Slow"][1]["enabled"]:
        fail(f"item states {fast} {by_label['Slow'][1]}")
    if by_label["Speed"][1].get("children-display") != "submenu":
        fail("the submenu is not marked")
    shallow = (await call(bus, sender, path, MENU, "GetLayout", "iias", [0, 1, ["label"]]))[1]
    if any(child.value[2] for child in shallow[2]) or any(set(child.value[1]) - {"label"} for child in shallow[2]):
        fail("depth and property names are not honoured")
    identifier = by_label["New Window"][0]
    label = (await call(bus, sender, path, MENU, "GetProperty", "is", [identifier, "label"]))[0]
    if label.value != "New Window":
        fail(f"GetProperty {label}")
    await call(bus, sender, path, MENU, "Event", "isvu", [identifier, "clicked", Variant("s", ""), 0])


async def main():
    bus = await MessageBus().connect()
    await call(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "AddMatch", "s",
               [f"type='signal',interface='{ENTRY}'"])
    loop = asyncio.get_running_loop()
    done = loop.create_future()
    state = {"opened": False}

    def handle(message):
        if message.message_type != MessageType.SIGNAL or message.interface != ENTRY or message.member != "Update":
            return
        uri, properties = message.body
        if uri != URI:
            done.set_exception(SystemExit(f"FAIL app uri {uri}"))
            return
        values = {key: value.value for key, value in properties.items()}
        if not state["opened"]:
            if values["count"] == 7 and values["count-visible"] and values["urgent"] and values["quicklist"]:
                state["opened"] = True
                task = loop.create_task(open_menu(bus, message.sender, values["quicklist"], message.path))
                task.add_done_callback(lambda t: t.exception() and not done.done() and done.set_exception(t.exception()))
        elif not values["count-visible"] and not values["urgent"] and values["quicklist"] == "":
            if not done.done():
                done.set_result(True)

    bus.add_message_handler(handle)
    print("ready", flush=True)
    try:
        await asyncio.wait_for(done, 25)
    except asyncio.TimeoutError:
        fail(f"timed out; menu opened: {state['opened']}")
    print("launcher observer passed", flush=True)


asyncio.run(main())
