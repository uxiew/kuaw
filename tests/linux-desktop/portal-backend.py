# 桌面门户的最小后端，只有全局热键。前端用的是真的 xdg-desktop-portal，会话、次数、参数格式都由它把关；这里只负责点头和“按键”。
# 收到什么都记进 /tmp/portal.log；往 /tmp/portal.press 里写一行热键名就当用户按了它；DENY=名字：假装用户在弹窗里去掉了这一个
import os
import gi
from gi.repository import Gio, GLib

XML = open('/usr/share/dbus-1/interfaces/org.freedesktop.impl.portal.GlobalShortcuts.xml').read()
SESSION = "<node><interface name='org.freedesktop.impl.portal.Session'><method name='Close'/><signal name='Closed'/><property name='version' type='u' access='read'/></interface></node>"
PATH, live, objs = '/org/freedesktop/portal/desktop', [], {}
log = lambda *a: print(*a, file=open('/tmp/portal.log', 'a'), flush=True)

def on_close(conn, who, path, iface, method, args, inv):
    log('close', path.rsplit('/', 1)[1])
    inv.return_value(None)
    if path in live:
        live.remove(path)
        conn.unregister_object(objs.pop(path)) # 会话名是固定的，不注销的话下次同名的建不起来

def on_call(conn, who, path, iface, method, args, inv):
    a = args.unpack()
    if method == 'CreateSession':
        live.append(a[1])
        objs[a[1]] = conn.register_object(a[1], Gio.DBusNodeInfo.new_for_xml(SESSION).interfaces[0], on_close, lambda *_: GLib.Variant('u', 1), None)
        log('create', a[1].rsplit('/', 1)[1])
        inv.return_value(GLib.Variant('(ua{sv})', (0, {})))
    elif method == 'BindShortcuts':
        log('bind', a[1].rsplit('/', 1)[1], ' '.join(f"{i}={o['preferred_trigger']}" for i, o in a[2]), '|', a[2][0][1]['description'])
        ok = [(i, {'description': GLib.Variant('s', o['description']), 'trigger_description': GLib.Variant('s', i)}) for i, o in a[2] if i != os.environ.get('DENY')]
        inv.return_value(GLib.Variant('(ua{sv})', (0, {'shortcuts': GLib.Variant('a(sa{sv})', ok)})))

def press(conn):
    try:
        names = open('/tmp/portal.press').read().split()
        os.remove('/tmp/portal.press')
        for n in names: conn.emit_signal(None, PATH, 'org.freedesktop.impl.portal.GlobalShortcuts', 'Activated', GLib.Variant('(osta{sv})', (live[-1], n, 1, {})))
    except OSError: pass
    return True

def on_bus(conn, name):
    conn.register_object(PATH, Gio.DBusNodeInfo.new_for_xml(XML).interfaces[0], on_call, lambda *_: GLib.Variant('u', 1), None)
    GLib.timeout_add(50, press, conn)

Gio.bus_own_name(Gio.BusType.SESSION, 'org.freedesktop.impl.portal.desktop.probe', 0, on_bus, None, None)
GLib.MainLoop().run()
