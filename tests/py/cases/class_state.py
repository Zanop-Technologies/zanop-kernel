# instances hold lists and dicts; kwargs/varargs stored on self survive the call
class Bag:
    def __init__(self, *items, **opts):
        self.items = items
        self.opts = opts
    def add(self, x):
        self.items.append(x)
    def size(self):
        return len(self.items)

def make():
    return Bag(1, 2, color="red")

for i in range(5):
    make()
b = make()
b.add(3)
print(b.items, b.opts, b.size())

class Counter:
    n = 0
    def __init__(self):
        self.hits = {}
    def hit(self, key):
        self.hits[key] = self.hits.get(key, 0) + 1
        Counter.n = Counter.n + 1

c = Counter()
for k in ["a", "b", "a"]:
    c.hit(k)
print(c.hits, Counter.n)

class Node:
    def __init__(self, val, next=None):
        self.val = val
        self.next = next
chain = Node(1, Node(2, Node(3)))
cur = chain
out = []
while cur != None:
    out.append(cur.val)
    cur = cur.next
print(out)

class Acc:
    def __init__(self):
        self.fn = lambda x: x * 2
acc = Acc()
print(acc.fn(21))
