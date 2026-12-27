from things import *
print(one, g(), f())
def f():
    return "own f"
print(f())
try:
    print(_hidden)
except NameError as e:
    print(e)
