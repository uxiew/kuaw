# 当一回读屏软件：经真的无障碍总线读被测应用、按按钮，把看到的打成 JSON。用法：reader.py <应用名> [要按的按钮]
import json
import sys
import time
import warnings
import gi
gi.require_version('Atspi', '2.0')
from gi.repository import Atspi

warnings.simplefilter('ignore')

def walk(a, up=None):
    e, st = (a.get_extents(Atspi.CoordType.WINDOW) if 'Component' in a.get_interfaces() else None), a.get_state_set()
    yield a, {
        'name': a.get_name(), 'role': a.get_role_name(), 'ours': '/accessible/' in a.path, 'box': [e.x, e.y, e.width, e.height] if e else None,
        'focused': st.contains(Atspi.StateType.FOCUSED), 'text': Atspi.Text.get_text(a, 0, -1) if 'Text' in a.get_interfaces() else None,
    }
    for i in range(a.get_child_count()):
        c = a.get_child_at_index(i)
        if c: yield from walk(c, a)

desk = Atspi.get_desktop(0)
app = next(a for a in (desk.get_child_at_index(i) for i in range(desk.get_child_count())) if a and a.get_name() == sys.argv[1])
seen = list(walk(app))
out = {'before': [n for _, n in seen]}
if len(sys.argv) > 2:
    b = next(a for a, n in seen if n['name'] == sys.argv[2] and n['role'] in ('button', 'push button'))
    hit = b.get_parent().get_accessible_at_point(*[int(v) for v in (lambda e: (e.x + e.width / 2, e.y + e.height / 2))(b.get_extents(Atspi.CoordType.WINDOW))], Atspi.CoordType.WINDOW)
    out |= {'hit': hit and hit.get_name(), 'app': b.get_application().get_name(), 'did': b.get_action_iface().do_action(0)}
    time.sleep(.5) # 名字这边是记下来的，没收到改名通知的话念的还是旧的
    out['after'] = [n for _, n in walk(app)]
print(json.dumps(out, ensure_ascii=False))
