print(__name__)
base = 1
def factor():
    return 100
import helper
import helper as again
print(helper.base, base, again == helper)
print(helper.add(1), helper.add(1, by=5), helper.scaled(1), helper.twice(4), helper.area(2))
print(factor(), helper.factor())
p = helper.Point(5)
print(p.x, p.shifted().x, p.origin, p, helper.Point)
from helper import Named, add as plus, items
print(Named(1), plus(0))
class Mine(Named):
    def shifted(self):
        return super().shifted().x + base
print(Mine(1).shifted())
helper.remember("a")
print(helper.remember("b"), items)
helper.collect(k="kept")
def make(**kw):
    return len(kw)
for i in range(50):
    make(n=i)
print(items[2])
helper.base = 20
print(helper.Point(1).x, base)
def inside():
    import helper as h
    from helper import twice
    return twice(h.base)
print(inside())
print(helper.__name__)
print(helper)
try:
    helper.nope
except AttributeError as e:
    print(e)
try:
    from helper import nope
except ImportError as e:
    print(e)
try:
    import helper.sub
except ModuleNotFoundError as e:
    print(e)
