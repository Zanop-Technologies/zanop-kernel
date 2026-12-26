import _native_test
print(_native_test.answer)
print(_native_test.add(2, 3))
import _native_test as nt
print(nt.name, nt.add(10, -4))
print(nt)
print(nt.add)
from _native_test import answer, add
print(answer, add(1, 1))
from _native_test import add as plus, name as label
print(plus(5, 5), label)
from _native_test import *
print(answer + add(answer, 1))

def f():
    import _native_test as t
    return t.add(1, 2)
print(f())

try:
    import nosuchmod
except ImportError as e:
    print("ImportError:", e)
try:
    import nosuchmod2
except ModuleNotFoundError as e:
    print("MNF:", e)
try:
    from _native_test import missing
except ImportError as e:
    print(e)
try:
    nt.missing
except AttributeError as e:
    print(e)
try:
    nt.add(1)
except TypeError as e:
    print(e)
print(nt == _native_test)
