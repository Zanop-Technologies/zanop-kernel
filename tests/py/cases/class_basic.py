# instances, __init__, methods, attributes, class attributes
class Point:
    dims = 2
    def __init__(self, x, y=0):
        self.x = x
        self.y = y
    def move(self, dx, dy):
        self.x = self.x + dx
        self.y = self.y + dy
        return self
    def total(self):
        return self.x + self.y

p = Point(3, 4)
print(p.x, p.y, p.total())
q = Point(1)
print(q.x, q.y)
p.move(1, 1).move(1, 1)
print(p.x, p.y)
p.z = 9
print(p.z, len([p, q]))
print(Point.dims, p.dims)
Point.dims = 3
print(q.dims)
q.dims = 7
print(q.dims, p.dims)
m = p.total
print(m())
print(Point(y=5, x=2).total())
print(p == p, p == q, p != q)
print(p in [q, p], q in [p])
f = Point.total
print(f(q))

class Empty:
    pass
e = Empty()
e.v = [1, 2]
e.v.append(3)
print(e.v)
print(Empty.__name__)
