def f(a, b=2, c="x"):
    return str(a) + " " + str(b) + " " + c
print(f(1, 5, "y"))
print(f(1, 5))
print(f(1))

def all_default(a=10, b=[1, 2]):
    return a + len(b)
print(all_default())
print(all_default(1))
print(all_default(1, []))

# a default is evaluated once, when the def statement runs
def push(x, acc=[]):
    acc.append(x)
    return acc
print(push(1))
print(push(2))
print(push(3, [9]))
print(push(4))

n = 5
def snap(v=n * 2):
    return v
n = 100
print(snap())
print(snap(7))

# running the def again evaluates the default again
for i in range(2):
    def again(v=i):
        return v
    print(again())

# defaults see the scope the def runs in
def outer(k):
    def inner(v=k + 1):
        return v
    return inner()
print(outer(41))

def none_default(a, b=None):
    return [a, b]
print(none_default(1))
print(none_default(1, 2))
