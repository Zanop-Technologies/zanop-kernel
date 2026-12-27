import math
print("loading", __name__)
base = 10
_private = 1
items = []
def add(n, by=base):
    return n + by
def scaled(n):
    return add(n) * factor()
def factor():
    return 2
def area(r):
    return math.floor(math.pi * r * r)
def remember(x):
    items.append(x)
    return len(items)
def collect(**kw):
    items.append(kw)
twice = lambda x: x * factor()
class Point:
    origin = "helper"
    def __init__(self, x):
        self.x = x + base
    def shifted(self):
        return Point(self.x)
class Named(Point):
    def __str__(self):
        return "Named " + str(add(self.x))
